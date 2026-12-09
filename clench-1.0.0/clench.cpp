// clench.cpp - Single-file C++17 ultra-high-ratio Linux CLI compressor & decompressor
//
// Architecture (ZMX3):
//   - Fast Zstd-inspired LZP (Lempel-Ziv Prediction) pre-pass with least-frequent escape byte
//   - Linear-time O(N) SA-IS Burrows-Wheeler Transform (BWT) up to 32 MiB blocks
//   - Move-To-Front + Bijective Base-2 Zero-Run-Length Encoding (RUNA=0, RUNB=1)
//   - Bit-level Context Mixing (Order-0..4, Run-Length, Word, Tar-512 phase, 4-way Match Model)
//   - Online Logistic Regression Mixer + Secondary Symbol Estimation (SSE)
//   - 32-bit Adaptive Binary Arithmetic Coder + CRC32 integrity + Linux pipe / tar (-I) support
//
// Build:
//   g++ -O3 -std=c++17 -Wall -Wextra clench.cpp -o zmax

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace clench {

static constexpr uint8_t MAGIC_CLZ1[4] = {'C', 'L', 'Z', '1'};
static constexpr uint32_t DEFAULT_BLOCK_SIZE = 8u * 1024u * 1024u; // 8 MiB blocks
static constexpr uint32_t MAX_BLOCK_SIZE = 32u * 1024u * 1024u;     // 32 MiB max block
static constexpr uint32_t MAX_ALIGN_PAD = 4095u;                    // 4 KiB - 1 max alignment pad

// Block flags:
// bit 0 (1): ELF x86/x86-64 BCJ filter applied
// bit 1 (2): Raw uncompressed block
// bit 2 (4): BWT + MTF + ZRLE + MTFContextMixer
// bit 3 (8): LZP pre-pass applied (payload prefixed with 1-byte escape + 4-byte pre_bwt_len)
// bit 4 (16): Entropy-split mixed block
// bit 5 (32): LZ77 + 3-rep cache + Adaptive Symbol Range Coder (CLZ1 fast/mixed engine)
static constexpr uint8_t FLAG_BCJ = 1;
static constexpr uint8_t FLAG_RAW = 2;
static constexpr uint8_t FLAG_BWT = 4;
static constexpr uint8_t FLAG_LZP = 8;
static constexpr uint8_t FLAG_SPLIT = 16;
static constexpr uint8_t FLAG_SHUFFLE = 32; // bit 5: byte-plane shuffle for AI/numeric data
static constexpr uint8_t FLAG_LZ77_SEQ = 64;
static constexpr uint8_t FLAG_BWT_WFC = 128; // When FLAG_BWT is set: use WFC+ZRLE instead of MTF+ZRLE
static constexpr uint8_t FLAG_LZMA = FLAG_LZ77_SEQ | 128; // bit 6+7 when FLAG_BWT==0: BT4 + Range Coder (LZMA-class)
static constexpr uint8_t FLAG_LONG_LDM = 64;    // Stream header hdr[4] bit 6: 64 MiB cross-block LDM
static constexpr uint8_t FLAG_PAGE_ALIGN = 128; // Stream header hdr[4] bit 7
static constexpr uint32_t stream_crc_mask(uint8_t sflags) {
    return static_cast<uint32_t>(sflags & 0xC0u) * 0x01010101u;
}

static std::string describe_engine(uint8_t flags) {
    std::string s;
    if (flags & FLAG_SHUFFLE) s += "SHUF+";
    if (flags & FLAG_SPLIT) s += "SPLIT+";
    if (flags & FLAG_BCJ) s += "BCJ+";
    if (flags & FLAG_RAW) {
        s += "RAW";
        return s;
    }
    if (!(flags & FLAG_BWT) && (flags & (FLAG_LZ77_SEQ | 128u)) == FLAG_LZMA) {
        s += "LZMA";
    } else if (flags & FLAG_LZ77_SEQ) {
        s += "LZ77_SEQ";
    } else if (flags & FLAG_BWT) {
        if (flags & FLAG_LZP) s += "LZP+";
        s += (flags & FLAG_BWT_WFC) ? "BWT_WFC" : "BWT_MTF";
    } else if (flags & FLAG_BCJ) {
        s += "RAW_CM";
    } else {
        s += "UNKNOWN";
    }
    return s;
}

// ---------------------------------------------------------------------------
// CRC32 (IEEE 802.3)
// ---------------------------------------------------------------------------
struct CRC32Table {
    uint32_t t[256]{};
    CRC32Table() {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
    }
};

static uint32_t crc32_calc(const uint8_t* data, size_t len) {
    static const CRC32Table tbl;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
        c = tbl.t[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// Logit (Stretch) and Sigmoid (Squash) Lookup Tables
// ---------------------------------------------------------------------------
struct ProbTables {
    int16_t stretch[4096]{};
    uint16_t squash[4096]{};
    uint16_t prob_lut[256][256]{};
    uint8_t next_state[256][2]{};
    uint16_t init_prob[256]{};
    ProbTables() {
        for (int p = 1; p < 4096; ++p) {
            double v = 256.0 * std::log(static_cast<double>(p) / (4096.0 - p));
            stretch[p] = static_cast<int16_t>(std::llround(v));
        }
        stretch[0] = stretch[1];
        for (int i = 0; i < 4096; ++i) {
            double x = static_cast<double>(i - 2048) / 256.0;
            int v = static_cast<int>(std::llround(4096.0 / (1.0 + std::exp(-x))));
            squash[i] = static_cast<uint16_t>(std::clamp(v, 1, 4095));
        }
        for (uint32_t n0 = 0; n0 < 256; ++n0) {
            for (uint32_t n1 = 0; n1 < 256; ++n1) {
                uint32_t tot = n0 + n1;
                if (tot == 0) {
                    prob_lut[n0][n1] = 2048;
                } else {
                    uint32_t pv = ((n1 << 1) + 1u) * 4096u / ((tot << 1) + 2u);
                    prob_lut[n0][n1] = static_cast<uint16_t>(std::clamp<uint32_t>(pv, 1u, 4095u));
                }
            }
        }

        // Build 256-state Bit-History FSM (0: empty, 1..30: pure 0s, 31..60: pure 1s, 61..242: mixed (n0,n1,last))
        uint8_t state_id[15][15][2]{};
        int sn0[256]{}, sn1[256]{}, slast[256]{};
        int sid = 61;
        for (int n0 = 1; n0 <= 13; ++n0) {
            for (int n1 = 1; n1 <= 14 - n0; ++n1) {
                for (int l = 0; l < 2; ++l) {
                    state_id[n0][n1][l] = static_cast<uint8_t>(sid);
                    sn0[sid] = n0; sn1[sid] = n1; slast[sid] = l;
                    ++sid;
                }
            }
        }
        for (int k = 1; k <= 30; ++k) {
            sn0[k] = k; sn1[k] = 0; slast[k] = 0;
            sn0[30 + k] = 0; sn1[30 + k] = k; slast[30 + k] = 1;
        }
        for (int s = 0; s < 256; ++s) {
            if (s == 0) {
                init_prob[s] = 2048;
                next_state[s][0] = 1;
                next_state[s][1] = 31;
                continue;
            }
            if (s >= 243) {
                init_prob[s] = 2048;
                next_state[s][0] = 1;
                next_state[s][1] = 31;
                continue;
            }
            int n0 = sn0[s], n1 = sn1[s], l = slast[s];
            int pv = ((2 * n1 + 1) * 4096) / (2 * (n0 + n1) + 2);
            if (n0 > 0 && n1 > 0) pv += (l ? 32 : -32);
            init_prob[s] = static_cast<uint16_t>(std::clamp(pv, 1, 4095));

            for (int bit = 0; bit < 2; ++bit) {
                if (n1 == 0 && bit == 0) {
                    next_state[s][0] = static_cast<uint8_t>(std::min(n0 + 1, 30));
                } else if (n0 == 0 && bit == 1) {
                    next_state[s][1] = static_cast<uint8_t>(30 + std::min(n1 + 1, 30));
                } else {
                    int nn0 = n0 + (bit == 0 ? 1 : 0);
                    int nn1 = n1 + (bit == 1 ? 1 : 0);
                    if (nn0 + nn1 > 14) {
                        if (bit == 0) {
                            nn1 = std::clamp((nn1 + 1) >> 1, 1, 13);
                            if (nn0 + nn1 > 14) nn0 = 14 - nn1;
                        } else {
                            nn0 = std::clamp((nn0 + 1) >> 1, 1, 13);
                            if (nn0 + nn1 > 14) nn1 = 14 - nn0;
                        }
                    }
                    next_state[s][bit] = state_id[nn0][nn1][bit];
                }
            }
        }
    }
};

static const ProbTables& prob_tables() {
    static const ProbTables pt;
    return pt;
}

// ---------------------------------------------------------------------------
// Linux ELF x86 / x86-64 BCJ Filter
// ---------------------------------------------------------------------------
static bool is_x86_elf(const uint8_t* data, size_t n) {
    if (n < 64) return false;
    if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') return false;
    uint16_t e_machine = static_cast<uint16_t>(data[18]) | (static_cast<uint16_t>(data[19]) << 8);
    return e_machine == 3 || e_machine == 62;
}

static bool is_arm64_elf(const uint8_t* data, size_t n) {
    if (n < 64) return false;
    if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') return false;
    uint16_t e_machine = static_cast<uint16_t>(data[18]) | (static_cast<uint16_t>(data[19]) << 8);
    return e_machine == 183;
}

static bool is_supported_elf(const uint8_t* data, size_t n) {
    return is_x86_elf(data, n) || is_arm64_elf(data, n);
}

static void bcj_arm64_encode(std::vector<uint8_t>& buf) {
    if (buf.size() < 68) return;
    for (size_t i = 64; i + 4 <= buf.size(); i += 4) {
        uint32_t insn = static_cast<uint32_t>(buf[i]) |
                        (static_cast<uint32_t>(buf[i + 1]) << 8) |
                        (static_cast<uint32_t>(buf[i + 2]) << 16) |
                        (static_cast<uint32_t>(buf[i + 3]) << 24);
        if ((insn & 0xFC000000u) == 0x94000000u) {
            uint32_t imm26 = insn & 0x03FFFFFFu;
            uint32_t abs_pc = (imm26 + static_cast<uint32_t>(i >> 2)) & 0x03FFFFFFu;
            uint32_t out = 0x94000000u | abs_pc;
            buf[i] = static_cast<uint8_t>(out & 0xFFu);
            buf[i + 1] = static_cast<uint8_t>((out >> 8) & 0xFFu);
            buf[i + 2] = static_cast<uint8_t>((out >> 16) & 0xFFu);
            buf[i + 3] = static_cast<uint8_t>((out >> 24) & 0xFFu);
        }
    }
}

static void bcj_arm64_decode(std::vector<uint8_t>& buf) {
    if (buf.size() < 68) return;
    for (size_t i = 64; i + 4 <= buf.size(); i += 4) {
        uint32_t insn = static_cast<uint32_t>(buf[i]) |
                        (static_cast<uint32_t>(buf[i + 1]) << 8) |
                        (static_cast<uint32_t>(buf[i + 2]) << 16) |
                        (static_cast<uint32_t>(buf[i + 3]) << 24);
        if ((insn & 0xFC000000u) == 0x94000000u) {
            uint32_t abs_pc = insn & 0x03FFFFFFu;
            uint32_t imm26 = (abs_pc - static_cast<uint32_t>(i >> 2)) & 0x03FFFFFFu;
            uint32_t out = 0x94000000u | imm26;
            buf[i] = static_cast<uint8_t>(out & 0xFFu);
            buf[i + 1] = static_cast<uint8_t>((out >> 8) & 0xFFu);
            buf[i + 2] = static_cast<uint8_t>((out >> 16) & 0xFFu);
            buf[i + 3] = static_cast<uint8_t>((out >> 24) & 0xFFu);
        }
    }
}

static void bcj_x86_encode(std::vector<uint8_t>& buf) {
    if (buf.size() < 5) return;
    size_t i = 0, limit = buf.size() - 4;
    while (i < limit) {
        if (buf[i] == 0xE8 || buf[i] == 0xE9) {
            uint32_t rel = static_cast<uint32_t>(buf[i + 1]) |
                           (static_cast<uint32_t>(buf[i + 2]) << 8) |
                           (static_cast<uint32_t>(buf[i + 3]) << 16) |
                           (static_cast<uint32_t>(buf[i + 4]) << 24);
            uint32_t abs_addr = rel + static_cast<uint32_t>(i + 5);
            buf[i + 1] = static_cast<uint8_t>(abs_addr & 0xFFu);
            buf[i + 2] = static_cast<uint8_t>((abs_addr >> 8) & 0xFFu);
            buf[i + 3] = static_cast<uint8_t>((abs_addr >> 16) & 0xFFu);
            buf[i + 4] = static_cast<uint8_t>((abs_addr >> 24) & 0xFFu);
            i += 5;
        } else {
            ++i;
        }
    }
}

static void bcj_x86_decode(std::vector<uint8_t>& buf) {
    if (buf.size() < 5) return;
    size_t i = 0, limit = buf.size() - 4;
    while (i < limit) {
        if (buf[i] == 0xE8 || buf[i] == 0xE9) {
            uint32_t abs_addr = static_cast<uint32_t>(buf[i + 1]) |
                                (static_cast<uint32_t>(buf[i + 2]) << 8) |
                                (static_cast<uint32_t>(buf[i + 3]) << 16) |
                                (static_cast<uint32_t>(buf[i + 4]) << 24);
            uint32_t rel = abs_addr - static_cast<uint32_t>(i + 5);
            buf[i + 1] = static_cast<uint8_t>(rel & 0xFFu);
            buf[i + 2] = static_cast<uint8_t>((rel >> 8) & 0xFFu);
            buf[i + 3] = static_cast<uint8_t>((rel >> 16) & 0xFFu);
            buf[i + 4] = static_cast<uint8_t>((rel >> 24) & 0xFFu);
            i += 5;
        } else {
            ++i;
        }
    }
}

// ---------------------------------------------------------------------------
// LZP (Lempel-Ziv Prediction) Reversible Pre-pass
// Collapses long-range exact matches without storing offsets!
// Format: [1-byte escape E] + stream where:
//   - E followed by 0x00 => literal E
//   - E followed by len_code (1..255) => match of length (len_code + 5) from H[ctx4]
// ---------------------------------------------------------------------------
static uint8_t find_least_frequent_byte(const uint8_t* data, size_t n) {
    uint32_t freq[256]{};
    for (size_t i = 0; i < n; ++i) ++freq[data[i]];
    uint8_t best = 0;
    uint32_t best_c = freq[0];
    for (int i = 1; i < 256; ++i) {
        if (freq[i] < best_c) {
            best_c = freq[i];
            best = static_cast<uint8_t>(i);
        }
    }
    return best;
}

static inline uint32_t hash4(uint32_t b0, uint32_t b1, uint32_t b2, uint32_t b3) {
    uint32_t h = (b0 * 0x9E3779B1u) ^ (b1 * 0x85EBCA77u) ^ (b2 * 0xC2B2AE3Du) ^ (b3 * 0x27D4EB2Fu);
    return h ^ (h >> 15);
}

static std::vector<uint8_t> lzp_encode(const uint8_t* data, size_t n, uint8_t& out_esc) {
    out_esc = find_least_frequent_byte(data, n);
    std::vector<uint8_t> out;
    out.reserve(n);
    if (n < 16) {
        out.assign(data, data + n);
        return out;
    }

    static constexpr uint32_t HT_SIZE = 1u << 20; // 1M entries = 4 MiB
    static constexpr uint32_t HT_MASK = HT_SIZE - 1u;
    std::vector<int32_t> ht(HT_SIZE, -1);

    size_t i = 0;
    while (i < n) {
        if (i >= 4) {
            uint32_t h = hash4(data[i - 4], data[i - 3], data[i - 2], data[i - 1]) & HT_MASK;
            int32_t mpos = ht[h];
            ht[h] = static_cast<int32_t>(i);
            if (mpos >= 4 && static_cast<size_t>(mpos) + 6 <= i &&
                data[mpos - 1] == data[i - 1] && data[mpos - 2] == data[i - 2] &&
                data[mpos - 3] == data[i - 3] && data[mpos - 4] == data[i - 4]) {
                size_t max_len = std::min<size_t>(260, n - i);
                size_t mlen = 0;
                while (mlen < max_len && data[static_cast<size_t>(mpos) + mlen] == data[i + mlen]) {
                    ++mlen;
                }
                if (mlen >= 6) {
                    out.push_back(out_esc);
                    out.push_back(static_cast<uint8_t>(mlen - 5)); // 1..255
                    i += mlen;
                    continue;
                }
            }
        }
        uint8_t b = data[i++];
        if (b == out_esc) {
            out.push_back(out_esc);
            out.push_back(0);
        } else {
            out.push_back(b);
        }
    }
    return out;
}

static std::vector<uint8_t> lzp_decode(const uint8_t* data, size_t n, uint8_t esc, size_t expected_len) {
    std::vector<uint8_t> out;
    out.reserve(expected_len);

    static constexpr uint32_t HT_SIZE = 1u << 20;
    static constexpr uint32_t HT_MASK = HT_SIZE - 1u;
    std::vector<int32_t> ht(HT_SIZE, -1);

    size_t i = 0;
    while (i < n) {
        size_t opos = out.size();
        int32_t mpos = -1;
        uint32_t h = 0;
        if (opos >= 4) {
            h = hash4(out[opos - 4], out[opos - 3], out[opos - 2], out[opos - 1]) & HT_MASK;
            mpos = ht[h];
            ht[h] = static_cast<int32_t>(opos);
        }

        uint8_t b = data[i++];
        if (b == esc) {
            if (i >= n) throw std::runtime_error("Truncated LZP escape");
            uint8_t code = data[i++];
            if (code == 0) {
                out.push_back(esc);
            } else {
                if (mpos < 0) throw std::runtime_error("Invalid LZP backreference");
                size_t mlen = static_cast<size_t>(code) + 5;
                for (size_t k = 0; k < mlen; ++k) {
                    out.push_back(out[static_cast<size_t>(mpos) + k]);
                }
            }
        } else {
            out.push_back(b);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// O(N) SA-IS (Induced Sorting) for Cyclic BWT
// ---------------------------------------------------------------------------
static void sais_core(const int32_t* s, int32_t* sa, int32_t n, int32_t K) {
    std::vector<uint8_t> t(static_cast<size_t>(n), 0); // 1 = S-type, 0 = L-type
    t[n - 1] = 1;
    for (int32_t i = n - 2; i >= 0; --i) {
        if (s[i] < s[i + 1]) t[i] = 1;
        else if (s[i] > s[i + 1]) t[i] = 0;
        else t[i] = t[i + 1];
    }

    auto is_lms = [&](int32_t i) -> bool {
        return i > 0 && t[i] == 1 && t[i - 1] == 0;
    };

    std::vector<int32_t> bkt(static_cast<size_t>(K), 0);
    auto get_buckets = [&](bool end) {
        std::fill(bkt.begin(), bkt.end(), 0);
        for (int32_t i = 0; i < n; ++i) ++bkt[s[i]];
        int32_t sum = 0;
        for (int32_t i = 0; i < K; ++i) {
            sum += bkt[i];
            bkt[i] = end ? sum : (sum - bkt[i]);
        }
    };

    auto induce_sort = [&]() {
        get_buckets(false);
        for (int32_t i = 0; i < n; ++i) {
            int32_t j = sa[i] - 1;
            if (j >= 0 && t[j] == 0) sa[bkt[s[j]]++] = j;
        }
        get_buckets(true);
        for (int32_t i = n - 1; i >= 0; --i) {
            int32_t j = sa[i] - 1;
            if (j >= 0 && t[j] == 1) sa[--bkt[s[j]]] = j;
        }
    };

    std::fill(sa, sa + n, -1);
    get_buckets(true);
    for (int32_t i = 1; i < n; ++i) {
        if (is_lms(i)) sa[--bkt[s[i]]] = i;
    }
    induce_sort();

    int32_t n1 = 0;
    for (int32_t i = 0; i < n; ++i) {
        if (is_lms(sa[i])) sa[n1++] = sa[i];
    }

    std::fill(sa + n1, sa + n, -1);
    int32_t name = 0;
    int32_t prev = -1;
    for (int32_t i = 0; i < n1; ++i) {
        int32_t pos = sa[i];
        bool diff = false;
        for (int32_t d = 0; d < n; ++d) {
            if (prev == -1 || s[pos + d] != s[prev + d] || t[pos + d] != t[prev + d]) {
                diff = true;
                break;
            }
            if (d > 0 && (is_lms(pos + d) || is_lms(prev + d))) break;
        }
        if (diff) {
            ++name;
            prev = pos;
        }
        sa[n1 + (pos >> 1)] = name - 1;
    }

    for (int32_t i = n - 1, j = n - 1; i >= n1; --i) {
        if (sa[i] >= 0) sa[j--] = sa[i];
    }

    int32_t* s1 = sa + n - n1;
    int32_t* sa1 = sa;
    if (name < n1) {
        sais_core(s1, sa1, n1, name);
    } else {
        for (int32_t i = 0; i < n1; ++i) sa1[s1[i]] = i;
    }

    // Map LMS indices back into a separate vector so std::fill(sa) cannot clobber it
    std::vector<int32_t> lms_pos;
    lms_pos.reserve(static_cast<size_t>(n1));
    for (int32_t i = 1; i < n; ++i) {
        if (is_lms(i)) lms_pos.push_back(i);
    }
    std::vector<int32_t> lms_sorted(static_cast<size_t>(n1));
    for (int32_t i = 0; i < n1; ++i) lms_sorted[i] = lms_pos[sa1[i]];

    std::fill(sa, sa + n, -1);
    get_buckets(true);
    for (int32_t i = n1 - 1; i >= 0; --i) {
        int32_t p = lms_sorted[i];
        sa[--bkt[s[p]]] = p;
    }
    induce_sort();
}

static std::vector<uint8_t> bwt_encode(const uint8_t* data, size_t n, uint32_t& primary) {
    if (n == 0) { primary = 0; return {}; }
    if (n == 1) { primary = 0; return {data[0]}; }

    // Cyclic BWT via doubling data into [0..2n] with unique sentinel 0 at index 2n
    // Symbols shifted by +1 (1..256), sentinel = 0 -> alphabet size K = 257
    int32_t n32 = static_cast<int32_t>(n);
    int32_t m = 2 * n32 + 1;
    std::vector<int32_t> s(static_cast<size_t>(m));
    for (int32_t i = 0; i < n32; ++i) {
        int32_t v = static_cast<int32_t>(data[i]) + 1;
        s[i] = v;
        s[i + n32] = v;
    }
    s[2 * n32] = 0;

    std::vector<int32_t> sa(static_cast<size_t>(m));
    sais_core(s.data(), sa.data(), m, 257);

    std::vector<uint8_t> bwt(n);
    size_t out_idx = 0;
    primary = 0;
    for (int32_t i = 0; i < m; ++i) {
        int32_t p = sa[i];
        if (p < n32) {
            if (p == 0) {
                primary = static_cast<uint32_t>(out_idx);
                bwt[out_idx++] = data[n - 1];
            } else {
                bwt[out_idx++] = data[p - 1];
            }
        }
    }
    return bwt;
}

static std::vector<uint8_t> bwt_decode(const uint8_t* bwt, size_t n, uint32_t primary) {
    if (n <= 1) return std::vector<uint8_t>(bwt, bwt + n);
    uint32_t counts[256]{};
    for (size_t i = 0; i < n; ++i) ++counts[bwt[i]];
    uint32_t starts[256]{};
    uint32_t tot = 0;
    for (int i = 0; i < 256; ++i) {
        starts[i] = tot;
        tot += counts[i];
    }
    std::vector<uint32_t> lf(n);
    for (size_t i = 0; i < n; ++i) {
        lf[i] = starts[bwt[i]]++;
    }
    std::vector<uint8_t> out(n);
    uint32_t pos = primary;
    for (size_t i = n; i-- > 0;) {
        uint8_t b = bwt[pos];
        out[i] = b;
        pos = lf[pos];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Move-To-Front + Bijective Base-2 Zero-Run-Length Encoding
// ---------------------------------------------------------------------------
static std::vector<uint8_t> mtf_zrle_encode(const uint8_t* data, size_t n) {
    uint8_t mtf[256];
    for (int i = 0; i < 256; ++i) mtf[i] = static_cast<uint8_t>(i);
    std::vector<uint8_t> out;
    out.reserve(n / 2 + 16);
    size_t zrun = 0;

    auto flush_zrun = [&]() {
        while (zrun > 0) {
            --zrun;
            out.push_back(static_cast<uint8_t>(zrun & 1u));
            zrun >>= 1;
        }
    };

    for (size_t i = 0; i < n; ++i) {
        uint8_t b = data[i];
        if (mtf[0] == b) {
            ++zrun;
        } else {
            if (zrun) flush_zrun();
            int idx = 1;
            while (mtf[idx] != b) ++idx;
            std::memmove(mtf + 1, mtf, static_cast<size_t>(idx));
            mtf[0] = b;
            if (idx <= 253) {
                out.push_back(static_cast<uint8_t>(idx + 1));
            } else {
                out.push_back(255);
                out.push_back(static_cast<uint8_t>(idx - 254));
            }
        }
    }
    if (zrun) flush_zrun();
    return out;
}

static std::vector<uint8_t> mtf_zrle_decode(const uint8_t* data, size_t n, size_t expected_len) {
    uint8_t mtf[256];
    for (int i = 0; i < 256; ++i) mtf[i] = static_cast<uint8_t>(i);
    std::vector<uint8_t> out;
    out.reserve(expected_len);

    size_t i = 0;
    while (i < n) {
        uint8_t v = data[i];
        if (v <= 1) {
            size_t zrun = 0;
            size_t power = 1;
            while (i < n && data[i] <= 1) {
                zrun += (static_cast<size_t>(data[i]) + 1u) * power;
                power <<= 1;
                ++i;
            }
            size_t add = std::min(zrun, expected_len - out.size());
            out.insert(out.end(), add, mtf[0]);
            continue;
        }
        ++i;
        int idx;
        if (v == 255) {
            if (i >= n) throw std::runtime_error("Truncated MTF escape");
            idx = 254 + static_cast<int>(data[i++]);
        } else {
            idx = static_cast<int>(v) - 1;
        }
        if (idx >= 256) throw std::runtime_error("Invalid MTF index");
        uint8_t b = mtf[idx];
        std::memmove(mtf + 1, mtf, static_cast<size_t>(idx));
        mtf[0] = b;
        if (out.size() < expected_len) out.push_back(b);
    }
    if (out.size() != expected_len) {
        throw std::runtime_error("MTF decode length mismatch");
    }
    return out;
}

// ---------------------------------------------------------------------------
// 32-bit Adaptive Binary Arithmetic Coder
// ---------------------------------------------------------------------------

static std::vector<uint8_t> wfc_zrle_encode(const uint8_t* data, size_t n) {
    uint8_t order[256];
    uint8_t pos[256];
    uint32_t freq[256]{};
    for (int i = 0; i < 256; ++i) {
        order[i] = static_cast<uint8_t>(i);
        pos[i] = static_cast<uint8_t>(i);
    }
    std::vector<uint8_t> out;
    out.reserve(n / 2 + 16);
    size_t zrun = 0;
    uint32_t step_cnt = 0;

    auto flush_zrun = [&]() {
        while (zrun > 0) {
            --zrun;
            out.push_back(static_cast<uint8_t>(zrun & 1u));
            zrun >>= 1;
        }
    };

    for (size_t i = 0; i < n; ++i) {
        uint8_t b = data[i];
        uint8_t idx = pos[b];
        if (idx == 0) {
            ++zrun;
        } else {
            if (zrun) flush_zrun();
            if (idx <= 253) {
                out.push_back(static_cast<uint8_t>(idx + 1));
            } else {
                out.push_back(255);
                out.push_back(static_cast<uint8_t>(idx - 254));
            }
        }
        freq[b] += 16u;
        while (idx > 0 && freq[order[idx - 1]] < freq[b]) {
            uint8_t prev_b = order[idx - 1];
            order[idx] = prev_b;
            order[idx - 1] = b;
            pos[prev_b] = idx;
            pos[b] = static_cast<uint8_t>(idx - 1);
            --idx;
        }
        if (++step_cnt >= 512u) {
            step_cnt = 0;
            for (int k = 0; k < 256; ++k) freq[k] >>= 1;
        }
    }
    if (zrun) flush_zrun();
    return out;
}

static std::vector<uint8_t> wfc_zrle_decode(const uint8_t* data, size_t n, size_t expected_len) {
    uint8_t order[256];
    uint32_t freq[256]{};
    for (int i = 0; i < 256; ++i) order[i] = static_cast<uint8_t>(i);
    std::vector<uint8_t> out;
    out.reserve(expected_len);
    uint32_t step_cnt = 0;

    auto bump = [&](uint8_t idx) {
        uint8_t b = order[idx];
        out.push_back(b);
        freq[b] += 16u;
        while (idx > 0 && freq[order[idx - 1]] < freq[b]) {
            order[idx] = order[idx - 1];
            order[idx - 1] = b;
            --idx;
        }
        if (++step_cnt >= 512u) {
            step_cnt = 0;
            for (int k = 0; k < 256; ++k) freq[k] >>= 1;
        }
    };

    size_t i = 0;
    while (i < n) {
        uint8_t v = data[i];
        if (v <= 1) {
            size_t zrun = 0;
            size_t power = 1;
            while (i < n && data[i] <= 1) {
                zrun += (static_cast<size_t>(data[i]) + 1u) * power;
                power <<= 1;
                ++i;
            }
            if (out.size() + zrun > expected_len) {
                throw std::runtime_error("WFC ZRLE zero-run overflow");
            }
            for (size_t k = 0; k < zrun; ++k) bump(0);
        } else {
            uint32_t idx;
            if (v < 255) {
                idx = static_cast<uint32_t>(v - 1);
                ++i;
            } else {
                if (i + 1 >= n) throw std::runtime_error("Truncated WFC escape");
                idx = 254u + static_cast<uint32_t>(data[i + 1]);
                ++i; ++i;
            }
            if (idx >= 256u) throw std::runtime_error("WFC index out of range");
            if (out.size() >= expected_len) throw std::runtime_error("WFC output overflow");
            bump(static_cast<uint8_t>(idx));
        }
    }
    return out;
}

class ArithmeticEncoder {
public:
    uint32_t low = 0;
    uint32_t high = 0xFFFFFFFFu;
    std::vector<uint8_t> out;

    void encode_bit(int bit, uint32_t p) {
        uint32_t diff = high - low;
        uint32_t mid = low + ((diff >> 12) * p) + (((diff & 0xFFFu) * p) >> 12);
        if (bit) high = mid;
        else low = mid + 1;
        while ((low ^ high) < 0x01000000u) {
            out.push_back(static_cast<uint8_t>(high >> 24));
            low <<= 8;
            high = (high << 8) | 0xFFu;
        }
    }

    std::vector<uint8_t> finish() {
        out.push_back(static_cast<uint8_t>((low >> 24) & 0xFFu));
        out.push_back(static_cast<uint8_t>((low >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((low >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>(low & 0xFFu));
        return std::move(out);
    }
};

class ArithmeticDecoder {
public:
    uint32_t low = 0;
    uint32_t high = 0xFFFFFFFFu;
    uint32_t code = 0;
    const uint8_t* data;
    size_t n;
    size_t pos = 4;

    ArithmeticDecoder(const uint8_t* d, size_t len) : data(d), n(len) {
        for (size_t i = 0; i < 4; ++i) {
            code = (code << 8) | (i < n ? data[i] : 0u);
        }
    }

    int decode_bit(uint32_t p) {
        uint32_t diff = high - low;
        uint32_t mid = low + ((diff >> 12) * p) + (((diff & 0xFFFu) * p) >> 12);
        int bit;
        if (code <= mid) {
            bit = 1;
            high = mid;
        } else {
            bit = 0;
            low = mid + 1;
        }
        while ((low ^ high) < 0x01000000u) {
            low <<= 8;
            high = (high << 8) | 0xFFu;
            uint8_t b = (pos < n) ? data[pos++] : 0u;
            code = (code << 8) | b;
        }
        return bit;
    }
};

// ---------------------------------------------------------------------------
// Engine A: MTFContextMixer (6 models + Logistic Mixer + SSE)
// ---------------------------------------------------------------------------
class StateMap {
    uint16_t p[256]{};
    uint8_t cnt[256]{};
    static constexpr uint16_t RATE_MUL[65] = {
        2048, 1365, 1024, 819, 683, 585, 512, 455, 410, 372, 341, 315, 293, 273, 256, 241,
        228, 216, 205, 195, 186, 178, 171, 164, 158, 152, 146, 141, 137, 132, 128, 124,
        120, 117, 114, 111, 108, 105, 102, 100, 98, 95, 93, 91, 89, 87, 85, 84,
        82, 80, 79, 77, 76, 74, 73, 72, 71, 69, 68, 67, 66, 65, 64, 63, 64
    };
public:
    StateMap() {
        const auto& pt = prob_tables();
        for (int s = 0; s < 256; ++s) p[s] = pt.init_prob[s];
    }
    inline uint32_t predict(uint8_t s) const { return p[s]; }
    inline void update(uint8_t s, int bit) {
        uint8_t c = cnt[s];
        int32_t err = (bit << 12) - static_cast<int32_t>(p[s]);
        int32_t np = static_cast<int32_t>(p[s]) + ((err * static_cast<int32_t>(RATE_MUL[c])) >> 12);
        p[s] = static_cast<uint16_t>(std::clamp(np, 1, 4095));
        if (c < 64) cnt[s] = static_cast<uint8_t>(c + 1);
    }
};

template <size_t NUM_CTX>
class APM {
    std::vector<uint16_t> t;
    uint32_t last_idx = 0;
public:
    APM() : t(NUM_CTX * 33u) {
        const auto& pt = prob_tables();
        for (size_t c = 0; c < NUM_CTX; ++c) {
            for (int b = 0; b <= 32; ++b) {
                int32_t logit = (b - 16) * 128;
                int32_t sq_idx = std::clamp(logit + 2048, 0, 4095);
                t[c * 33u + static_cast<size_t>(b)] = pt.squash[sq_idx];
            }
        }
    }
    inline uint32_t predict(uint32_t ctx, int32_t logit) {
        int32_t x = std::clamp(logit + 2048, 0, 4095);
        uint32_t bin = static_cast<uint32_t>(x) >> 7;
        if (bin > 31u) bin = 31u;
        uint32_t frac = static_cast<uint32_t>(x) & 127u;
        last_idx = (ctx % NUM_CTX) * 33u + bin;
        uint32_t p0 = t[last_idx];
        uint32_t p1 = t[last_idx + 1u];
        return (p0 * (128u - frac) + p1 * frac) >> 7;
    }
    inline void update(int bit) {
        int32_t target = bit << 12;
        int32_t v0 = static_cast<int32_t>(t[last_idx]);
        int32_t v1 = static_cast<int32_t>(t[last_idx + 1u]);
        t[last_idx] = static_cast<uint16_t>(std::clamp(v0 + ((target - v0) >> 5), 1, 4095));
        t[last_idx + 1u] = static_cast<uint16_t>(std::clamp(v1 + ((target - v1) >> 5), 1, 4095));
    }
};

class MTFContextMixer {
    static constexpr uint32_t SZ_O0 = 256;
    static constexpr uint32_t SZ_O1 = 65536;
    static constexpr uint32_t SZ_O2 = 1u << 20;
    static constexpr uint32_t SZ_O3 = 1u << 21;
    static constexpr uint32_t SZ_RUN = 1u << 17;

    std::vector<uint8_t> t0, t1, t2, t3, tr;
    StateMap sm[5];
    APM<32> apm1;
    APM<256> apm2;
    uint32_t b1 = 0, b2 = 0, b3 = 0, last_nz = 0, run_len = 0;
    uint32_t c0 = 1, bpos = 0;
    int32_t weights[128][5]{};
    int32_t x[5]{};
    uint32_t i0 = 0, i1 = 0, i2 = 0, i3 = 0, ir = 0;
    uint32_t mctx = 0;
    uint32_t p_mix = 2048;

    static inline void upd_fsm(std::vector<uint8_t>& tab, uint32_t idx, int bit) {
        tab[idx] = prob_tables().next_state[tab[idx]][bit];
    }

public:
    MTFContextMixer()
        : t0(SZ_O0, 0), t1(SZ_O1, 0), t2(SZ_O2, 0), t3(SZ_O3, 0), tr(SZ_RUN, 0) {
        for (int c = 0; c < 128; ++c) {
            weights[c][0] = 256;
            weights[c][1] = 512;
            weights[c][2] = 640;
            weights[c][3] = 512;
            weights[c][4] = 512;
        }
    }

    uint32_t predict() {
        const auto& pt = prob_tables();
        i0 = c0;
        i1 = (b1 << 8) | c0;
        i2 = ((b2 * 0x9E3779B1u) ^ (b1 * 0x85EBCA77u) ^ c0) & (SZ_O2 - 1u);
        i3 = ((i2 * 0xC2B2AE3Du) ^ (b3 * 0x27D4EB2Fu) ^ c0) & (SZ_O3 - 1u);
        uint32_t rl = std::min<uint32_t>(run_len, 31u);
        ir = ((rl << 12) | ((last_nz & 0xFu) << 8) | c0) & (SZ_RUN - 1u);

        x[0] = pt.stretch[sm[0].predict(t0[i0])];
        x[1] = pt.stretch[sm[1].predict(t1[i1])];
        x[2] = pt.stretch[sm[2].predict(t2[i2])];
        x[3] = pt.stretch[sm[3].predict(t3[i3])];
        x[4] = pt.stretch[sm[4].predict(tr[ir])];

        mctx = (bpos << 4) | std::min<uint32_t>(b1, 15u);
        const int32_t* w = weights[mctx];
        int32_t tot = (w[0] * x[0] + w[1] * x[1] + w[2] * x[2] + w[3] * x[3] + w[4] * x[4]) >> 10;
        tot = std::clamp(tot, -2048, 2047);
        p_mix = pt.squash[tot + 2048];

        uint32_t p1 = apm1.predict(c0 & 31u, tot);
        uint32_t p2 = apm2.predict(((c0 & 15u) << 4) | std::min<uint32_t>(b1, 15u), pt.stretch[p1]);
        uint32_t p_final = (p_mix + 2u * p1 + 3u * p2) / 6u;
        return std::clamp<uint32_t>(p_final, 1u, 4095u);
    }

    void update(int bit) {
        sm[0].update(t0[i0], bit); upd_fsm(t0, i0, bit);
        sm[1].update(t1[i1], bit); upd_fsm(t1, i1, bit);
        sm[2].update(t2[i2], bit); upd_fsm(t2, i2, bit);
        sm[3].update(t3[i3], bit); upd_fsm(t3, i3, bit);
        sm[4].update(tr[ir], bit); upd_fsm(tr, ir, bit);

        int32_t err = (bit << 12) - static_cast<int32_t>(p_mix);
        int32_t* w = weights[mctx];
        for (int i = 0; i < 5; ++i) {
            w[i] = std::clamp(w[i] + ((err * x[i]) >> 16), -16384, 16384);
        }

        apm1.update(bit);
        apm2.update(bit);

        c0 = (c0 << 1) | static_cast<uint32_t>(bit);
        if (++bpos == 8) {
            uint32_t byte = c0 & 0xFFu;
            b3 = b2; b2 = b1; b1 = byte;
            if (byte <= 1) ++run_len;
            else { run_len = 0; last_nz = byte; }
            c0 = 1; bpos = 0;
        }
    }
};

// ---------------------------------------------------------------------------
// Engine B: Raw PAQ/CMIX ContextMixer + 4-way Match + Indirect + 2-Stage APM
// ---------------------------------------------------------------------------
class RawContextMixer {
    static constexpr uint32_t SZ_O0 = 256;
    static constexpr uint32_t SZ_O1 = 65536;
    static constexpr uint32_t SZ_O2 = 1u << 19;
    static constexpr uint32_t SZ_O3 = 1u << 19;
    static constexpr uint32_t SZ_O4 = 1u << 20;
    static constexpr uint32_t SZ_WORD = 1u << 18;
    static constexpr uint32_t SZ_SPARSE = 1u << 18;
    static constexpr uint32_t SZ_IND = 1u << 18;
    static constexpr uint32_t SZ_MATCH = 1u << 17;

    std::vector<uint8_t> t0, t1, t2, t3, t4, tw, ts, ti;
    std::vector<uint8_t> indirect;
    std::vector<uint32_t> match_tab;
    std::vector<uint8_t> buf;
    StateMap sm[8];
    APM<32> apm1;
    APM<256> apm2;
    uint32_t match_pos = 0, match_len = 0;
    uint32_t b1 = 0, b2 = 0, b3 = 0, b4 = 0;
    uint32_t word_hash = 0, prev_word_hash = 0;
    uint32_t pos = 0, c0 = 1, bpos = 0;
    uint32_t i0 = 1, i1 = 1, i2 = 0, i3 = 0, i4 = 0, iw = 0, is_ = 0, ii = 0;
    int32_t weights[128][9]{};
    int32_t x[9]{};
    uint32_t mctx = 0, p_mix = 2048;

    static inline void upd_fsm(std::vector<uint8_t>& tab, uint32_t idx, int bit) {
        tab[idx] = prob_tables().next_state[tab[idx]][bit];
    }

public:
    explicit RawContextMixer(size_t buf_size)
        : t0(SZ_O0, 0), t1(SZ_O1, 0), t2(SZ_O2, 0), t3(SZ_O3, 0),
          t4(SZ_O4, 0), tw(SZ_WORD, 0), ts(SZ_SPARSE, 0), ti(SZ_IND, 0),
          indirect(65536, 0), match_tab(SZ_MATCH * 4, 0), buf(buf_size, 0) {
        for (int c = 0; c < 128; ++c) {
            weights[c][0] = 256; weights[c][1] = 384; weights[c][2] = 512; weights[c][3] = 640;
            weights[c][4] = 768; weights[c][5] = 384; weights[c][6] = 256; weights[c][7] = 768;
            weights[c][8] = 384;
        }
    }

    uint32_t predict() {
        const auto& pt = prob_tables();
        i0 = c0;
        i1 = (b1 << 8) | c0;
        i2 = ((b2 * 0x9E3779B1u) ^ (b1 * 0x85EBCA77u) ^ c0) & (SZ_O2 - 1u);
        i3 = ((i2 * 0xC2B2AE3Du) ^ (b3 * 0x27D4EB2Fu) ^ c0) & (SZ_O3 - 1u);
        i4 = ((i3 * 0x165667B1u) ^ (b4 * 0x9E3779B1u) ^ c0) & (SZ_O4 - 1u);
        iw = ((word_hash * 0x85EBCA77u) ^ (prev_word_hash * 0xC2B2AE3Du) ^ c0) & (SZ_WORD - 1u);
        is_ = (((pos & 511u) << 11) ^ (b4 * 0x9E3779B1u) ^ (b2 * 0x85EBCA77u) ^ c0) & (SZ_SPARSE - 1u);
        uint32_t ind_b = indirect[(b2 << 8) | b1];
        ii = ((ind_b * 0x9E3779B1u) ^ (b1 * 0x85EBCA77u) ^ c0) & (SZ_IND - 1u);

        x[0] = pt.stretch[sm[0].predict(t0[i0])];
        x[1] = pt.stretch[sm[1].predict(t1[i1])];
        x[2] = pt.stretch[sm[2].predict(t2[i2])];
        x[3] = pt.stretch[sm[3].predict(t3[i3])];
        x[4] = pt.stretch[sm[4].predict(t4[i4])];
        x[5] = pt.stretch[sm[5].predict(tw[iw])];
        x[6] = pt.stretch[sm[6].predict(ts[is_])];
        x[8] = pt.stretch[sm[7].predict(ti[ii])];

        if (match_len > 0 && match_pos < buf.size()) {
            int mbit = (buf[match_pos] >> (7u - bpos)) & 1;
            int32_t conf = 160 + static_cast<int32_t>(std::min<uint32_t>(match_len, 16u)) * 85;
            x[7] = mbit ? conf : -conf;
        } else {
            x[7] = 0;
        }

        mctx = (bpos << 4) | (b1 >> 4);
        const int32_t* w = weights[mctx];
        int32_t tot = (w[0] * x[0] + w[1] * x[1] + w[2] * x[2] + w[3] * x[3] +
                       w[4] * x[4] + w[5] * x[5] + w[6] * x[6] + w[7] * x[7] + w[8] * x[8]) >> 10;
        tot = std::clamp(tot, -2048, 2047);
        p_mix = pt.squash[tot + 2048];

        uint32_t p1 = apm1.predict(c0 & 31u, tot);
        uint32_t p2 = apm2.predict(((c0 & 15u) << 4) | (b1 >> 4), pt.stretch[p1]);
        uint32_t p_final = (p_mix + 2u * p1 + 3u * p2) / 6u;
        return std::clamp<uint32_t>(p_final, 1u, 4095u);
    }

    void update(int bit) {
        sm[0].update(t0[i0], bit); upd_fsm(t0, i0, bit);
        sm[1].update(t1[i1], bit); upd_fsm(t1, i1, bit);
        sm[2].update(t2[i2], bit); upd_fsm(t2, i2, bit);
        sm[3].update(t3[i3], bit); upd_fsm(t3, i3, bit);
        sm[4].update(t4[i4], bit); upd_fsm(t4, i4, bit);
        sm[5].update(tw[iw], bit); upd_fsm(tw, iw, bit);
        sm[6].update(ts[is_], bit); upd_fsm(ts, is_, bit);
        sm[7].update(ti[ii], bit); upd_fsm(ti, ii, bit);

        if (match_len > 0 && match_pos < buf.size()) {
            int mbit = (buf[match_pos] >> (7u - bpos)) & 1;
            if (mbit != bit) match_len = 0;
        }

        int32_t err = (bit << 12) - static_cast<int32_t>(p_mix);
        int32_t* w = weights[mctx];
        for (int i = 0; i < 9; ++i) {
            w[i] = std::clamp(w[i] + ((err * x[i]) >> 17), -16384, 16384);
        }

        apm1.update(bit);
        apm2.update(bit);

        c0 = (c0 << 1) | static_cast<uint32_t>(bit);
        if (++bpos == 8) {
            uint8_t byte = static_cast<uint8_t>(c0 & 0xFFu);
            if (pos < buf.size()) buf[pos] = byte;
            indirect[(b2 << 8) | b1] = byte;
            b4 = b3; b3 = b2; b2 = b1; b1 = byte;

            if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                (byte >= '0' && byte <= '9') || byte == '_') {
                word_hash = word_hash * 31u + byte;
            } else if (word_hash != 0) {
                prev_word_hash = word_hash;
                word_hash = 0;
            }

            if (match_len > 0) {
                ++match_pos;
                ++match_len;
            } else if (pos >= 4) {
                uint32_t mh = hash4(b1, b2, b3, b4) & (SZ_MATCH - 1u);
                uint32_t base = mh << 2;
                for (int slot = 0; slot < 4; ++slot) {
                    uint32_t p = match_tab[base + slot];
                    if (p == 0) break;
                    uint32_t cand = p - 1u;
                    if (cand >= 3 && cand + 1 < pos &&
                        buf[cand] == b1 && buf[cand - 1] == b2 &&
                        buf[cand - 2] == b3 && buf[cand - 3] == b4) {
                        match_pos = cand + 1u;
                        match_len = 4;
                        break;
                    }
                }
            }
            if (pos >= 3) {
                uint32_t mh = hash4(b1, b2, b3, b4) & (SZ_MATCH - 1u);
                uint32_t base = mh << 2;
                match_tab[base + 3] = match_tab[base + 2];
                match_tab[base + 2] = match_tab[base + 1];
                match_tab[base + 1] = match_tab[base + 0];
                match_tab[base + 0] = pos + 1u;
            }

            ++pos;
            c0 = 1; bpos = 0;
        }
    }
};


// ---------------------------------------------------------------------------
// Engine C (CLZ1): Fast LZ77 + 3-Repeat-Offset + Adaptive Symbol Range Coder
// ---------------------------------------------------------------------------
template <size_t N>
struct SymbolModel {
    uint16_t freq[N]{};
    uint16_t tot = 0;

    SymbolModel() {
        for (size_t i = 0; i < N; ++i) freq[i] = 1;
        tot = static_cast<uint16_t>(N);
    }

    void update(size_t sym, uint16_t inc = 4) {
        freq[sym] += inc;
        tot += inc;
        if (tot > 16000) {
            uint16_t new_tot = 0;
            for (size_t i = 0; i < N; ++i) {
                freq[i] = static_cast<uint16_t>((freq[i] + 1) >> 1);
                new_tot += freq[i];
            }
            tot = new_tot;
        }
    }
};

class RangeEncoder {
    static constexpr uint32_t TOP = 1u << 24;
    static constexpr uint32_t BOT = 1u << 16;
    uint32_t low = 0;
    uint32_t range = 0xFFFFFFFFu;

    inline void norm() {
        while ((low ^ (low + range)) < TOP || range < BOT) {
            if ((low ^ (low + range)) >= TOP) {
                range = (0u - low) & (BOT - 1u);
            }
            out.push_back(static_cast<uint8_t>(low >> 24));
            low <<= 8;
            range <<= 8;
        }
    }

public:
    std::vector<uint8_t> out;

    template <size_t N>
    inline void encode(SymbolModel<N>& m, size_t sym) {
        uint32_t cum = 0;
        for (size_t i = 0; i < sym; ++i) cum += m.freq[i];
        uint32_t r = range / m.tot;
        low += cum * r;
        range = m.freq[sym] * r;
        norm();
        m.update(sym);
    }

    inline void encode_bits(uint32_t val, int nbits) {
        for (int b = nbits - 1; b >= 0; --b) {
            uint32_t r = range >> 1;
            if ((val >> b) & 1u) low += r;
            range = r;
            norm();
        }
    }

    std::vector<uint8_t> finish() {
        for (int i = 0; i < 4; ++i) {
            out.push_back(static_cast<uint8_t>(low >> 24));
            low <<= 8;
        }
        return std::move(out);
    }
};

class RangeDecoder {
    static constexpr uint32_t TOP = 1u << 24;
    static constexpr uint32_t BOT = 1u << 16;
    uint32_t low = 0;
    uint32_t range = 0xFFFFFFFFu;
    uint32_t code = 0;
    const uint8_t* data;
    size_t n;
    size_t pos = 4;

    inline uint8_t next_byte() {
        return (pos < n) ? data[pos++] : 0u;
    }

    inline void norm() {
        while ((low ^ (low + range)) < TOP || range < BOT) {
            if ((low ^ (low + range)) >= TOP) {
                range = (0u - low) & (BOT - 1u);
            }
            code = (code << 8) | next_byte();
            low <<= 8;
            range <<= 8;
        }
    }

public:
    RangeDecoder(const uint8_t* d, size_t len) : data(d), n(len) {
        for (size_t i = 0; i < 4; ++i) {
            code = (code << 8) | (i < n ? data[i] : 0u);
        }
    }

    template <size_t N>
    inline size_t decode(SymbolModel<N>& m) {
        uint32_t r = range / m.tot;
        uint32_t count = (code - low) / r;
        if (count >= m.tot) count = m.tot - 1u;
        uint32_t cum = 0;
        size_t sym = 0;
        while (sym + 1 < N && cum + m.freq[sym] <= count) {
            cum += m.freq[sym];
            ++sym;
        }
        low += cum * r;
        range = m.freq[sym] * r;
        norm();
        m.update(sym);
        return sym;
    }

    inline uint32_t decode_bits(int nbits) {
        uint32_t val = 0;
        for (int b = nbits - 1; b >= 0; --b) {
            uint32_t r = range >> 1;
            uint32_t bit = (code - low >= r) ? 1u : 0u;
            if (bit) low += r;
            range = r;
            norm();
            val = (val << 1) | bit;
        }
        return val;
    }
};

static inline void encode_lz77_len(RangeEncoder& rc, SymbolModel<32>& lm, uint32_t len) {
    if (len <= 18) {
        rc.encode(lm, len - 3u);
    } else if (len <= 50) {
        uint32_t v = len - 19u;
        rc.encode(lm, 16u + (v >> 2));
        rc.encode_bits(v & 3u, 2);
    } else if (len <= 498) {
        uint32_t v = len - 51u;
        rc.encode(lm, 24u + (v >> 6));
        rc.encode_bits(v & 63u, 6);
    } else {
        uint32_t v = std::min<uint32_t>(len - 499u, 65535u);
        rc.encode(lm, 31u);
        rc.encode_bits(v, 16);
    }
}

static inline uint32_t decode_lz77_len(RangeDecoder& rc, SymbolModel<32>& lm) {
    size_t s = rc.decode(lm);
    if (s < 16) return static_cast<uint32_t>(3u + s);
    if (s < 24) return static_cast<uint32_t>(19u + ((s - 16u) << 2) + rc.decode_bits(2));
    if (s < 31) return static_cast<uint32_t>(51u + ((s - 24u) << 6) + rc.decode_bits(6));
    return 499u + rc.decode_bits(16);
}

static inline uint32_t lz77_off_slot(uint32_t off) {
    uint32_t v = off - 1u;
    if (v < 4u) return v;
    int msb = 31 - __builtin_clz(v);
    return static_cast<uint32_t>((msb << 1) + ((v >> (msb - 1)) & 1u));
}

// ---------------------------------------------------------------------------
// Fast Entropy Probe (detect incompressible random/encrypted blocks in < 1 ms)
// ---------------------------------------------------------------------------
static bool looks_incompressible(const uint8_t* data, size_t n) {
    if (n < 4096) return false;
    // Sample contiguous 4 KiB windows (avoids power-of-2 stride aliasing on binary structs)
    static constexpr size_t WIN = 4096;
    static constexpr size_t MAX_WINS = 16;
    size_t num_wins = std::min<size_t>(MAX_WINS, std::max<size_t>(1, n / WIN));
    uint32_t freq[256]{};
    std::vector<uint32_t> seen(1u << 14, 0);
    size_t count = 0;
    size_t repeats = 0;
    for (size_t w = 0; w < num_wins; ++w) {
        size_t start = (num_wins == 1) ? 0 : (w * (n - WIN)) / (num_wins - 1);
        size_t len = std::min(WIN, n - start);
        for (size_t i = 0; i < len; ++i) {
            ++freq[data[start + i]];
            ++count;
            if (i >= 3) {
                uint32_t h = hash4(data[start + i - 3], data[start + i - 2],
                                   data[start + i - 1], data[start + i]);
                uint32_t slot = h & ((1u << 14) - 1u);
                if (seen[slot] == (h | 1u)) {
                    ++repeats;
                } else {
                    seen[slot] = (h | 1u);
                }
            }
        }
    }
    if (repeats * 256 >= count) return false; // Structured 4-byte repeats present
    double ent = 0.0;
    for (int i = 0; i < 256; ++i) {
        if (freq[i] > 0) {
            double p = static_cast<double>(freq[i]) / static_cast<double>(count);
            ent -= p * std::log2(p);
        }
    }
    return ent > 7.98;
}

// ---------------------------------------------------------------------------
// Block Compression & Decompression
// ---------------------------------------------------------------------------
static void write_u32_le(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

static uint32_t read_u32_le(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

static void write_u64_le(std::vector<uint8_t>& dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        dst.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

static uint64_t read_u64_le(const uint8_t* src) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(src[i]) << (i * 8);
    }
    return v;
}

// ---------------------------------------------------------------------------
// Engine D: Sequence-based Optimal LZ77 (Hash3+Hash4 + Forward DP + Raw/Adaptive Literals)
// ---------------------------------------------------------------------------
struct LZ77SeqModels {
    SymbolModel<32> ll_model[2];
    SymbolModel<2> is_rep[4];
    SymbolModel<3> rep_idx[2];
    SymbolModel<32> len_model[4];
    SymbolModel<50> off_model[4];
    SymbolModel<4> align_model;
};

static inline uint32_t fast_log2_256(uint32_t x) {
    if (x <= 1u) return 0u;
    static constexpr uint16_t frac_tbl[16] = {
        0, 22, 43, 63, 82, 100, 118, 134, 150, 165, 180, 194, 207, 220, 232, 244
    };
    int msb = 31 - __builtin_clz(x);
    uint32_t frac = (msb >= 4) ? ((x >> (msb - 4)) & 0xFu) : ((x << (4 - msb)) & 0xFu);
    return (static_cast<uint32_t>(msb) << 8) + frac_tbl[frac];
}

template <size_t N>
static inline uint32_t sym_cost_256(const SymbolModel<N>& m, size_t sym) {
    uint32_t c_tot = fast_log2_256(m.tot);
    uint32_t c_sym = fast_log2_256(m.freq[sym]);
    return (c_tot > c_sym + 16u) ? (c_tot - c_sym) : 16u;
}

static inline uint32_t len_cost_256(const SymbolModel<32>& lm, uint32_t len) {
    if (len <= 18u) return sym_cost_256(lm, len - 3u);
    if (len <= 50u) return sym_cost_256(lm, 16u + ((len - 19u) >> 2)) + (2u << 8);
    if (len <= 498u) return sym_cost_256(lm, 24u + ((len - 51u) >> 6)) + (6u << 8);
    return sym_cost_256(lm, 31u) + (16u << 8);
}

static inline void encode_seq_ll(RangeEncoder& rc, SymbolModel<32>& llm, uint32_t ll) {
    if (ll <= 15u) {
        rc.encode(llm, ll);
    } else if (ll <= 47u) {
        uint32_t v = ll - 16u;
        rc.encode(llm, 16u + (v >> 2));
        rc.encode_bits(v & 3u, 2);
    } else if (ll <= 495u) {
        uint32_t v = ll - 48u;
        rc.encode(llm, 24u + (v >> 6));
        rc.encode_bits(v & 63u, 6);
    } else {
        uint32_t v = ll - 496u;
        rc.encode(llm, 31u);
        rc.encode_bits(v, 25);
    }
}

static inline uint32_t decode_seq_ll(RangeDecoder& rc, SymbolModel<32>& llm) {
    size_t s = rc.decode(llm);
    if (s < 16u) return static_cast<uint32_t>(s);
    if (s < 24u) return 16u + (static_cast<uint32_t>(s - 16u) << 2) + rc.decode_bits(2);
    if (s < 31u) return 48u + (static_cast<uint32_t>(s - 24u) << 6) + rc.decode_bits(6);
    return 496u + rc.decode_bits(25);
}


// 4-way Interleaved 32-bit rANS (12-bit normalized probabilities) for fast literal decoding
static std::vector<uint8_t> rans4_encode_chunk(const uint8_t* data, size_t n, const uint32_t freq[256]) {
    static constexpr uint32_t PROB_BITS = 12;
    static constexpr uint32_t PROB_SCALE = 1u << PROB_BITS; // 4096
    static constexpr uint32_t RANS_L = 1u << 16;

    uint16_t norm[256]{};
    uint32_t active_syms = 0;
    int max_sym = -1;
    uint32_t max_f = 0;
    for (int s = 0; s < 256; ++s) {
        if (freq[s] > 0) {
            ++active_syms;
            if (freq[s] > max_f) { max_f = freq[s]; max_sym = s; }
        }
    }
    if (max_sym < 0 || active_syms == 0) return {};

    uint32_t sum = 0;
    for (int s = 0; s < 256; ++s) {
        if (freq[s] > 0) {
            uint64_t scaled = (static_cast<uint64_t>(freq[s]) * PROB_SCALE) / n;
            uint16_t v = static_cast<uint16_t>(std::max<uint64_t>(1ULL, scaled));
            norm[s] = v;
            sum += v;
        }
    }
    if (sum > PROB_SCALE) {
        uint32_t excess = sum - PROB_SCALE;
        if (norm[max_sym] > excess + 1u) {
            norm[max_sym] = static_cast<uint16_t>(norm[max_sym] - excess);
            sum = PROB_SCALE;
        } else {
            for (int s = 0; s < 256 && excess > 0; ++s) {
                if (norm[s] > 1u) {
                    uint32_t take = std::min<uint32_t>(norm[s] - 1u, excess);
                    norm[s] = static_cast<uint16_t>(norm[s] - take);
                    excess -= take;
                }
            }
        }
    } else if (sum < PROB_SCALE) {
        norm[max_sym] = static_cast<uint16_t>(norm[max_sym] + (PROB_SCALE - sum));
    }

    uint16_t cum[257]{};
    for (int s = 0; s < 256; ++s) cum[s + 1] = static_cast<uint16_t>(cum[s] + norm[s]);

    std::vector<uint16_t> words;
    words.reserve(n / 2 + 16);
    uint32_t st[4] = {RANS_L, RANS_L, RANS_L, RANS_L};

    for (size_t i = n; i > 0; --i) {
        size_t idx = i - 1;
        uint8_t s = data[idx];
        uint32_t lane = static_cast<uint32_t>(idx & 3u);
        uint32_t f = norm[s];
        uint32_t c = cum[s];
        uint32_t x = st[lane];
        uint64_t x_max = (static_cast<uint64_t>(RANS_L >> PROB_BITS) << 16) * static_cast<uint64_t>(f);
        while (static_cast<uint64_t>(x) >= x_max) {
            words.push_back(static_cast<uint16_t>(x & 0xFFFFu));
            x >>= 16;
        }
        st[lane] = ((x / f) << PROB_BITS) + (x % f) + c;
    }

    std::vector<uint8_t> out;
    out.reserve(32 + active_syms * 2 + 16 + words.size() * 2);
    // 32-byte presence bitmask
    uint8_t mask[32]{};
    for (int s = 0; s < 256; ++s) {
        if (norm[s] > 0) mask[s >> 3] |= static_cast<uint8_t>(1u << (s & 7));
    }
    out.insert(out.end(), mask, mask + 32);
    for (int s = 0; s < 256; ++s) {
        if (norm[s] > 0) {
            uint16_t v = static_cast<uint16_t>(norm[s] - 1u);
            if (v < 128u) {
                out.push_back(static_cast<uint8_t>(v));
            } else {
                out.push_back(static_cast<uint8_t>(0x80u | (v & 0x7Fu)));
                out.push_back(static_cast<uint8_t>(v >> 7));
            }
        }
    }
    for (int lane = 0; lane < 4; ++lane) write_u32_le(out, st[lane]);
    for (size_t k = words.size(); k > 0; --k) {
        uint16_t w = words[k - 1];
        out.push_back(static_cast<uint8_t>(w & 0xFFu));
        out.push_back(static_cast<uint8_t>(w >> 8));
    }
    return out;
}

static std::vector<uint8_t> rans4_decode_chunk(const uint8_t* ptr, size_t csz, size_t clen) {
    static constexpr uint32_t PROB_BITS = 12;
    static constexpr uint32_t PROB_SCALE = 1u << PROB_BITS;
    static constexpr uint32_t RANS_L = 1u << 16;

    if (csz < 32 + 16) throw std::runtime_error("Truncated rANS4 header");
    const uint8_t* mask = ptr;
    size_t pos = 32;
    uint16_t norm[256]{};
    uint32_t sum = 0;
    for (int s = 0; s < 256; ++s) {
        if (mask[s >> 3] & (1u << (s & 7))) {
            if (pos >= csz) throw std::runtime_error("Truncated rANS4 norm table");
            uint8_t b0 = ptr[pos++];
            uint16_t v = b0;
            if (b0 & 0x80u) {
                if (pos >= csz) throw std::runtime_error("Truncated rANS4 norm varint");
                uint8_t b1 = ptr[pos++];
                v = static_cast<uint16_t>((b0 & 0x7Fu) | (static_cast<uint16_t>(b1) << 7));
            }
            norm[s] = static_cast<uint16_t>(v + 1u);
            sum += norm[s];
        }
    }
    if (sum != PROB_SCALE) throw std::runtime_error("Invalid rANS4 probability sum");
    if (pos + 16 > csz) throw std::runtime_error("Truncated rANS4 initial states");

    uint16_t cum[256]{};
    uint8_t sym_lut[PROB_SCALE]{};
    uint32_t acc = 0;
    for (int s = 0; s < 256; ++s) {
        cum[s] = static_cast<uint16_t>(acc);
        for (uint16_t k = 0; k < norm[s]; ++k) {
            sym_lut[acc + k] = static_cast<uint8_t>(s);
        }
        acc += norm[s];
    }

    uint32_t st[4];
    for (int lane = 0; lane < 4; ++lane) {
        st[lane] = read_u32_le(ptr + pos);
        pos += 4;
        if (st[lane] < RANS_L) throw std::runtime_error("Invalid rANS4 initial state");
    }

    std::vector<uint8_t> out(clen);
    size_t i = 0;
    auto renorm = [&](uint32_t& x) {
        if (x < RANS_L) {
            if (pos + 2 > csz) throw std::runtime_error("Truncated rANS4 stream");
            uint32_t w = static_cast<uint32_t>(ptr[pos]) | (static_cast<uint32_t>(ptr[pos + 1]) << 8);
            pos += 2;
            x = (x << 16) | w;
            if (x < RANS_L) throw std::runtime_error("Corrupt rANS4 state");
        }
    };

    while (i + 3 < clen) {
        uint32_t slot0 = st[0] & (PROB_SCALE - 1u);
        uint32_t slot1 = st[1] & (PROB_SCALE - 1u);
        uint32_t slot2 = st[2] & (PROB_SCALE - 1u);
        uint32_t slot3 = st[3] & (PROB_SCALE - 1u);
        uint8_t s0 = sym_lut[slot0];
        uint8_t s1 = sym_lut[slot1];
        uint8_t s2 = sym_lut[slot2];
        uint8_t s3 = sym_lut[slot3];
        out[i] = s0;
        out[i + 1] = s1;
        out[i + 2] = s2;
        out[i + 3] = s3;
        st[0] = static_cast<uint32_t>(norm[s0]) * (st[0] >> PROB_BITS) + (slot0 - cum[s0]);
        st[1] = static_cast<uint32_t>(norm[s1]) * (st[1] >> PROB_BITS) + (slot1 - cum[s1]);
        st[2] = static_cast<uint32_t>(norm[s2]) * (st[2] >> PROB_BITS) + (slot2 - cum[s2]);
        st[3] = static_cast<uint32_t>(norm[s3]) * (st[3] >> PROB_BITS) + (slot3 - cum[s3]);
        renorm(st[0]);
        renorm(st[1]);
        renorm(st[2]);
        renorm(st[3]);
        i += 4;
    }
    while (i < clen) {
        uint32_t lane = static_cast<uint32_t>(i & 3u);
        uint32_t slot = st[lane] & (PROB_SCALE - 1u);
        uint8_t s = sym_lut[slot];
        out[i] = s;
        st[lane] = static_cast<uint32_t>(norm[s]) * (st[lane] >> PROB_BITS) + (slot - cum[s]);
        renorm(st[lane]);
        ++i;
    }
    return out;
}

static std::vector<uint8_t> compress_literals_chunked(const std::vector<uint8_t>& lits,
                                                      size_t* out_raw_noise = nullptr) {
    if (out_raw_noise) *out_raw_noise = 0;
    static constexpr size_t LIT_CHUNK = 32768;
    std::vector<uint8_t> out;
    out.reserve(lits.size() + (lits.size() / LIT_CHUNK + 1) * 5);
    for (size_t off = 0; off < lits.size(); off += LIT_CHUNK) {
        size_t clen = std::min(LIT_CHUNK, lits.size() - off);
        const uint8_t* cptr = lits.data() + off;

        // Fast histogram check: RLE or incompressible noise bypasses RangeEncoder completely
        uint32_t freq[256]{};
        for (size_t i = 0; i < clen; ++i) ++freq[cptr[i]];
        if (freq[cptr[0]] == clen) {
            out.push_back(2u);
            out.push_back(cptr[0]);
            continue;
        }
        bool try_compress = (clen < 256u);
        bool use_order0 = false;
        if (!try_compress) {
            double ent = 0.0;
            double inv_n = 1.0 / static_cast<double>(clen);
            for (int i = 0; i < 256; ++i) {
                if (freq[i] > 0) {
                    double p = static_cast<double>(freq[i]) * inv_n;
                    ent -= p * std::log2(p);
                }
            }
            if (ent >= 7.75 && out_raw_noise) *out_raw_noise += clen;
            try_compress = (ent < 7.96);
            use_order0 = (ent >= 6.20);
        }

        if (try_compress) {
            RangeEncoder rc;
            rc.out.reserve(clen);
            if (use_order0) {
                SymbolModel<16> hi_m;
                SymbolModel<16> lo_m[16];
                for (size_t i = 0; i < clen; ++i) {
                    uint8_t b = cptr[i];
                    uint32_t hi = b >> 4;
                    rc.encode(hi_m, hi);
                    rc.encode(lo_m[hi], b & 0x0Fu);
                }
            } else {
                SymbolModel<16> hi_m[16];
                SymbolModel<16> lo_m[256];
                uint8_t prev = 0;
                for (size_t i = 0; i < clen; ++i) {
                    uint8_t b = cptr[i];
                    uint32_t ph = prev >> 4;
                    uint32_t hi = b >> 4;
                    rc.encode(hi_m[ph], hi);
                    rc.encode(lo_m[(ph << 4) | hi], b & 0x0Fu);
                    prev = b;
                }
            }
            auto comp = rc.finish();
            uint8_t best_mode = use_order0 ? 3u : 1u;

            // Also try mode 4: 2-bit position-aligned (i & 3) + prev high nibble
            if (clen >= 256u) {
                RangeEncoder rc4;
                rc4.out.reserve(clen);
                std::vector<SymbolModel<16>> hi_m4(64);
                std::vector<SymbolModel<16>> lo_m4(1024);
                uint8_t prev4 = 0;
                for (size_t i = 0; i < clen; ++i) {
                    uint8_t b = cptr[i];
                    uint32_t pctx = static_cast<uint32_t>(i & 3u);
                    uint32_t ph = prev4 >> 4;
                    uint32_t hi = b >> 4;
                    rc4.encode(hi_m4[(pctx << 4) | ph], hi);
                    rc4.encode(lo_m4[(pctx << 8) | (ph << 4) | hi], b & 0x0Fu);
                    prev4 = b;
                }
                auto comp4 = rc4.finish();
                if (comp4.size() < comp.size()) {
                    comp = std::move(comp4);
                    best_mode = 4u;
                }
            }

            // Also try mode 5: 4-way Interleaved rANS Order-0 (fast decode)
            if (clen >= 256u) {
                auto comp5 = rans4_encode_chunk(cptr, clen, freq);
                if (!comp5.empty() && (comp5.size() < comp.size() || (use_order0 && comp5.size() <= (comp.size() * 101u) / 100u))) {
                    comp = std::move(comp5);
                    best_mode = 5u;
                }
            }

            if (comp.size() + 4u < clen) {
                out.push_back(best_mode);
                write_u32_le(out, static_cast<uint32_t>(comp.size()));
                out.insert(out.end(), comp.begin(), comp.end());
                continue;
            }
        }
        out.push_back(0u);
        out.insert(out.end(), cptr, cptr + clen);
    }
    return out;
}

static std::vector<uint8_t> decompress_literals_chunked(const uint8_t* ptr, size_t avail,
                                                        size_t lit_total_len, size_t& out_consumed) {
    static constexpr size_t LIT_CHUNK = 32768;
    std::vector<uint8_t> lits;
    lits.reserve(lit_total_len);
    size_t pos = 0;
    while (lits.size() < lit_total_len) {
        if (pos >= avail) throw std::runtime_error("Truncated literal chunk flag");
        uint8_t mode = ptr[pos++];
        size_t clen = std::min(LIT_CHUNK, lit_total_len - lits.size());
        if (mode == 0u) {
            if (pos + clen > avail) throw std::runtime_error("Truncated raw literal chunk");
            lits.insert(lits.end(), ptr + pos, ptr + pos + clen);
            pos += clen;
        } else if (mode == 2u) {
            if (pos >= avail) throw std::runtime_error("Truncated RLE literal chunk");
            uint8_t val = ptr[pos++];
            lits.insert(lits.end(), clen, val);
        } else if (mode == 1u) {
            if (pos + 4 > avail) throw std::runtime_error("Truncated compressed literal chunk len");
            uint32_t csz = read_u32_le(ptr + pos);
            pos += 4;
            if (pos + csz > avail) throw std::runtime_error("Truncated compressed literal chunk");
            SymbolModel<16> hi_m[16];
            SymbolModel<16> lo_m[256];
            RangeDecoder rc(ptr + pos, csz);
            uint8_t prev = 0;
            for (size_t i = 0; i < clen; ++i) {
                uint32_t ph = prev >> 4;
                size_t hi = rc.decode(hi_m[ph]);
                size_t lo = rc.decode(lo_m[(ph << 4) | hi]);
                uint8_t b = static_cast<uint8_t>((hi << 4) | lo);
                lits.push_back(b);
                prev = b;
            }
            pos += csz;
        } else if (mode == 3u) {
            if (pos + 4 > avail) throw std::runtime_error("Truncated compressed O0 literal chunk len");
            uint32_t csz = read_u32_le(ptr + pos);
            pos += 4;
            if (pos + csz > avail) throw std::runtime_error("Truncated compressed O0 literal chunk");
            SymbolModel<16> hi_m;
            SymbolModel<16> lo_m[16];
            RangeDecoder rc(ptr + pos, csz);
            for (size_t i = 0; i < clen; ++i) {
                size_t hi = rc.decode(hi_m);
                size_t lo = rc.decode(lo_m[hi]);
                lits.push_back(static_cast<uint8_t>((hi << 4) | lo));
            }
            pos += csz;
        } else if (mode == 5u) {
            if (pos + 4 > avail) throw std::runtime_error("Truncated rANS4 literal chunk len");
            uint32_t csz = read_u32_le(ptr + pos);
            pos += 4;
            if (pos + csz > avail) throw std::runtime_error("Truncated rANS4 literal chunk");
            auto dec5 = rans4_decode_chunk(ptr + pos, csz, clen);
            lits.insert(lits.end(), dec5.begin(), dec5.end());
            pos += csz;
        } else if (mode == 4u) {
            if (pos + 4 > avail) throw std::runtime_error("Truncated compressed pos-aligned literal chunk len");
            uint32_t csz = read_u32_le(ptr + pos);
            pos += 4;
            if (pos + csz > avail) throw std::runtime_error("Truncated compressed pos-aligned literal chunk");
            std::vector<SymbolModel<16>> hi_m4(64);
            std::vector<SymbolModel<16>> lo_m4(1024);
            RangeDecoder rc(ptr + pos, csz);
            uint8_t prev = 0;
            for (size_t i = 0; i < clen; ++i) {
                uint32_t pctx = static_cast<uint32_t>(i & 3u);
                uint32_t ph = prev >> 4;
                size_t hi = rc.decode(hi_m4[(pctx << 4) | ph]);
                size_t lo = rc.decode(lo_m4[(pctx << 8) | (ph << 4) | hi]);
                uint8_t b = static_cast<uint8_t>((hi << 4) | lo);
                lits.push_back(b);
                prev = b;
            }
            pos += csz;
        } else {
            throw std::runtime_error("Invalid literal chunk mode");
        }
    }
    out_consumed = pos;
    return lits;
}

static std::vector<uint8_t> lz77_seq_compress(const uint8_t* data, size_t n, size_t* out_raw_noise = nullptr) {
    if (n < 8) {
        std::vector<uint8_t> lit_buf(data, data + n);
        auto lit_comp = compress_literals_chunked(lit_buf, out_raw_noise);
        std::vector<uint8_t> out;
        out.reserve(8 + lit_comp.size());
        write_u32_le(out, 0u);
        write_u32_le(out, static_cast<uint32_t>(lit_buf.size()));
        out.insert(out.end(), lit_comp.begin(), lit_comp.end());
        return out;
    }

    static constexpr uint32_t HT3_SIZE = 1u << 16;
    static constexpr uint32_t HT3_MASK = HT3_SIZE - 1u;
    static constexpr uint32_t HT4_SIZE = 1u << 20;
    static constexpr uint32_t HT4_MASK = HT4_SIZE - 1u;
    static constexpr int MAX_CHAIN = 16;
    static constexpr size_t DP_CHUNK = 4096;

    std::vector<int32_t> head3(HT3_SIZE, -1);
    std::vector<int32_t> head4(HT4_SIZE, -1);
    std::vector<int32_t> prev_link(n, -1);

    auto insert_pos = [&](size_t idx) {
        if (idx + 2 < n) {
            uint32_t h3 = ((static_cast<uint32_t>(data[idx]) * 0x9E3779B1u) ^
                           (static_cast<uint32_t>(data[idx + 1]) * 0x85EBCA77u) ^
                           (static_cast<uint32_t>(data[idx + 2]) * 0xC2B2AE3Du)) & HT3_MASK;
            head3[h3] = static_cast<int32_t>(idx);
        }
        if (idx + 3 < n) {
            uint32_t h4 = hash4(data[idx], data[idx + 1], data[idx + 2], data[idx + 3]) & HT4_MASK;
            prev_link[idx] = head4[h4];
            head4[h4] = static_cast<int32_t>(idx);
        }
    };

    struct MatchCand {
        uint32_t len;
        uint32_t off;
        int rep_k;
    };

    std::vector<uint32_t> dp_cost(DP_CHUNK + 1);
    std::vector<uint32_t> dp_len(DP_CHUNK + 1);
    std::vector<uint32_t> dp_off(DP_CHUNK + 1);
    std::vector<int> dp_rep(DP_CHUNK + 1);
    std::vector<MatchCand> cands;
    cands.reserve(32);

    auto collect_matches = [&](size_t idx, size_t max_l, const uint32_t local_rep[3], int32_t extra_off) {
        cands.clear();
        if (max_l < 3) return;
        uint32_t best_l = 2;

        for (int k = 0; k < 3; ++k) {
            uint32_t r = local_rep[k];
            if (r > 0 && r <= idx) {
                size_t p = idx - r;
                if (data[p] == data[idx] && data[p + 1] == data[idx + 1] && data[p + 2] == data[idx + 2]) {
                    size_t l = 3;
                    while (l < max_l && data[p + l] == data[idx + l]) ++l;
                    cands.push_back(MatchCand{static_cast<uint32_t>(l), r, k});
                    if (l > best_l) best_l = static_cast<uint32_t>(l);
                }
            }
        }
        if (extra_off > 0 && static_cast<size_t>(extra_off) <= idx) {
            uint32_t r = static_cast<uint32_t>(extra_off);
            if (r != local_rep[0] && r != local_rep[1] && r != local_rep[2]) {
                size_t p = idx - r;
                if (data[p] == data[idx] && data[p + 1] == data[idx + 1] && data[p + 2] == data[idx + 2]) {
                    size_t l = 3;
                    while (l < max_l && data[p + l] == data[idx + l]) ++l;
                    if (l > best_l) {
                        cands.push_back(MatchCand{static_cast<uint32_t>(l), r, -1});
                        best_l = static_cast<uint32_t>(l);
                    }
                }
            }
        }
        if (best_l >= 48) return;

        if (best_l < 4 && idx + 2 < n) {
            uint32_t h3 = ((static_cast<uint32_t>(data[idx]) * 0x9E3779B1u) ^
                           (static_cast<uint32_t>(data[idx + 1]) * 0x85EBCA77u) ^
                           (static_cast<uint32_t>(data[idx + 2]) * 0xC2B2AE3Du)) & HT3_MASK;
            int32_t p3 = head3[h3];
            if (p3 >= 0) {
                uint32_t off = static_cast<uint32_t>(idx - static_cast<size_t>(p3));
                if (off > 0 && off < 65536u &&
                    data[p3] == data[idx] && data[p3 + 1] == data[idx + 1] && data[p3 + 2] == data[idx + 2]) {
                    size_t l = 3;
                    while (l < max_l && data[static_cast<size_t>(p3) + l] == data[idx + l]) ++l;
                    cands.push_back(MatchCand{static_cast<uint32_t>(l), off, -1});
                    if (l > best_l) best_l = static_cast<uint32_t>(l);
                }
            }
        }

        if (idx + 3 < n) {
            uint32_t h4 = hash4(data[idx], data[idx + 1], data[idx + 2], data[idx + 3]) & HT4_MASK;
            int32_t cur = head4[h4];
            int steps = 0;
            while (cur >= 0 && steps < MAX_CHAIN) {
                uint32_t off = static_cast<uint32_t>(idx - static_cast<size_t>(cur));
                uint32_t min_l = (off >= (1u << 20)) ? 5u : 4u;
                if (max_l >= min_l &&
                    data[cur] == data[idx] && data[cur + 1] == data[idx + 1] &&
                    data[cur + 2] == data[idx + 2] && data[cur + 3] == data[idx + 3]) {
                    size_t l = 4;
                    while (l < max_l && data[static_cast<size_t>(cur) + l] == data[idx + l]) ++l;
                    if (l >= min_l && l > best_l) {
                        cands.push_back(MatchCand{static_cast<uint32_t>(l), off, -1});
                        best_l = static_cast<uint32_t>(l);
                        if (best_l >= 48) break;
                    }
                }
                cur = prev_link[cur];
                ++steps;
            }
        }
    };

    auto run_dp_pass = [&](const LZ77SeqModels& cost_mdl, const uint32_t init_lit_freq[256], uint32_t init_lit_tot,
                           bool do_encode, LZ77SeqModels& train_mdl, uint32_t out_lit_freq[256], uint32_t& out_lit_tot,
                           std::vector<uint8_t>& out_lit_buf, std::vector<uint8_t>& out_seq_bytes, uint32_t& out_num_seqs) {
        std::fill(head3.begin(), head3.end(), -1);
        std::fill(head4.begin(), head4.end(), -1);
        std::fill(prev_link.begin(), prev_link.end(), -1);

        RangeEncoder rc;
        if (do_encode) rc.out.reserve(n / 4 + 64);
        out_lit_buf.clear();
        out_lit_buf.reserve(n / 2 + 64);

        uint32_t lit_freq[256];
        std::memcpy(lit_freq, init_lit_freq, sizeof(lit_freq));
        uint32_t lit_tot = init_lit_tot;

        auto est_lit_cost = [&](uint8_t b) -> uint32_t {
            uint32_t c = fast_log2_256(lit_tot) - fast_log2_256(lit_freq[b]);
            return std::min<uint32_t>(c, 8u << 8);
        };

        auto est_match_cost = [&](uint32_t mlen, uint32_t off, int rep_k) -> uint32_t {
            if (rep_k >= 0) {
                uint32_t c = sym_cost_256(train_mdl.is_rep[0], 1) + sym_cost_256(train_mdl.rep_idx[0], static_cast<size_t>(rep_k));
                c += len_cost_256(train_mdl.len_model[2], mlen);
                return c;
            }
            uint32_t c = sym_cost_256(train_mdl.is_rep[0], 0);
            c += len_cost_256(train_mdl.len_model[0], mlen);
            uint32_t lctx = std::min<uint32_t>(mlen - 3u, 3u);
            uint32_t oslot = lz77_off_slot(off);
            c += sym_cost_256(train_mdl.off_model[lctx], oslot);
            if (oslot >= 4u) {
                int ebits = static_cast<int>(oslot >> 1) - 1;
                if (ebits >= 2) {
                    uint32_t base = ((2u | (oslot & 1u)) << ebits) + 1u;
                    uint32_t rem = off - base;
                    if (ebits > 2) c += static_cast<uint32_t>(ebits - 2) << 8;
                    c += sym_cost_256(train_mdl.align_model, rem & 3u);
                } else {
                    c += static_cast<uint32_t>(ebits) << 8;
                }
            }
            return c;
        };

        uint32_t rep[3] = {1, 1, 1};
        uint32_t cur_lit_run = 0;
        bool prev_was_zero_ll = false;
        bool prev_is_rep = false;
        out_num_seqs = 0;

        (void)cost_mdl;
        uint32_t zero_ll_pen = 2u << 8;
        uint32_t nonzero_ll_pen = 8u << 8;

        size_t pos = 0;
        while (pos < n) {
            size_t L = std::min(DP_CHUNK, n - pos);
            std::fill(dp_cost.begin(), dp_cost.begin() + static_cast<std::ptrdiff_t>(L + 1), 0x7FFFFFFFu);
            std::fill(dp_len.begin(), dp_len.begin() + static_cast<std::ptrdiff_t>(L + 1), 0u);
            dp_cost[0] = 0;

            uint32_t over_cost = 0x7FFFFFFFu;
            size_t over_start = L;
            uint32_t over_len = 0;
            uint32_t over_off = 0;
            int over_rep = -1;

            bool fast_fwd = false;
            size_t ff_start = 0;
            MatchCand ff_mc{0, 0, -1};

            for (size_t p = 0; p < L; ++p) {
                size_t idx = pos + p;
                uint32_t base_c = dp_cost[p];
                if (base_c >= 0x7FFFFFFFu) {
                    insert_pos(idx);
                    continue;
                }
                uint32_t lc = base_c + est_lit_cost(data[idx]);
                if (lc < dp_cost[p + 1]) {
                    dp_cost[p + 1] = lc;
                    dp_len[p + 1] = 1;
                    dp_off[p + 1] = 0;
                    dp_rep[p + 1] = -1;
                }

                size_t max_l = std::min<size_t>(66034, n - idx);
                int32_t extra_off = (dp_len[p] >= 3) ? static_cast<int32_t>(dp_off[p]) : -1;
                collect_matches(idx, max_l, rep, extra_off);
                insert_pos(idx);

                const MatchCand* best_long = nullptr;
                for (const auto& mc : cands) {
                    if (mc.len >= 48u && (!best_long || mc.len > best_long->len)) {
                        best_long = &mc;
                    }
                }
                if (best_long) {
                    fast_fwd = true;
                    ff_start = p;
                    ff_mc = *best_long;
                    for (uint32_t k = 1; k < ff_mc.len; ++k) {
                        insert_pos(idx + k);
                    }
                    break;
                }

                uint32_t split_pen = (p == 0 || dp_len[p] == 1) ? nonzero_ll_pen : zero_ll_pen;

                for (const auto& mc : cands) {
                    uint32_t min_l = (mc.rep_k >= 0 || mc.off < 65536u) ? 3u : ((mc.off < (1u << 20)) ? 4u : 5u);
                    if (mc.len < min_l) continue;
                    auto try_len = [&](uint32_t l) {
                        uint32_t mc_cost = base_c + split_pen + est_match_cost(l, mc.off, mc.rep_k);
                        if (p + l <= L) {
                            if (mc_cost < dp_cost[p + l]) {
                                dp_cost[p + l] = mc_cost;
                                dp_len[p + l] = l;
                                dp_off[p + l] = mc.off;
                                dp_rep[p + l] = mc.rep_k;
                            }
                        } else if (mc_cost < over_cost) {
                            over_cost = mc_cost;
                            over_start = p;
                            over_len = l;
                            over_off = mc.off;
                            over_rep = mc.rep_k;
                        }
                    };
                    if (mc.len <= 16u) {
                        for (uint32_t l = min_l; l <= mc.len; ++l) try_len(l);
                    } else {
                        if (mc.len < 32u) {
                            for (uint32_t l = min_l; l <= 12u; ++l) try_len(l);
                        }
                        try_len(mc.len);
                    }
                }
            }

            struct Step { uint32_t len; uint32_t off; int rep_k; };
            std::vector<Step> path;
            path.reserve(L / 2 + 4);
            size_t advance_len = L;
            size_t cur_p = L;
            if (fast_fwd) {
                path.push_back(Step{ff_mc.len, ff_mc.off, ff_mc.rep_k});
                cur_p = ff_start;
                advance_len = ff_start + ff_mc.len;
            } else if (over_len > 0 && over_cost < dp_cost[L]) {
                path.push_back(Step{over_len, over_off, over_rep});
                cur_p = over_start;
                advance_len = over_start + over_len;
                for (size_t k = L; k < advance_len; ++k) {
                    insert_pos(pos + k);
                }
            }
            while (cur_p > 0) {
                uint32_t slen = dp_len[cur_p];
                if (slen == 0) slen = 1;
                path.push_back(Step{slen, dp_off[cur_p], dp_rep[cur_p]});
                cur_p -= slen;
            }
            std::reverse(path.begin(), path.end());

            size_t emit_idx = pos;
            for (const auto& st : path) {
                if (st.len == 1) {
                    uint8_t b = data[emit_idx++];
                    out_lit_buf.push_back(b);
                    ++cur_lit_run;
                    ++lit_freq[b];
                    if (++lit_tot > 32768u) {
                        uint32_t nt = 0;
                        for (int k = 0; k < 256; ++k) {
                            lit_freq[k] = (lit_freq[k] + 1u) >> 1;
                            nt += lit_freq[k];
                        }
                        lit_tot = nt;
                    }
                } else {
                    int dyn_rep = -1;
                    for (int k = 0; k < 3; ++k) {
                        if (rep[k] == st.off) { dyn_rep = k; break; }
                    }
                    uint32_t ll = cur_lit_run;
                    cur_lit_run = 0;
                    uint32_t rctx = (ll == 0u ? 1u : 0u) | (prev_is_rep ? 2u : 0u);
                    if (do_encode) {
                        encode_seq_ll(rc, train_mdl.ll_model[prev_was_zero_ll ? 1u : 0u], ll);
                    } else {
                        size_t llsym = (ll <= 15u) ? ll : (ll <= 47u ? 16u + ((ll - 16u) >> 2) : (ll <= 495u ? 24u + ((ll - 48u) >> 6) : 31u));
                        train_mdl.ll_model[prev_was_zero_ll ? 1u : 0u].update(llsym);
                    }
                    if (dyn_rep >= 0) {
                        if (do_encode) {
                            rc.encode(train_mdl.is_rep[rctx], 1u);
                            rc.encode(train_mdl.rep_idx[ll == 0u ? 1u : 0u], static_cast<size_t>(dyn_rep));
                            encode_lz77_len(rc, train_mdl.len_model[2u + (ll == 0u ? 1u : 0u)], st.len);
                        } else {
                            train_mdl.is_rep[rctx].update(1u);
                            train_mdl.rep_idx[ll == 0u ? 1u : 0u].update(static_cast<size_t>(dyn_rep));
                            size_t lsym = (st.len <= 18u) ? (st.len - 3u) : (st.len <= 50u ? 16u + ((st.len - 19u) >> 2) : (st.len <= 498u ? 24u + ((st.len - 51u) >> 6) : 31u));
                            train_mdl.len_model[2u + (ll == 0u ? 1u : 0u)].update(lsym);
                        }
                        uint32_t chosen = rep[dyn_rep];
                        if (dyn_rep == 1) { rep[1] = rep[0]; rep[0] = chosen; }
                        else if (dyn_rep == 2) { rep[2] = rep[1]; rep[1] = rep[0]; rep[0] = chosen; }
                        prev_is_rep = true;
                    } else {
                        uint32_t lctx = std::min<uint32_t>(st.len - 3u, 3u);
                        uint32_t oslot = lz77_off_slot(st.off);
                        if (do_encode) {
                            rc.encode(train_mdl.is_rep[rctx], 0u);
                            encode_lz77_len(rc, train_mdl.len_model[ll == 0u ? 1u : 0u], st.len);
                            rc.encode(train_mdl.off_model[lctx], oslot);
                            if (oslot >= 4u) {
                                int ebits = static_cast<int>(oslot >> 1) - 1;
                                uint32_t base = ((2u | (oslot & 1u)) << ebits) + 1u;
                                uint32_t rem = st.off - base;
                                if (ebits >= 2) {
                                    if (ebits > 2) rc.encode_bits(rem >> 2, ebits - 2);
                                    rc.encode(train_mdl.align_model, rem & 3u);
                                } else {
                                    rc.encode_bits(rem, ebits);
                                }
                            }
                        } else {
                            train_mdl.is_rep[rctx].update(0u);
                            size_t lsym = (st.len <= 18u) ? (st.len - 3u) : (st.len <= 50u ? 16u + ((st.len - 19u) >> 2) : (st.len <= 498u ? 24u + ((st.len - 51u) >> 6) : 31u));
                            train_mdl.len_model[ll == 0u ? 1u : 0u].update(lsym);
                            train_mdl.off_model[lctx].update(oslot);
                            if (oslot >= 4u) {
                                int ebits = static_cast<int>(oslot >> 1) - 1;
                                if (ebits >= 2) {
                                    uint32_t base = ((2u | (oslot & 1u)) << ebits) + 1u;
                                    uint32_t rem = st.off - base;
                                    train_mdl.align_model.update(rem & 3u);
                                }
                            }
                        }
                        rep[2] = rep[1];
                        rep[1] = rep[0];
                        rep[0] = st.off;
                        prev_is_rep = false;
                    }
                    prev_was_zero_ll = (ll == 0u);
                    ++out_num_seqs;
                    emit_idx += st.len;
                }
            }
            pos += advance_len;
        }
        std::memcpy(out_lit_freq, lit_freq, sizeof(lit_freq));
        out_lit_tot = lit_tot;
        if (do_encode) out_seq_bytes = rc.finish();
    };

    uint32_t init_lf[256];
    for (int i = 0; i < 256; ++i) init_lf[i] = 1;
    uint32_t init_lt = 256;

    LZ77SeqModels pass1_cost_mdl;
    LZ77SeqModels pass1_trained_mdl;
    uint32_t pass1_lf[256]{};
    uint32_t pass1_lt = 256;
    std::vector<uint8_t> lit_buf;
    std::vector<uint8_t> seq_bytes;
    uint32_t num_seqs = 0;

    run_dp_pass(pass1_cost_mdl, init_lf, init_lt, true, pass1_trained_mdl, pass1_lf, pass1_lt, lit_buf, seq_bytes, num_seqs);

    auto lit_comp = compress_literals_chunked(lit_buf, out_raw_noise);

    std::vector<uint8_t> out;
    out.reserve(8 + lit_comp.size() + seq_bytes.size());
    write_u32_le(out, num_seqs);
    write_u32_le(out, static_cast<uint32_t>(lit_buf.size()));
    out.insert(out.end(), lit_comp.begin(), lit_comp.end());
    out.insert(out.end(), seq_bytes.begin(), seq_bytes.end());
    return out;
}

static std::vector<uint8_t> lz77_seq_decompress(const uint8_t* payload, size_t comp_len, size_t expected_len) {
    if (comp_len < 8) throw std::runtime_error("Truncated LZ77_SEQ header");
    uint32_t num_seqs = read_u32_le(payload);
    uint32_t lit_total_len = read_u32_le(payload + 4);
    if (lit_total_len > expected_len) throw std::runtime_error("Invalid LZ77_SEQ literal length");

    size_t lit_consumed = 0;
    auto lit_buf = decompress_literals_chunked(payload + 8, comp_len - 8, lit_total_len, lit_consumed);
    size_t seq_off = 8 + lit_consumed;
    if (seq_off > comp_len) throw std::runtime_error("Truncated LZ77_SEQ sequence stream");

    std::vector<uint8_t> out;
    out.reserve(expected_len);

    LZ77SeqModels mdl;
    RangeDecoder rc(payload + seq_off, comp_len - seq_off);
    uint32_t rep[3] = {1, 1, 1};
    bool prev_was_zero_ll = false;
    bool prev_is_rep = false;
    size_t lit_pos = 0;

    for (uint32_t s = 0; s < num_seqs; ++s) {
        uint32_t ll = decode_seq_ll(rc, mdl.ll_model[prev_was_zero_ll ? 1u : 0u]);
        if (static_cast<size_t>(ll) > lit_buf.size() - lit_pos) {
            throw std::runtime_error("LZ77_SEQ literal overflow");
        }
        if (out.size() + ll > expected_len) {
            throw std::runtime_error("LZ77_SEQ output literal overflow");
        }
        if (ll > 0) {
            out.insert(out.end(), lit_buf.begin() + static_cast<std::ptrdiff_t>(lit_pos),
                       lit_buf.begin() + static_cast<std::ptrdiff_t>(lit_pos + ll));
            lit_pos += ll;
        }

        uint32_t rctx = (ll == 0u ? 1u : 0u) | (prev_is_rep ? 2u : 0u);
        uint32_t off = 0;
        uint32_t mlen = 0;
        if (rc.decode(mdl.is_rep[rctx]) == 1u) {
            size_t rk = rc.decode(mdl.rep_idx[ll == 0u ? 1u : 0u]);
            off = rep[rk];
            if (rk == 1) { rep[1] = rep[0]; rep[0] = off; }
            else if (rk == 2) { rep[2] = rep[1]; rep[1] = rep[0]; rep[0] = off; }
            mlen = decode_lz77_len(rc, mdl.len_model[2u + (ll == 0u ? 1u : 0u)]);
            prev_is_rep = true;
        } else {
            mlen = decode_lz77_len(rc, mdl.len_model[ll == 0u ? 1u : 0u]);
            uint32_t lctx = std::min<uint32_t>(mlen - 3u, 3u);
            size_t oslot = rc.decode(mdl.off_model[lctx]);
            if (oslot < 4u) {
                off = static_cast<uint32_t>(oslot + 1u);
            } else {
                int ebits = static_cast<int>(oslot >> 1) - 1;
                uint32_t base = ((2u | (oslot & 1u)) << ebits) + 1u;
                uint32_t rem = 0;
                if (ebits >= 2) {
                    uint32_t hi_bits = (ebits > 2) ? rc.decode_bits(ebits - 2) : 0u;
                    uint32_t lo_bits = static_cast<uint32_t>(rc.decode(mdl.align_model));
                    rem = (hi_bits << 2) | lo_bits;
                } else {
                    rem = rc.decode_bits(ebits);
                }
                off = base + rem;
            }
            rep[2] = rep[1];
            rep[1] = rep[0];
            rep[0] = off;
            prev_is_rep = false;
        }
        if (off == 0 || off > out.size()) {
            throw std::runtime_error("Invalid LZ77_SEQ match offset");
        }
        if (out.size() + mlen > expected_len) {
            throw std::runtime_error("LZ77_SEQ match exceeds block size");
        }
        size_t src_pos = out.size() - off;
        for (uint32_t k = 0; k < mlen; ++k) {
            out.push_back(out[src_pos + k]);
        }
        prev_was_zero_ll = (ll == 0u);
    }

    size_t rem_lit = lit_buf.size() - lit_pos;
    if (out.size() + rem_lit != expected_len) {
        throw std::runtime_error("LZ77_SEQ trailing length mismatch");
    }
    if (rem_lit > 0) {
        out.insert(out.end(), lit_buf.begin() + static_cast<std::ptrdiff_t>(lit_pos), lit_buf.end());
    }
    return out;
}


struct SpanInfo {
    bool is_raw;
    uint32_t len;
};

static double window_entropy(const uint8_t* data, size_t n) {
    if (n == 0) return 0.0;
    uint32_t freq[256]{};
    for (size_t i = 0; i < n; ++i) ++freq[data[i]];
    double ent = 0.0;
    double inv_n = 1.0 / static_cast<double>(n);
    for (int i = 0; i < 256; ++i) {
        if (freq[i] > 0) {
            double p = static_cast<double>(freq[i]) * inv_n;
            ent -= p * std::log2(p);
        }
    }
    return ent;
}

static bool window_has_repeats(const uint8_t* data, size_t n) {
    if (n < 16) return false;
    uint32_t seen[1024]{};
    size_t repeats = 0;
    for (size_t i = 3; i < n; ++i) {
        uint32_t h = hash4(data[i - 3], data[i - 2], data[i - 1], data[i]);
        uint32_t slot = h & 1023u;
        if (seen[slot] == (h | 1u)) {
            if (++repeats >= 16) return true;
        } else {
            seen[slot] = (h | 1u);
        }
    }
    return false;
}

static std::vector<SpanInfo> analyze_entropy_spans(const uint8_t* data, size_t n,
                                                   size_t& out_comp_bytes, size_t& out_raw_bytes) {
    static constexpr size_t WIN = 4096; // 4 KiB windows
    std::vector<SpanInfo> spans;
    out_comp_bytes = 0;
    out_raw_bytes = 0;
    for (size_t off = 0; off < n; off += WIN) {
        size_t wlen = std::min(WIN, n - off);
        bool is_raw = (wlen >= 4096) && (window_entropy(data + off, wlen) >= 7.92) &&
                      !window_has_repeats(data + off, wlen);
        if (is_raw) out_raw_bytes += wlen;
        else out_comp_bytes += wlen;
        if (!spans.empty() && spans.back().is_raw == is_raw) {
            spans.back().len += static_cast<uint32_t>(wlen);
        } else {
            spans.push_back(SpanInfo{is_raw, static_cast<uint32_t>(wlen)});
        }
    }
    return spans;
}


// ---------------------------------------------------------------------------
// Engine D: LZMA-class Engine (BT4 + Rep0..3 + Matched Literal + Optimal DP + Range Coder)
// ---------------------------------------------------------------------------
class LzmaRangeEncoder {
public:
    std::vector<uint8_t> out;
    uint64_t low = 0;
    uint32_t range = 0xFFFFFFFFu;
    uint32_t cache_size = 1;
    uint8_t cache = 0;

    void shift_low() {
        uint32_t low32 = static_cast<uint32_t>(low);
        if (low32 < 0xFF000000u || static_cast<uint32_t>(low >> 32) != 0u) {
            uint8_t temp = cache;
            do {
                out.push_back(static_cast<uint8_t>(temp + (low >> 32)));
                temp = 0xFFu;
            } while (--cache_size != 0u);
            cache = static_cast<uint8_t>((low32 >> 24) & 0xFFu);
        }
        ++cache_size;
        low = static_cast<uint64_t>(low32 << 8);
    }

    void encode_bit(uint16_t& prob, int bit) {
        uint32_t new_bound = (range >> 11) * prob;
        if (bit == 0) {
            range = new_bound;
            prob = static_cast<uint16_t>(prob + ((2048u - prob) >> 5));
        } else {
            low += new_bound;
            range -= new_bound;
            prob = static_cast<uint16_t>(prob - (prob >> 5));
        }
        if (range < (1u << 24)) {
            range <<= 8;
            shift_low();
        }
    }

    void encode_direct_bits(uint32_t v, int num_bits) {
        for (int i = num_bits - 1; i >= 0; --i) {
            range >>= 1;
            if ((v >> i) & 1u) low += range;
            if (range < (1u << 24)) {
                range <<= 8;
                shift_low();
            }
        }
    }

    void encode_bittree(uint16_t* probs, int num_bits, uint32_t symbol) {
        uint32_t m = 1;
        for (int bit_idx = num_bits - 1; bit_idx >= 0; --bit_idx) {
            int bit = static_cast<int>((symbol >> bit_idx) & 1u);
            encode_bit(probs[m], bit);
            m = (m << 1) | static_cast<uint32_t>(bit);
        }
    }

    void encode_bittree_rev(uint16_t* probs, int num_bits, uint32_t symbol) {
        uint32_t m = 1;
        for (int i = 0; i < num_bits; ++i) {
            int bit = static_cast<int>(symbol & 1u);
            encode_bit(probs[m], bit);
            m = (m << 1) | static_cast<uint32_t>(bit);
            symbol >>= 1;
        }
    }

    void finish() {
        for (int i = 0; i < 5; ++i) shift_low();
    }
};

class LzmaRangeDecoder {
public:
    const uint8_t* in = nullptr;
    size_t len = 0;
    size_t pos = 0;
    uint32_t range = 0xFFFFFFFFu;
    uint32_t code = 0;

    LzmaRangeDecoder(const uint8_t* data, size_t size) : in(data), len(size) {
        for (int i = 0; i < 5; ++i) {
            code = (code << 8) | next_byte();
        }
    }

    uint8_t next_byte() {
        return (pos < len) ? in[pos++] : 0u;
    }

    int decode_bit(uint16_t& prob) {
        uint32_t bound = (range >> 11) * prob;
        int bit;
        if (code < bound) {
            range = bound;
            prob = static_cast<uint16_t>(prob + ((2048u - prob) >> 5));
            bit = 0;
        } else {
            range -= bound;
            code -= bound;
            prob = static_cast<uint16_t>(prob - (prob >> 5));
            bit = 1;
        }
        if (range < (1u << 24)) {
            range <<= 8;
            code = (code << 8) | next_byte();
        }
        return bit;
    }

    uint32_t decode_direct_bits(int num_bits) {
        uint32_t res = 0;
        for (int i = num_bits; i > 0; --i) {
            range >>= 1;
            uint32_t t = (code - range) >> 31;
            code -= range & (t - 1u);
            res = (res << 1) | (1u - t);
            if (range < (1u << 24)) {
                range <<= 8;
                code = (code << 8) | next_byte();
            }
        }
        return res;
    }

    uint32_t decode_bittree(uint16_t* probs, int num_bits) {
        uint32_t m = 1;
        for (int i = 0; i < num_bits; ++i) {
            m = (m << 1) | static_cast<uint32_t>(decode_bit(probs[m]));
        }
        return m - (1u << num_bits);
    }

    uint32_t decode_bittree_rev(uint16_t* probs, int num_bits) {
        uint32_t m = 1;
        uint32_t symbol = 0;
        for (int i = 0; i < num_bits; ++i) {
            int bit = decode_bit(probs[m]);
            m = (m << 1) | static_cast<uint32_t>(bit);
            symbol |= (static_cast<uint32_t>(bit) << i);
        }
        return symbol;
    }
};

struct LzmaPriceTable {
    std::array<uint32_t, 512> prob_prices{};
    LzmaPriceTable() {
        for (int i = 8; i >= 0; --i) {
            uint32_t start = 1u << (9 - i - 1);
            uint32_t end = 1u << (9 - i);
            for (uint32_t j = start; j < end; ++j) {
                prob_prices[j] = (static_cast<uint32_t>(i) << 6) +
                                 (((end - j) << 6) >> (9 - i - 1));
            }
        }
        prob_prices[0] = (9u << 6) + 63u;
    }
    uint32_t price0(uint16_t prob) const { return prob_prices[prob >> 2]; }
    uint32_t price1(uint16_t prob) const { return prob_prices[(2048u - prob) >> 2]; }
    uint32_t price_bit(uint16_t prob, int bit) const {
        return bit ? price1(prob) : price0(prob);
    }
    uint32_t price_bittree(const uint16_t* probs, int num_bits, uint32_t symbol) const {
        uint32_t price = 0;
        uint32_t m = 1;
        for (int bit_idx = num_bits - 1; bit_idx >= 0; --bit_idx) {
            int bit = static_cast<int>((symbol >> bit_idx) & 1u);
            price += price_bit(probs[m], bit);
            m = (m << 1) | static_cast<uint32_t>(bit);
        }
        return price;
    }
    uint32_t price_bittree_rev(const uint16_t* probs, int num_bits, uint32_t symbol) const {
        uint32_t price = 0;
        uint32_t m = 1;
        for (int i = 0; i < num_bits; ++i) {
            int bit = static_cast<int>(symbol & 1u);
            price += price_bit(probs[m], bit);
            m = (m << 1) | static_cast<uint32_t>(bit);
            symbol >>= 1;
        }
        return price;
    }
};

static inline const LzmaPriceTable& lzma_prices() {
    static const LzmaPriceTable tbl;
    return tbl;
}

struct LzmaLenCoder {
    uint16_t choice = 1024;
    uint16_t choice2 = 1024;
    std::array<std::array<uint16_t, 8>, 16> low{};
    std::array<std::array<uint16_t, 8>, 16> mid{};
    std::array<uint16_t, 256> high{};

    LzmaLenCoder() {
        for (auto& a : low) a.fill(1024);
        for (auto& a : mid) a.fill(1024);
        high.fill(1024);
    }

    void encode(LzmaRangeEncoder& rc, uint32_t len_minus_2, uint32_t pos_state) {
        if (len_minus_2 < 8u) {
            rc.encode_bit(choice, 0);
            rc.encode_bittree(low[pos_state].data(), 3, len_minus_2);
        } else {
            rc.encode_bit(choice, 1);
            if (len_minus_2 < 16u) {
                rc.encode_bit(choice2, 0);
                rc.encode_bittree(mid[pos_state].data(), 3, len_minus_2 - 8u);
            } else {
                rc.encode_bit(choice2, 1);
                rc.encode_bittree(high.data(), 8, len_minus_2 - 16u);
            }
        }
    }

    uint32_t decode(LzmaRangeDecoder& rc, uint32_t pos_state) {
        if (rc.decode_bit(choice) == 0) {
            return rc.decode_bittree(low[pos_state].data(), 3);
        }
        if (rc.decode_bit(choice2) == 0) {
            return 8u + rc.decode_bittree(mid[pos_state].data(), 3);
        }
        return 16u + rc.decode_bittree(high.data(), 8);
    }

    uint32_t price(uint32_t len_minus_2, uint32_t pos_state) const {
        const auto& pt = lzma_prices();
        if (len_minus_2 < 8u) {
            return pt.price0(choice) + pt.price_bittree(low[pos_state].data(), 3, len_minus_2);
        }
        if (len_minus_2 < 16u) {
            return pt.price1(choice) + pt.price0(choice2) +
                   pt.price_bittree(mid[pos_state].data(), 3, len_minus_2 - 8u);
        }
        return pt.price1(choice) + pt.price1(choice2) +
               pt.price_bittree(high.data(), 8, len_minus_2 - 16u);
    }
};

struct LzmaModels {
    int lc = 3;
    int lp = 0;
    int pb = 2;
    uint32_t pos_mask = 3;
    uint32_t lp_mask = 0;

    std::array<std::array<uint16_t, 16>, 12> is_match{};
    std::array<uint16_t, 12> is_rep{};
    std::array<uint16_t, 12> is_rep_g0{};
    std::array<uint16_t, 12> is_rep_g1{};
    std::array<uint16_t, 12> is_rep_g2{};
    std::array<std::array<uint16_t, 16>, 12> is_rep0_long{};

    std::array<std::array<uint16_t, 64>, 4> pos_slot{};
    std::array<uint16_t, 115> pos_special{};
    std::array<uint16_t, 16> pos_align{};

    LzmaLenCoder match_len;
    LzmaLenCoder rep_len;
    std::vector<uint16_t> lit_probs;

    LzmaModels(int lc_ = 3, int lp_ = 0, int pb_ = 2)
        : lc(lc_), lp(lp_), pb(pb_),
          pos_mask((1u << pb_) - 1u), lp_mask((1u << lp_) - 1u),
          lit_probs(768u << (lc_ + lp_), 1024u) {
        for (auto& a : is_match) a.fill(1024);
        is_rep.fill(1024);
        is_rep_g0.fill(1024);
        is_rep_g1.fill(1024);
        is_rep_g2.fill(1024);
        for (auto& a : is_rep0_long) a.fill(1024);
        for (auto& a : pos_slot) a.fill(1024);
        pos_special.fill(1024);
        pos_align.fill(1024);
    }

    static inline int state_lit(int st) {
        return (st < 4) ? 0 : ((st < 10) ? st - 3 : st - 6);
    }
    static inline int state_match(int st) { return (st < 7) ? 7 : 10; }
    static inline int state_rep(int st) { return (st < 7) ? 8 : 11; }
    static inline int state_short_rep(int st) { return (st < 7) ? 9 : 11; }

    static inline uint32_t len_to_pos_state(uint32_t len) {
        len -= 2u;
        return (len < 4u) ? len : 3u;
    }

    static inline uint32_t get_pos_slot(uint32_t dist) {
        if (dist < 4u) return dist;
        uint32_t msb = 31u - static_cast<uint32_t>(__builtin_clz(dist));
        return (msb << 1) + ((dist >> (msb - 1u)) & 1u);
    }

    uint16_t* lit_subcoder(size_t pos, uint8_t prev_byte) {
        uint32_t idx = ((static_cast<uint32_t>(pos) & lp_mask) << lc) +
                       (static_cast<uint32_t>(prev_byte) >> (8 - lc));
        return lit_probs.data() + static_cast<size_t>(idx) * 768u;
    }
    const uint16_t* lit_subcoder_c(size_t pos, uint8_t prev_byte) const {
        uint32_t idx = ((static_cast<uint32_t>(pos) & lp_mask) << lc) +
                       (static_cast<uint32_t>(prev_byte) >> (8 - lc));
        return lit_probs.data() + static_cast<size_t>(idx) * 768u;
    }

    void encode_lit(LzmaRangeEncoder& rc, size_t pos, uint8_t prev_byte,
                    int state, uint8_t match_byte, uint8_t sym) {
        uint16_t* probs = lit_subcoder(pos, prev_byte);
        uint32_t s = 1u;
        if (state < 7) {
            for (int i = 7; i >= 0; --i) {
                int bit = (sym >> i) & 1;
                rc.encode_bit(probs[s], bit);
                s = (s << 1) | static_cast<uint32_t>(bit);
            }
        } else {
            uint32_t mb = match_byte;
            uint32_t offs = 0x100u;
            for (int i = 7; i >= 0; --i) {
                mb <<= 1;
                uint32_t match_bit = (mb & 0x100u);
                int bit = (sym >> i) & 1;
                rc.encode_bit(probs[offs + match_bit + s], bit);
                s = (s << 1) | static_cast<uint32_t>(bit);
                if (match_bit != (static_cast<uint32_t>(bit) << 8)) offs = 0u;
            }
        }
    }

    uint8_t decode_lit(LzmaRangeDecoder& rc, size_t pos, uint8_t prev_byte,
                       int state, uint8_t match_byte) {
        uint16_t* probs = lit_subcoder(pos, prev_byte);
        uint32_t s = 1u;
        if (state < 7) {
            for (int i = 0; i < 8; ++i) {
                s = (s << 1) | static_cast<uint32_t>(rc.decode_bit(probs[s]));
            }
        } else {
            uint32_t mb = match_byte;
            uint32_t offs = 0x100u;
            for (int i = 0; i < 8; ++i) {
                mb <<= 1;
                uint32_t match_bit = (mb & 0x100u);
                int bit = rc.decode_bit(probs[offs + match_bit + s]);
                s = (s << 1) | static_cast<uint32_t>(bit);
                if (match_bit != (static_cast<uint32_t>(bit) << 8)) offs = 0u;
            }
        }
        return static_cast<uint8_t>(s & 0xFFu);
    }

    uint32_t price_lit(size_t pos, uint8_t prev_byte, int state,
                       uint8_t match_byte, uint8_t sym) const {
        const auto& pt = lzma_prices();
        const uint16_t* probs = lit_subcoder_c(pos, prev_byte);
        uint32_t price = 0;
        uint32_t s = 1u;
        if (state < 7) {
            for (int i = 7; i >= 0; --i) {
                int bit = (sym >> i) & 1;
                price += pt.price_bit(probs[s], bit);
                s = (s << 1) | static_cast<uint32_t>(bit);
            }
        } else {
            uint32_t mb = match_byte;
            uint32_t offs = 0x100u;
            for (int i = 7; i >= 0; --i) {
                mb <<= 1;
                uint32_t match_bit = (mb & 0x100u);
                int bit = (sym >> i) & 1;
                price += pt.price_bit(probs[offs + match_bit + s], bit);
                s = (s << 1) | static_cast<uint32_t>(bit);
                if (match_bit != (static_cast<uint32_t>(bit) << 8)) offs = 0u;
            }
        }
        return price;
    }

    void encode_dist(LzmaRangeEncoder& rc, uint32_t dist, uint32_t len) {
        uint32_t ps = len_to_pos_state(len);
        uint32_t slot = get_pos_slot(dist);
        rc.encode_bittree(pos_slot[ps].data(), 6, slot);
        if (slot >= 4u) {
            int footer_bits = static_cast<int>(slot >> 1) - 1;
            uint32_t base = (2u | (slot & 1u)) << footer_bits;
            uint32_t dist_reduced = dist - base;
            if (slot < 14u) {
                rc.encode_bittree_rev(pos_special.data() + (base - slot), footer_bits, dist_reduced);
            } else {
                rc.encode_direct_bits(dist_reduced >> 4, footer_bits - 4);
                rc.encode_bittree_rev(pos_align.data(), 4, dist_reduced & 0xFu);
            }
        }
    }

    uint32_t decode_dist(LzmaRangeDecoder& rc, uint32_t len) {
        uint32_t ps = len_to_pos_state(len);
        uint32_t slot = rc.decode_bittree(pos_slot[ps].data(), 6);
        if (slot < 4u) return slot;
        int footer_bits = static_cast<int>(slot >> 1) - 1;
        uint32_t base = (2u | (slot & 1u)) << footer_bits;
        if (slot < 14u) {
            return base + rc.decode_bittree_rev(pos_special.data() + (base - slot), footer_bits);
        }
        uint32_t high_bits = rc.decode_direct_bits(footer_bits - 4) << 4;
        return base + high_bits + rc.decode_bittree_rev(pos_align.data(), 4);
    }

    uint32_t price_dist(uint32_t dist, uint32_t len) const {
        const auto& pt = lzma_prices();
        uint32_t ps = len_to_pos_state(len);
        uint32_t slot = get_pos_slot(dist);
        uint32_t price = pt.price_bittree(pos_slot[ps].data(), 6, slot);
        if (slot >= 4u) {
            int footer_bits = static_cast<int>(slot >> 1) - 1;
            uint32_t base = (2u | (slot & 1u)) << footer_bits;
            uint32_t dist_reduced = dist - base;
            if (slot < 14u) {
                price += pt.price_bittree_rev(pos_special.data() + (base - slot), footer_bits, dist_reduced);
            } else {
                price += static_cast<uint32_t>(footer_bits - 4) << 6;
                price += pt.price_bittree_rev(pos_align.data(), 4, dist_reduced & 0xFu);
            }
        }
        return price;
    }

    uint32_t price_rep(uint32_t rep_idx, uint32_t len, int state, uint32_t pos_state) const {
        const auto& pt = lzma_prices();
        uint32_t price = pt.price1(is_match[state][pos_state]) + pt.price1(is_rep[state]);
        if (rep_idx == 0u) {
            price += pt.price0(is_rep_g0[state]) + pt.price1(is_rep0_long[state][pos_state]);
        } else {
            price += pt.price1(is_rep_g0[state]);
            if (rep_idx == 1u) {
                price += pt.price0(is_rep_g1[state]);
            } else {
                price += pt.price1(is_rep_g1[state]) +
                         pt.price_bit(is_rep_g2[state], rep_idx == 3u ? 1 : 0);
            }
        }
        return price + rep_len.price(len - 2u, pos_state);
    }
};

struct LzmaMatch {
    uint32_t len;
    uint32_t dist; // 0-based: offset - 1
};

class LzmaBT4 {
public:
    const uint8_t* data = nullptr;
    size_t n = 0;
    std::vector<int32_t> son;
    std::vector<int32_t> hash2;
    std::vector<int32_t> hash3;
    std::vector<int32_t> hash4;
    static constexpr uint32_t HASH2_SIZE = 1u << 16;
    static constexpr uint32_t HASH3_SIZE = 1u << 16;
    static constexpr uint32_t HASH4_SIZE = 1u << 20;
    static constexpr uint32_t HASH4_MASK = HASH4_SIZE - 1u;
    static constexpr uint32_t NICE_LEN = 32u;
    static constexpr uint32_t MAX_DEPTH = 16u;

    LzmaBT4(const uint8_t* d, size_t len)
        : data(d), n(len),
          son(len * 2u, -1),
          hash2(HASH2_SIZE, -1),
          hash3(HASH3_SIZE, -1),
          hash4(HASH4_SIZE, -1) {}

    static inline uint32_t h3_calc(const uint8_t* p) {
        return (static_cast<uint32_t>(p[0]) ^ (static_cast<uint32_t>(p[1]) << 5) ^
                (static_cast<uint32_t>(p[2]) << 10)) & (HASH3_SIZE - 1u);
    }
    static inline uint32_t h4_calc(const uint8_t* p) {
        uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                     (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        return (v * 0x9E3779B1u) >> 12;
    }

    uint32_t find_matches(size_t pos, LzmaMatch* out_matches, uint32_t& out_count) {
        out_count = 0;
        uint32_t len_limit = static_cast<uint32_t>(std::min<size_t>(273u, n - pos));
        if (len_limit < 2u) return 0u;

        uint32_t h2 = static_cast<uint32_t>(data[pos]) | (static_cast<uint32_t>(data[pos + 1]) << 8);
        int32_t p2 = hash2[h2];
        hash2[h2] = static_cast<int32_t>(pos);

        uint32_t max_len = 1u;
        if (p2 >= 0 && data[p2] == data[pos] && data[p2 + 1] == data[pos + 1]) {
            max_len = 2u;
            out_matches[out_count++] = {2u, static_cast<uint32_t>(pos - static_cast<size_t>(p2) - 1u)};
        }

        if (len_limit < 3u) return max_len;
        uint32_t h3 = h3_calc(data + pos);
        int32_t p3 = hash3[h3];
        hash3[h3] = static_cast<int32_t>(pos);
        if (p3 >= 0 && data[p3] == data[pos] && data[p3 + 1] == data[pos + 1] && data[p3 + 2] == data[pos + 2]) {
            if (max_len < 3u) {
                max_len = 3u;
                out_matches[out_count++] = {3u, static_cast<uint32_t>(pos - static_cast<size_t>(p3) - 1u)};
            } else {
                // Prefer closer 3-byte match if same length
                uint32_t d3 = static_cast<uint32_t>(pos - static_cast<size_t>(p3) - 1u);
                if (p2 != p3) {
                    max_len = 3u;
                    out_matches[out_count++] = {3u, d3};
                }
            }
        }

        if (len_limit < 4u) {
            if (out_count > 0 && out_matches[out_count - 1u].len == 2u && len_limit >= 3u) {
                size_t mp = pos - out_matches[out_count - 1u].dist - 1u;
                if (data[mp + 2u] == data[pos + 2u]) {
                    out_matches[out_count - 1u].len = 3u;
                    max_len = 3u;
                }
            }
            return max_len;
        }

        uint32_t h4 = h4_calc(data + pos) & HASH4_MASK;
        int32_t cur = hash4[h4];
        hash4[h4] = static_cast<int32_t>(pos);

        size_t ptr0 = pos * 2u + 1u; // right
        size_t ptr1 = pos * 2u;      // left
        uint32_t len0 = 0u, len1 = 0u;
        uint32_t nice = std::min(NICE_LEN, len_limit);

        for (uint32_t depth = 0; depth < MAX_DEPTH && cur >= 0; ++depth) {
            size_t cpos = static_cast<size_t>(cur);
            uint32_t len = std::min(len0, len1);
            if (data[cpos + len] == data[pos + len]) {
                while (++len < len_limit && data[cpos + len] == data[pos + len]) {}
                if (len > max_len) {
                    max_len = len;
                    out_matches[out_count++] = {len, static_cast<uint32_t>(pos - cpos - 1u)};
                    if (len >= nice) {
                        son[ptr1] = son[cpos * 2u];
                        son[ptr0] = son[cpos * 2u + 1u];
                        return max_len;
                    }
                }
            }
            if (len < len_limit && data[cpos + len] < data[pos + len]) {
                son[ptr1] = cur;
                ptr1 = cpos * 2u + 1u;
                cur = son[ptr1];
                len1 = len;
            } else {
                son[ptr0] = cur;
                ptr0 = cpos * 2u;
                cur = son[ptr0];
                len0 = len;
            }
        }
        son[ptr0] = -1;
        son[ptr1] = -1;
        return max_len;
    }

    void skip(size_t pos) {
        uint32_t len_limit = static_cast<uint32_t>(std::min<size_t>(273u, n - pos));
        if (len_limit < 2u) return;
        uint32_t h2 = static_cast<uint32_t>(data[pos]) | (static_cast<uint32_t>(data[pos + 1]) << 8);
        hash2[h2] = static_cast<int32_t>(pos);
        if (len_limit < 3u) return;
        hash3[h3_calc(data + pos)] = static_cast<int32_t>(pos);
        if (len_limit < 4u) return;

        uint32_t h4 = h4_calc(data + pos) & HASH4_MASK;
        int32_t cur = hash4[h4];
        hash4[h4] = static_cast<int32_t>(pos);

        size_t ptr0 = pos * 2u + 1u;
        size_t ptr1 = pos * 2u;
        uint32_t len0 = 0u, len1 = 0u;
        uint32_t nice = std::min(NICE_LEN, len_limit);

        for (uint32_t depth = 0; depth < MAX_DEPTH && cur >= 0; ++depth) {
            size_t cpos = static_cast<size_t>(cur);
            uint32_t len = std::min(len0, len1);
            if (data[cpos + len] == data[pos + len]) {
                while (++len < len_limit && data[cpos + len] == data[pos + len]) {}
                if (len >= nice) {
                    son[ptr1] = son[cpos * 2u];
                    son[ptr0] = son[cpos * 2u + 1u];
                    return;
                }
            }
            if (len < len_limit && data[cpos + len] < data[pos + len]) {
                son[ptr1] = cur;
                ptr1 = cpos * 2u + 1u;
                cur = son[ptr1];
                len1 = len;
            } else {
                son[ptr0] = cur;
                ptr0 = cpos * 2u;
                cur = son[ptr0];
                len0 = len;
            }
        }
        son[ptr0] = -1;
        son[ptr1] = -1;
    }
};

static std::vector<uint8_t> lzma_compress(const uint8_t* data, size_t n) {
    static constexpr int LC = 3;
    static constexpr int LP = 0;
    static constexpr int PB = 2;
    static constexpr uint32_t OPT_SIZE = 512u;
    static constexpr uint32_t INF_PRICE = 0x3FFFFFFFu;

    LzmaRangeEncoder rc;
    rc.out.reserve(n / 4u + 64u);
    rc.out.push_back(static_cast<uint8_t>((PB * 5 + LP) * 9 + LC));

    LzmaModels mdl(LC, LP, PB);
    LzmaBT4 bt4(data, n);

    struct OptNode {
        uint32_t price = INF_PRICE;
        uint32_t pos_prev = 0;
        uint32_t back_prev = 0; // 0xFFFFFFFF = lit, 0..3 = rep, 4 + dist = match
        int state = 0;
        std::array<uint32_t, 4> reps{0, 0, 0, 0};
    };
    std::vector<OptNode> opt(OPT_SIZE + 1u);
    std::array<LzmaMatch, 280> matches{};

    int state = 0;
    std::array<uint32_t, 4> reps{0, 0, 0, 0};
    size_t pos = 0;

    auto emit_lit = [&](size_t p, int& st, const std::array<uint32_t, 4>& r) {
        uint32_t ps = static_cast<uint32_t>(p) & mdl.pos_mask;
        rc.encode_bit(mdl.is_match[st][ps], 0);
        uint8_t prev_b = (p > 0) ? data[p - 1u] : 0u;
        uint8_t mb = (st >= 7 && p > r[0]) ? data[p - r[0] - 1u] : 0u;
        mdl.encode_lit(rc, p, prev_b, st, mb, data[p]);
        st = LzmaModels::state_lit(st);
    };

    auto emit_short_rep = [&](size_t p, int& st) {
        uint32_t ps = static_cast<uint32_t>(p) & mdl.pos_mask;
        rc.encode_bit(mdl.is_match[st][ps], 1);
        rc.encode_bit(mdl.is_rep[st], 1);
        rc.encode_bit(mdl.is_rep_g0[st], 0);
        rc.encode_bit(mdl.is_rep0_long[st][ps], 0);
        st = LzmaModels::state_short_rep(st);
    };

    auto emit_rep = [&](size_t p, uint32_t rep_idx, uint32_t len, int& st, std::array<uint32_t, 4>& r) {
        uint32_t ps = static_cast<uint32_t>(p) & mdl.pos_mask;
        rc.encode_bit(mdl.is_match[st][ps], 1);
        rc.encode_bit(mdl.is_rep[st], 1);
        if (rep_idx == 0u) {
            rc.encode_bit(mdl.is_rep_g0[st], 0);
            rc.encode_bit(mdl.is_rep0_long[st][ps], 1);
        } else {
            rc.encode_bit(mdl.is_rep_g0[st], 1);
            if (rep_idx == 1u) {
                rc.encode_bit(mdl.is_rep_g1[st], 0);
            } else {
                rc.encode_bit(mdl.is_rep_g1[st], 1);
                rc.encode_bit(mdl.is_rep_g2[st], rep_idx == 3u ? 1 : 0);
            }
            uint32_t d = r[rep_idx];
            for (uint32_t k = rep_idx; k > 0u; --k) r[k] = r[k - 1u];
            r[0] = d;
        }
        mdl.rep_len.encode(rc, len - 2u, ps);
        st = LzmaModels::state_rep(st);
    };

    auto emit_match = [&](size_t p, uint32_t dist, uint32_t len, int& st, std::array<uint32_t, 4>& r) {
        uint32_t ps = static_cast<uint32_t>(p) & mdl.pos_mask;
        rc.encode_bit(mdl.is_match[st][ps], 1);
        rc.encode_bit(mdl.is_rep[st], 0);
        mdl.match_len.encode(rc, len - 2u, ps);
        mdl.encode_dist(rc, dist, len);
        r[3] = r[2];
        r[2] = r[1];
        r[1] = r[0];
        r[0] = dist;
        st = LzmaModels::state_match(st);
    };

    const auto& pt = lzma_prices();
    struct Token {
        uint32_t len;
        uint32_t back;
    };
    std::vector<Token> plan;
    plan.reserve(OPT_SIZE);

    while (pos < n) {
        if (pos == 0) {
            emit_lit(0, state, reps);
            bt4.skip(0);
            ++pos;
            continue;
        }

        uint32_t m_count = 0;
        uint32_t main_len = bt4.find_matches(pos, matches.data(), m_count);
        uint32_t avail = static_cast<uint32_t>(std::min<size_t>(273u, n - pos));

        std::array<uint32_t, 4> rep_lens{0, 0, 0, 0};
        uint32_t best_rep_idx = 0;
        uint32_t best_rep_len = 0;
        for (uint32_t k = 0; k < 4u; ++k) {
            if (reps[k] < pos) {
                size_t rp = pos - reps[k] - 1u;
                uint32_t l = 0;
                while (l < avail && data[rp + l] == data[pos + l]) ++l;
                rep_lens[k] = l;
                if (l > best_rep_len) {
                    best_rep_len = l;
                    best_rep_idx = k;
                }
            }
        }

        if (best_rep_len >= LzmaBT4::NICE_LEN) {
            emit_rep(pos, best_rep_idx, best_rep_len, state, reps);
            for (uint32_t s = 1u; s < best_rep_len; ++s) bt4.skip(pos + s);
            pos += best_rep_len;
            continue;
        }
        if (main_len >= LzmaBT4::NICE_LEN && m_count > 0) {
            uint32_t md = matches[m_count - 1u].dist;
            emit_match(pos, md, main_len, state, reps);
            for (uint32_t s = 1u; s < main_len; ++s) bt4.skip(pos + s);
            pos += main_len;
            continue;
        }

        uint32_t max_end = static_cast<uint32_t>(std::min<size_t>(OPT_SIZE, n - pos));
        uint32_t len_end = std::max(1u, std::max(main_len, best_rep_len));
        if (len_end > max_end) len_end = max_end;
        for (uint32_t i = 0; i <= len_end; ++i) opt[i].price = INF_PRICE;

        opt[0].price = 0u;
        opt[0].state = state;
        opt[0].reps = reps;

        auto relax_node = [&](uint32_t cur, uint32_t c_len, uint32_t c_back, uint32_t c_price) {
            uint32_t nxt = cur + c_len;
            if (nxt > max_end) return;
            if (nxt > len_end) {
                for (uint32_t f = len_end + 1u; f <= nxt; ++f) opt[f].price = INF_PRICE;
                len_end = nxt;
            }
            if (c_price < opt[nxt].price) {
                opt[nxt].price = c_price;
                opt[nxt].pos_prev = cur;
                opt[nxt].back_prev = c_back;
            }
        };

        auto eval_cur = [&](uint32_t cur, const LzmaMatch* m_arr, uint32_t mc,
                            const std::array<uint32_t, 4>& r_lens) {
            size_t cp = pos + cur;
            uint32_t ps = static_cast<uint32_t>(cp) & mdl.pos_mask;
            int st = opt[cur].state;
            const auto& r = opt[cur].reps;
            uint32_t base_price = opt[cur].price;
            uint32_t match_price = base_price + pt.price1(mdl.is_match[st][ps]);
            uint32_t rep_match_price = match_price + pt.price1(mdl.is_rep[st]);

            uint8_t prev_b = (cp > 0) ? data[cp - 1u] : 0u;
            uint8_t mb = (st >= 7 && cp > r[0]) ? data[cp - r[0] - 1u] : 0u;
            uint32_t lit_p = base_price + pt.price0(mdl.is_match[st][ps]) +
                             mdl.price_lit(cp, prev_b, st, mb, data[cp]);
            relax_node(cur, 1u, 0xFFFFFFFFu, lit_p);

            if (r_lens[0] >= 1u) {
                uint32_t sr_p = rep_match_price + pt.price0(mdl.is_rep_g0[st]) +
                                pt.price0(mdl.is_rep0_long[st][ps]);
                relax_node(cur, 1u, 0u, sr_p);
            }

            for (uint32_t k = 0; k < 4u; ++k) {
                if (r_lens[k] < 2u) continue;
                uint32_t rp_base = mdl.price_rep(k, 2u, st, ps) -
                                   mdl.rep_len.price(0u, ps);
                uint32_t lim = std::min(r_lens[k], max_end - cur);
                for (uint32_t l = 2u; l <= lim; ++l) {
                    uint32_t p = base_price + rp_base + mdl.rep_len.price(l - 2u, ps);
                    relax_node(cur, l, k, p);
                }
            }

            if (mc > 0u) {
                uint32_t normal_p = match_price + pt.price0(mdl.is_rep[st]);
                uint32_t prev_l = 2u;
                for (uint32_t mi = 0; mi < mc; ++mi) {
                    uint32_t ml = std::min(m_arr[mi].len, max_end - cur);
                    uint32_t md = m_arr[mi].dist;
                    uint32_t dist_p3 = (ml >= 5u) ? mdl.price_dist(md, 5u) : 0u;
                    for (uint32_t l = prev_l; l <= ml; ++l) {
                        uint32_t dp = (l >= 5u) ? dist_p3 : mdl.price_dist(md, l);
                        uint32_t p = normal_p + mdl.match_len.price(l - 2u, ps) + dp;
                        relax_node(cur, l, 4u + md, p);
                    }
                    prev_l = std::max(prev_l, ml + 1u);
                }
            }
        };

        eval_cur(0u, matches.data(), m_count, rep_lens);

        uint32_t cur = 1u;
        while (cur < len_end) {
            size_t cp = pos + cur;
            uint32_t cm_count = 0;
            uint32_t c_main = bt4.find_matches(cp, matches.data(), cm_count);
            if (opt[cur].price >= INF_PRICE) {
                ++cur;
                continue;
            }
            // Materialize state and reps for opt[cur]
            uint32_t pp = opt[cur].pos_prev;
            uint32_t bp = opt[cur].back_prev;
            opt[cur].reps = opt[pp].reps;
            int pst = opt[pp].state;
            if (bp == 0xFFFFFFFFu) {
                opt[cur].state = LzmaModels::state_lit(pst);
            } else if (bp < 4u) {
                if (cur - pp == 1u && bp == 0u) {
                    opt[cur].state = LzmaModels::state_short_rep(pst);
                } else {
                    if (bp != 0u) {
                        uint32_t d = opt[cur].reps[bp];
                        for (uint32_t k = bp; k > 0u; --k) opt[cur].reps[k] = opt[cur].reps[k - 1u];
                        opt[cur].reps[0] = d;
                    }
                    opt[cur].state = LzmaModels::state_rep(pst);
                }
            } else {
                uint32_t d = bp - 4u;
                opt[cur].reps[3] = opt[cur].reps[2];
                opt[cur].reps[2] = opt[cur].reps[1];
                opt[cur].reps[1] = opt[cur].reps[0];
                opt[cur].reps[0] = d;
                opt[cur].state = LzmaModels::state_match(pst);
            }

            uint32_t c_avail = static_cast<uint32_t>(std::min<size_t>(273u, n - cp));
            std::array<uint32_t, 4> c_rep_lens{0, 0, 0, 0};
            for (uint32_t k = 0; k < 4u; ++k) {
                if (opt[cur].reps[k] < cp) {
                    size_t rp = cp - opt[cur].reps[k] - 1u;
                    uint32_t l = 0;
                    while (l < c_avail && data[rp + l] == data[cp + l]) ++l;
                    c_rep_lens[k] = l;
                }
            }
            eval_cur(cur, matches.data(), cm_count, c_rep_lens);
            if (c_main >= LzmaBT4::NICE_LEN) {
                for (uint32_t s = cur + 1u; s < len_end; ++s) bt4.skip(pos + s);
                break;
            }
            ++cur;
        }

        plan.clear();
        uint32_t trace = len_end;
        while (trace > 0u) {
            uint32_t pp = opt[trace].pos_prev;
            plan.push_back({trace - pp, opt[trace].back_prev});
            trace = pp;
        }
        for (size_t pi = plan.size(); pi-- > 0;) {
            uint32_t t_len = plan[pi].len;
            uint32_t t_back = plan[pi].back;
            if (t_back == 0xFFFFFFFFu) {
                emit_lit(pos, state, reps);
            } else if (t_back < 4u) {
                if (t_len == 1u && t_back == 0u) emit_short_rep(pos, state);
                else emit_rep(pos, t_back, t_len, state, reps);
            } else {
                emit_match(pos, t_back - 4u, t_len, state, reps);
            }
            pos += t_len;
        }
    }

    rc.finish();
    return rc.out;
}

static std::vector<uint8_t> lzma_decompress(const uint8_t* payload, size_t comp_len, size_t expected_len) {
    if (comp_len < 6u) throw std::runtime_error("Truncated LZMA block");
    uint8_t prop0 = payload[0];
    if (prop0 >= 9u * 5u * 5u) throw std::runtime_error("Invalid LZMA properties");
    int pb = prop0 / (9 * 5);
    int rem = prop0 % (9 * 5);
    int lp = rem / 9;
    int lc = rem % 9;

    LzmaModels mdl(lc, lp, pb);
    LzmaRangeDecoder rc(payload + 1u, comp_len - 1u);
    std::vector<uint8_t> out(expected_len);

    int state = 0;
    std::array<uint32_t, 4> reps{0, 0, 0, 0};
    size_t pos = 0;

    while (pos < expected_len) {
        uint32_t ps = static_cast<uint32_t>(pos) & mdl.pos_mask;
        if (rc.decode_bit(mdl.is_match[state][ps]) == 0) {
            uint8_t prev_b = (pos > 0) ? out[pos - 1u] : 0u;
            uint8_t mb = (state >= 7 && pos > reps[0]) ? out[pos - reps[0] - 1u] : 0u;
            out[pos] = mdl.decode_lit(rc, pos, prev_b, state, mb);
            ++pos;
            state = LzmaModels::state_lit(state);
        } else {
            uint32_t len;
            if (rc.decode_bit(mdl.is_rep[state]) == 1) {
                if (rc.decode_bit(mdl.is_rep_g0[state]) == 0) {
                    if (rc.decode_bit(mdl.is_rep0_long[state][ps]) == 0) {
                        if (reps[0] >= pos) throw std::runtime_error("Corrupt LZMA short rep");
                        out[pos] = out[pos - reps[0] - 1u];
                        ++pos;
                        state = LzmaModels::state_short_rep(state);
                        continue;
                    }
                    len = 2u + mdl.rep_len.decode(rc, ps);
                } else {
                    uint32_t d;
                    if (rc.decode_bit(mdl.is_rep_g1[state]) == 0) {
                        d = reps[1];
                    } else {
                        if (rc.decode_bit(mdl.is_rep_g2[state]) == 0) {
                            d = reps[2];
                        } else {
                            d = reps[3];
                            reps[3] = reps[2];
                        }
                        reps[2] = reps[1];
                    }
                    reps[1] = reps[0];
                    reps[0] = d;
                    len = 2u + mdl.rep_len.decode(rc, ps);
                }
                state = LzmaModels::state_rep(state);
            } else {
                len = 2u + mdl.match_len.decode(rc, ps);
                uint32_t dist = mdl.decode_dist(rc, len);
                reps[3] = reps[2];
                reps[2] = reps[1];
                reps[1] = reps[0];
                reps[0] = dist;
                state = LzmaModels::state_match(state);
            }
            if (reps[0] >= pos || pos + len > expected_len) {
                throw std::runtime_error("Corrupt LZMA match");
            }
            size_t src = pos - reps[0] - 1u;
            for (uint32_t i = 0; i < len; ++i) {
                out[pos + i] = out[src + i];
            }
            pos += len;
        }
    }
    return out;
}

static bool looks_like_text(const uint8_t* data, size_t n) {
    if (n < 4096) return false;
    static constexpr size_t WIN = 4096;
    static constexpr size_t NUM_WINS = 4;
    size_t total = 0;
    size_t ascii_ok = 0;
    for (size_t w = 0; w < NUM_WINS; ++w) {
        size_t start = (w * (n - WIN)) / (NUM_WINS - 1);
        for (size_t i = 0; i < WIN; ++i) {
            uint8_t b = data[start + i];
            ++total;
            if (b == 0u || (b < 0x20u && b != '\n' && b != '\r' && b != '\t')) {
                return false;
            }
            if ((b >= 0x20u && b <= 0x7Eu) || b == '\n' || b == '\r' || b == '\t') {
                ++ascii_ok;
            }
        }
    }
    return ascii_ok * 100u >= total * 90u;
}


static std::vector<uint8_t> byte_shuffle_encode(const uint8_t* data, size_t n, uint8_t stride, uint8_t mode) {
    std::vector<uint8_t> out(n);
    size_t count = n / stride;
    size_t rem = n % stride;
    if (mode == 2 && stride == 2) {
        uint8_t* p0 = out.data();
        uint8_t* p1 = out.data() + count;
        for (size_t i = 0; i < count; ++i) {
            uint16_t v = static_cast<uint16_t>(data[i * 2]) |
                         (static_cast<uint16_t>(data[i * 2 + 1]) << 8);
            uint16_t r = static_cast<uint16_t>((v << 1) | (v >> 15));
            p0[i] = static_cast<uint8_t>(r >> 8);
            p1[i] = static_cast<uint8_t>(r & 0xFFu);
        }
    } else if (mode == 3 && (stride == 2 || stride == 4 || stride == 8)) {
        if (stride == 2) {
            uint8_t* p0 = out.data();
            uint8_t* p1 = out.data() + count;
            uint16_t prev = 0;
            for (size_t i = 0; i < count; ++i) {
                uint16_t v = static_cast<uint16_t>(data[i * 2]) |
                             (static_cast<uint16_t>(data[i * 2 + 1]) << 8);
                uint16_t d = static_cast<uint16_t>(v - prev);
                prev = v;
                p0[i] = static_cast<uint8_t>(d & 0xFFu);
                p1[i] = static_cast<uint8_t>(d >> 8);
            }
        } else if (stride == 4) {
            uint8_t* p0 = out.data();
            uint8_t* p1 = out.data() + count;
            uint8_t* p2 = out.data() + 2 * count;
            uint8_t* p3 = out.data() + 3 * count;
            uint32_t prev = 0;
            for (size_t i = 0; i < count; ++i) {
                uint32_t v = read_u32_le(data + i * 4);
                uint32_t d = v - prev;
                prev = v;
                p0[i] = static_cast<uint8_t>(d & 0xFFu);
                p1[i] = static_cast<uint8_t>((d >> 8) & 0xFFu);
                p2[i] = static_cast<uint8_t>((d >> 16) & 0xFFu);
                p3[i] = static_cast<uint8_t>((d >> 24) & 0xFFu);
            }
        } else {
            uint64_t prev = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t v = read_u64_le(data + i * 8);
                uint64_t d = v - prev;
                prev = v;
                for (uint8_t k = 0; k < 8; ++k) {
                    out[static_cast<size_t>(k) * count + i] = static_cast<uint8_t>((d >> (k * 8)) & 0xFFu);
                }
            }
        }
    } else {
        for (uint8_t k = 0; k < stride; ++k) {
            uint8_t* dst = out.data() + static_cast<size_t>(k) * count;
            for (size_t i = 0; i < count; ++i) {
                dst[i] = data[i * stride + k];
            }
        }
        if (mode == 1 && count > 0) {
            for (size_t i = count - 1; i >= 1; --i) {
                out[i] = static_cast<uint8_t>(out[i] - out[i - 1]);
            }
        } else if (mode == 4 && count > 0) {
            for (uint8_t k = 0; k < stride; ++k) {
                uint8_t* p = out.data() + static_cast<size_t>(k) * count;
                for (size_t i = count - 1; i >= 1; --i) {
                    p[i] = static_cast<uint8_t>(p[i] - p[i - 1]);
                }
            }
        }
    }
    if (rem > 0) {
        std::memcpy(out.data() + static_cast<size_t>(stride) * count,
                    data + count * stride, rem);
    }
    return out;
}

static std::vector<uint8_t> byte_shuffle_decode(const uint8_t* data, size_t n, uint8_t stride, uint8_t mode) {
    std::vector<uint8_t> out(n);
    size_t count = n / stride;
    size_t rem = n % stride;
    if (mode == 2 && stride == 2) {
        const uint8_t* p0 = data;
        const uint8_t* p1 = data + count;
        for (size_t i = 0; i < count; ++i) {
            uint16_t r = (static_cast<uint16_t>(p0[i]) << 8) | static_cast<uint16_t>(p1[i]);
            uint16_t v = static_cast<uint16_t>((r >> 1) | (r << 15));
            out[i * 2] = static_cast<uint8_t>(v & 0xFFu);
            out[i * 2 + 1] = static_cast<uint8_t>(v >> 8);
        }
    } else if (mode == 3 && (stride == 2 || stride == 4 || stride == 8)) {
        if (stride == 2) {
            const uint8_t* p0 = data;
            const uint8_t* p1 = data + count;
            uint16_t acc = 0;
            for (size_t i = 0; i < count; ++i) {
                uint16_t d = static_cast<uint16_t>(p0[i]) | (static_cast<uint16_t>(p1[i]) << 8);
                acc = static_cast<uint16_t>(acc + d);
                out[i * 2] = static_cast<uint8_t>(acc & 0xFFu);
                out[i * 2 + 1] = static_cast<uint8_t>(acc >> 8);
            }
        } else if (stride == 4) {
            const uint8_t* p0 = data;
            const uint8_t* p1 = data + count;
            const uint8_t* p2 = data + 2 * count;
            const uint8_t* p3 = data + 3 * count;
            uint32_t acc = 0;
            for (size_t i = 0; i < count; ++i) {
                uint32_t d = static_cast<uint32_t>(p0[i]) |
                             (static_cast<uint32_t>(p1[i]) << 8) |
                             (static_cast<uint32_t>(p2[i]) << 16) |
                             (static_cast<uint32_t>(p3[i]) << 24);
                acc += d;
                out[i * 4] = static_cast<uint8_t>(acc & 0xFFu);
                out[i * 4 + 1] = static_cast<uint8_t>((acc >> 8) & 0xFFu);
                out[i * 4 + 2] = static_cast<uint8_t>((acc >> 16) & 0xFFu);
                out[i * 4 + 3] = static_cast<uint8_t>((acc >> 24) & 0xFFu);
            }
        } else {
            uint64_t acc = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t d = 0;
                for (uint8_t k = 0; k < 8; ++k) {
                    d |= static_cast<uint64_t>(data[static_cast<size_t>(k) * count + i]) << (k * 8);
                }
                acc += d;
                for (uint8_t k = 0; k < 8; ++k) {
                    out[i * 8 + k] = static_cast<uint8_t>((acc >> (k * 8)) & 0xFFu);
                }
            }
        }
    } else {
        if (mode == 4 && count > 0) {
            for (uint8_t k = 0; k < stride; ++k) {
                const uint8_t* src_p = data + static_cast<size_t>(k) * count;
                uint8_t acc = 0;
                for (size_t i = 0; i < count; ++i) {
                    acc = static_cast<uint8_t>(acc + src_p[i]);
                    out[i * stride + k] = acc;
                }
            }
        } else {
            std::vector<uint8_t> plane0_tmp;
            const uint8_t* p0 = data;
            if (mode == 1 && count > 0) {
                plane0_tmp.assign(data, data + count);
                for (size_t i = 1; i < count; ++i) {
                    plane0_tmp[i] = static_cast<uint8_t>(plane0_tmp[i] + plane0_tmp[i - 1]);
                }
                p0 = plane0_tmp.data();
            }
            for (size_t i = 0; i < count; ++i) {
                out[i * stride] = p0[i];
            }
            for (uint8_t k = 1; k < stride; ++k) {
                const uint8_t* src_p = data + static_cast<size_t>(k) * count;
                for (size_t i = 0; i < count; ++i) {
                    out[i * stride + k] = src_p[i];
                }
            }
        }
    }
    if (rem > 0) {
        std::memcpy(out.data() + count * stride,
                    data + static_cast<size_t>(stride) * count, rem);
    }
    return out;
}

static uint8_t probe_shuffle_stride(const uint8_t* data, size_t n, uint8_t& out_mode) {
    out_mode = 0;
    if (n < 128) return 0;
    std::vector<uint8_t> sample;
    if (n <= 16384u) {
        sample.assign(data, data + n);
    } else {
        static constexpr size_t WIN = 4096u;
        static constexpr size_t NUM_WINS = 4u;
        sample.reserve(WIN * NUM_WINS);
        for (size_t w = 0; w < NUM_WINS; ++w) {
            size_t start = (w * (n - WIN)) / (NUM_WINS - 1u);
            sample.insert(sample.end(), data + start, data + start + WIN);
        }
    }
    double raw_ent = window_entropy(sample.data(), sample.size());
    if (raw_ent < 3.5) return 0;

    uint8_t best_stride = 0;
    uint8_t best_mode = 0;
    double best_score = raw_ent;

    auto eval_candidate = [&](uint8_t stride, uint8_t mode) {
        size_t count = sample.size() / stride;
        if (count < 32) return;
        auto enc = byte_shuffle_encode(sample.data(), count * stride, stride, mode);
        double min_pe = 8.0, sum_pe = 0.0;
        for (uint8_t k = 0; k < stride; ++k) {
            double pe = window_entropy(enc.data() + static_cast<size_t>(k) * count, count);
            if (pe < min_pe) min_pe = pe;
            sum_pe += pe;
        }
        double avg_pe = sum_pe / static_cast<double>(stride);
        if ((min_pe + 0.45 < raw_ent && min_pe < 6.8) || (avg_pe + 0.35 < raw_ent)) {
            double score = avg_pe;
            if (score + 0.08 < best_score) {
                best_score = score;
                best_stride = stride;
                best_mode = mode;
            } else if (best_stride == 0 && (min_pe + 0.55 < raw_ent && min_pe < 6.8)) {
                best_score = score;
                best_stride = stride;
                best_mode = mode;
            }
        }
    };

    eval_candidate(2, 0);
    eval_candidate(2, 2);
    eval_candidate(2, 3);
    eval_candidate(2, 4);
    eval_candidate(4, 0);
    eval_candidate(4, 3);
    eval_candidate(4, 4);
    eval_candidate(8, 0);
    eval_candidate(8, 3);
    eval_candidate(8, 4);

    // Autocorrelation lag probe (equality + linear delta equality) for arbitrary/prime strides (3..32)
    size_t lag_win = std::min<size_t>(4096u, sample.size());
    uint8_t top_lag[3] = {0, 0, 0};
    uint32_t top_eq[3] = {0, 0, 0};
    uint32_t min_eq_thresh = static_cast<uint32_t>(lag_win / 24u);
    for (uint8_t lag = 3; lag <= 32; ++lag) {
        if (lag == 4 || lag == 8) continue;
        uint32_t eq = 0;
        for (size_t i = lag * 2u; i < lag_win; ++i) {
            uint8_t d1 = static_cast<uint8_t>(sample[i] - sample[i - lag]);
            uint8_t d0 = static_cast<uint8_t>(sample[i - lag] - sample[i - lag * 2u]);
            if (sample[i] == sample[i - lag] || d1 == d0) ++eq;
        }
        if (eq > min_eq_thresh) {
            for (int k = 0; k < 3; ++k) {
                if (eq > top_eq[k]) {
                    for (int m = 2; m > k; --m) {
                        top_eq[m] = top_eq[m - 1];
                        top_lag[m] = top_lag[m - 1];
                    }
                    top_eq[k] = eq;
                    top_lag[k] = lag;
                    break;
                }
            }
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (top_lag[k] != 0) {
            eval_candidate(top_lag[k], 0);
            eval_candidate(top_lag[k], 4);
        }
    }

    out_mode = best_mode;
    return best_stride;
}

static std::vector<uint8_t> compress_core(const uint8_t* raw, size_t raw_len, bool use_bcj,
                                                uint8_t& out_flags, double decode_floor_mbps = 0.0,
                                                bool allow_lzma = true) {
    out_flags = 0;
    if (looks_incompressible(raw, raw_len)) {
        out_flags = FLAG_RAW;
        return std::vector<uint8_t>(raw, raw + raw_len);
    }

    // Path A: x86/x86-64 or ARM64 ELF binary -> BCJ + min(RawContextMixer, LZ77_SEQ)
    if (use_bcj && is_supported_elf(raw, raw_len)) {
        std::vector<uint8_t> work(raw, raw + raw_len);
        if (is_arm64_elf(raw, raw_len)) bcj_arm64_encode(work);
        else bcj_x86_encode(work);

        if (decode_floor_mbps > 4.0) {
            std::vector<uint8_t> lz_bcj;
            if (decode_floor_mbps <= 200.0) {
                lz_bcj = lz77_seq_compress(work.data(), work.size());
            }
            if (!lz_bcj.empty() && lz_bcj.size() < raw_len) {
                out_flags = FLAG_BCJ | FLAG_LZ77_SEQ;
                return lz_bcj;
            }
            out_flags = FLAG_RAW;
            return std::vector<uint8_t>(raw, raw + raw_len);
        }

        std::vector<uint8_t> lzma_bcj;
        if (decode_floor_mbps <= 20.0 && work.size() >= 256u) {
            lzma_bcj = lzma_compress(work.data(), work.size());
        }
        std::vector<uint8_t> lz_bcj;
        if (lzma_bcj.empty() || lzma_bcj.size() >= raw_len) {
            lz_bcj = lz77_seq_compress(work.data(), work.size());
        }
        std::vector<uint8_t> encoded;
        if (lzma_bcj.empty()) {
            RawContextMixer mx(work.size());
            ArithmeticEncoder enc;
            enc.out.reserve(work.size() / 2 + 32);
            for (uint8_t byte : work) {
                for (int s = 7; s >= 0; --s) {
                    int bit = (byte >> s) & 1;
                    enc.encode_bit(bit, mx.predict());
                    mx.update(bit);
                }
            }
            encoded = enc.finish();
        }
        size_t best_sz = raw_len;
        uint8_t best_f = FLAG_RAW;
        const std::vector<uint8_t>* best_ptr = nullptr;
        if (!lz_bcj.empty() && lz_bcj.size() < best_sz) {
            best_sz = lz_bcj.size(); best_f = FLAG_BCJ | FLAG_LZ77_SEQ; best_ptr = &lz_bcj;
        }
        if (!encoded.empty() && encoded.size() < best_sz) {
            best_sz = encoded.size(); best_f = FLAG_BCJ; best_ptr = &encoded;
        }
        if (!lzma_bcj.empty() && lzma_bcj.size() < best_sz) {
            best_sz = lzma_bcj.size(); best_f = FLAG_BCJ | FLAG_LZMA; best_ptr = &lzma_bcj;
        }
        if (best_ptr != nullptr) {
            out_flags = best_f;
            return *best_ptr;
        }
        out_flags = FLAG_RAW;
        return std::vector<uint8_t>(raw, raw + raw_len);
    }

    // Zero-waste Engine Router: pure text/JSONL/logs jump straight to LZP+BWT
    bool is_text = looks_like_text(raw, raw_len);
    size_t raw_noise = 0;
    std::vector<uint8_t> lz77_payload;
    uint8_t best_flags = FLAG_RAW;
    size_t best_len = raw_len;

    bool tried_lzma_first = false;
    if (allow_lzma && !is_text && decode_floor_mbps <= 20.0 && raw_len >= 3u * 1024u * 1024u) {
        tried_lzma_first = true;
        auto lzma_payload = lzma_compress(raw, raw_len);
        if (lzma_payload.size() < raw_len) {
            out_flags = FLAG_LZMA;
            return lzma_payload;
        }
    }

    if (!is_text && decode_floor_mbps <= 200.0) {
        lz77_payload = lz77_seq_compress(raw, raw_len, &raw_noise);
        if (lz77_payload.size() < raw_len) {
            best_flags = FLAG_LZ77_SEQ;
            best_len = lz77_payload.size();
        }
    }

    // Path C: LZP/BWT + MTFContextMixer (run only on text; SHUF non-text uses LZ77_SEQ)
    if (is_text && decode_floor_mbps <= 20.0 && raw_len >= 64 && raw_len <= 32u * 1024u * 1024u && raw_noise * 100u < best_len * 75u) {
        auto try_bwt_mtf = [&](const uint8_t* src_ptr, size_t src_len, bool with_lzp,
                               uint8_t esc_byte, size_t limit_len,
                               std::vector<uint8_t>& out_payload, bool& out_use_wfc) -> bool {
            out_use_wfc = false;
            if (src_len < 64 || src_len > 32u * 1024u * 1024u) return false;
            uint32_t primary = 0;
            auto bwt = bwt_encode(src_ptr, src_len, primary);
            auto mtf = mtf_zrle_encode(bwt.data(), bwt.size());
            if (mtf.size() < static_cast<size_t>(src_len * 0.96)) {
                auto wfc = wfc_zrle_encode(bwt.data(), bwt.size());
                if (wfc.size() < mtf.size()) {
                    mtf = std::move(wfc);
                    out_use_wfc = true;
                }
            }
            // Skip Context Mixing if MTF/WFC+ZRLE isn't competitive with best_len
            if (mtf.size() >= static_cast<size_t>(src_len * 0.92)) return false;
            if (mtf.size() > limit_len * 4 + 512) return false;

            MTFContextMixer mx;
            ArithmeticEncoder enc;
            enc.out.reserve(mtf.size() / 2 + 32);
            for (uint8_t byte : mtf) {
                for (int s = 7; s >= 0; --s) {
                    int bit = (byte >> s) & 1;
                    enc.encode_bit(bit, mx.predict());
                    mx.update(bit);
                }
            }
            auto encoded = enc.finish();
            size_t header_sz = with_lzp ? 13 : 8;
            out_payload.clear();
            out_payload.reserve(header_sz + encoded.size());
            if (with_lzp) {
                out_payload.push_back(esc_byte);
                write_u32_le(out_payload, static_cast<uint32_t>(src_len));
            }
            write_u32_le(out_payload, primary);
            write_u32_le(out_payload, static_cast<uint32_t>(mtf.size()));
            out_payload.insert(out_payload.end(), encoded.begin(), encoded.end());
            return out_payload.size() < limit_len;
        };

        std::vector<uint8_t> bwt_payload;
        bool bwt_ok = false;
        uint8_t bwt_flags = FLAG_BWT;

        bool lzp_tried_bwt = false;
        bool use_wfc = false;
        if (raw_len >= 256) {
            bool run_lzp = true;
            if (raw_len >= 512u * 1024u) {
                const size_t sample_len = 256u * 1024u;
                uint8_t s_esc = 0;
                auto s_lzp = lzp_encode(raw, sample_len, s_esc);
                run_lzp = (s_lzp.size() * 100u < sample_len * 55u);
            }
            if (run_lzp) {
                uint8_t lzp_esc = 0;
                auto lzp = lzp_encode(raw, raw_len, lzp_esc);
                if (lzp.size() * 100u < raw_len * 55u) {
                    lzp_tried_bwt = true;
                    if (try_bwt_mtf(lzp.data(), lzp.size(), true, lzp_esc, best_len, bwt_payload, use_wfc)) {
                        bwt_ok = true;
                        bwt_flags = static_cast<uint8_t>(FLAG_BWT | FLAG_LZP | (use_wfc ? FLAG_BWT_WFC : 0));
                    }
                }
            }
        }
        if (!bwt_ok && !lzp_tried_bwt) {
            if (try_bwt_mtf(raw, raw_len, false, 0, best_len, bwt_payload, use_wfc)) {
                bwt_ok = true;
                bwt_flags = static_cast<uint8_t>(FLAG_BWT | (use_wfc ? FLAG_BWT_WFC : 0));
            }
        }
        if (bwt_ok) {
            best_flags = bwt_flags;
            best_len = bwt_payload.size();
            lz77_payload = std::move(bwt_payload);
        }
    }

    // Path D: LZMA-class Engine (BT4 + Matched Literal + Range Coder) for structured/binary data
    if (!tried_lzma_first && allow_lzma && !is_text && decode_floor_mbps <= 20.0 && raw_len >= 256u && best_len * 12u > raw_len) {
        auto lzma_payload = lzma_compress(raw, raw_len);
        if (lzma_payload.size() < best_len) {
            out_flags = FLAG_LZMA;
            return lzma_payload;
        }
    }
    if (best_flags != FLAG_RAW && best_flags != FLAG_LZ77_SEQ) {
        out_flags = best_flags;
        return lz77_payload;
    }

    if (is_text && decode_floor_mbps <= 200.0) {
        lz77_payload = lz77_seq_compress(raw, raw_len, &raw_noise);
        if (lz77_payload.size() < raw_len) {
            out_flags = FLAG_LZ77_SEQ;
            return lz77_payload;
        }
    }
    if (best_flags == FLAG_LZ77_SEQ) {
        out_flags = best_flags;
        return lz77_payload;
    }
    out_flags = FLAG_RAW;
    return std::vector<uint8_t>(raw, raw + raw_len);
}

static std::vector<uint8_t> compress_split_or_core(const uint8_t* raw, size_t raw_len, bool use_bcj,
                                                   uint8_t& out_flags, double decode_floor_mbps = 0.0,
                                                   bool allow_lzma = true) {
    if (raw_len >= 65536 && !(use_bcj && is_supported_elf(raw, raw_len))) {
        size_t comp_bytes = 0, raw_bytes = 0;
        auto spans = analyze_entropy_spans(raw, raw_len, comp_bytes, raw_bytes);
        if (raw_bytes == raw_len) {
            out_flags = FLAG_RAW;
            return std::vector<uint8_t>(raw, raw + raw_len);
        }
        if (spans.size() > 1 && comp_bytes >= 4096 && raw_bytes >= 4096) {
            std::vector<uint8_t> comp_buf;
            std::vector<uint8_t> raw_buf;
            comp_buf.reserve(comp_bytes);
            raw_buf.reserve(raw_bytes);
            size_t off = 0;
            for (const auto& sp : spans) {
                if (sp.is_raw) raw_buf.insert(raw_buf.end(), raw + off, raw + off + sp.len);
                else comp_buf.insert(comp_buf.end(), raw + off, raw + off + sp.len);
                off += sp.len;
            }
            uint8_t sub_flags = 0;
            auto comp_payload = compress_core(comp_buf.data(), comp_buf.size(), false, sub_flags, decode_floor_mbps, allow_lzma);

            std::vector<uint8_t> out;
            out.reserve(4 + spans.size() * 5 + 9 + comp_payload.size() + raw_buf.size());
            write_u32_le(out, static_cast<uint32_t>(spans.size()));
            for (const auto& sp : spans) {
                out.push_back(sp.is_raw ? 1u : 0u);
                write_u32_le(out, sp.len);
            }
            out.push_back(sub_flags);
            write_u32_le(out, static_cast<uint32_t>(comp_buf.size()));
            write_u32_le(out, static_cast<uint32_t>(comp_payload.size()));
            out.insert(out.end(), comp_payload.begin(), comp_payload.end());
            out.insert(out.end(), raw_buf.begin(), raw_buf.end());

            if (out.size() < raw_len) {
                out_flags = FLAG_SPLIT;
                return out;
            }
            out_flags = FLAG_RAW;
            return std::vector<uint8_t>(raw, raw + raw_len);
        }
    }
    return compress_core(raw, raw_len, use_bcj, out_flags, decode_floor_mbps, allow_lzma);
}

static void explore_block(const uint8_t* raw, size_t raw_len, bool use_bcj, uint64_t block_idx) {
    auto ms_since = [](std::chrono::steady_clock::time_point t0) -> double {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    };
    auto log_eng = [&](const char* eng, size_t sz, double ms) {
        std::fprintf(stderr, "EXPLORE\t%llu\t%zu\t%zu\t%s\t%.2f\n",
                     static_cast<unsigned long long>(block_idx), raw_len, sz, eng, ms);
    };

    // RAW
    log_eng("RAW", raw_len, 0.0);

    // ELF/BCJ path
    if (use_bcj && is_supported_elf(raw, raw_len)) {
        std::vector<uint8_t> work(raw, raw + raw_len);
        if (is_arm64_elf(raw, raw_len)) bcj_arm64_encode(work);
        else bcj_x86_encode(work);

        {
            auto t0 = std::chrono::steady_clock::now();
            auto out = lz77_seq_compress(work.data(), work.size());
            log_eng("BCJ+LZ77_SEQ", out.size(), ms_since(t0));
        }
        {
            auto t0 = std::chrono::steady_clock::now();
            RawContextMixer mx(work.size());
            ArithmeticEncoder enc;
            enc.out.reserve(work.size() / 2 + 32);
            for (uint8_t byte : work) {
                for (int s = 7; s >= 0; --s) {
                    int bit = (byte >> s) & 1;
                    enc.encode_bit(bit, mx.predict());
                    mx.update(bit);
                }
            }
            auto out = enc.finish();
            log_eng("BCJ+RAW_CM", out.size(), ms_since(t0));
        }
        if (work.size() >= 256u) {
            auto t0 = std::chrono::steady_clock::now();
            auto out = lzma_compress(work.data(), work.size());
            log_eng("BCJ+LZMA", out.size(), ms_since(t0));
        }
        return;
    }

    // LZ77_SEQ
    {
        auto t0 = std::chrono::steady_clock::now();
        auto out = lz77_seq_compress(raw, raw_len);
        log_eng("LZ77_SEQ", out.size(), ms_since(t0));
    }

    // BWT_MTF / BWT_WFC (raw) and LZP+BWT_MTF / LZP+BWT_WFC
    if (raw_len >= 64u && raw_len <= 32u * 1024u * 1024u) {
        auto run_bwt_cm = [&](const uint8_t* ptr, size_t len, bool with_lzp, uint8_t esc, bool use_wfc, const char* name) {
            auto t0 = std::chrono::steady_clock::now();
            uint32_t primary = 0;
            auto bwt = bwt_encode(ptr, len, primary);
            auto mtf = use_wfc ? wfc_zrle_encode(bwt.data(), bwt.size()) : mtf_zrle_encode(bwt.data(), bwt.size());
            MTFContextMixer mx;
            ArithmeticEncoder enc;
            enc.out.reserve(mtf.size() / 2 + 32);
            for (uint8_t byte : mtf) {
                for (int s = 7; s >= 0; --s) {
                    int bit = (byte >> s) & 1;
                    enc.encode_bit(bit, mx.predict());
                    mx.update(bit);
                }
            }
            auto encoded = enc.finish();
            (void)esc;
            size_t header_sz = with_lzp ? 13 : 8;
            log_eng(name, header_sz + encoded.size(), ms_since(t0));
        };
        run_bwt_cm(raw, raw_len, false, 0, false, "BWT_MTF");
        run_bwt_cm(raw, raw_len, false, 0, true, "BWT_WFC");
        if (raw_len >= 256u) {
            uint8_t lzp_esc = 0;
            auto t0 = std::chrono::steady_clock::now();
            auto lzp = lzp_encode(raw, raw_len, lzp_esc);
            double lzp_ms = ms_since(t0);
            if (lzp.size() >= 64u && lzp.size() < raw_len) {
                auto t1 = std::chrono::steady_clock::now();
                uint32_t primary = 0;
                auto bwt = bwt_encode(lzp.data(), lzp.size(), primary);
                auto mtf = mtf_zrle_encode(bwt.data(), bwt.size());
                MTFContextMixer mx;
                ArithmeticEncoder enc;
                for (uint8_t byte : mtf) {
                    for (int s = 7; s >= 0; --s) {
                        int bit = (byte >> s) & 1;
                        enc.encode_bit(bit, mx.predict());
                        mx.update(bit);
                    }
                }
                auto encoded = enc.finish();
                log_eng("LZP+BWT_MTF", 13 + encoded.size(), lzp_ms + ms_since(t1));
            }
        }
    }

    // LZMA
    if (raw_len >= 256u) {
        auto t0 = std::chrono::steady_clock::now();
        auto out = lzma_compress(raw, raw_len);
        log_eng("LZMA", out.size(), ms_since(t0));
    }

    // SHUF probe
    if (!looks_like_text(raw, raw_len)) {
        uint8_t best_mode = 0;
        uint8_t best_stride = probe_shuffle_stride(raw, raw_len, best_mode);
        if (best_stride != 0) {
            auto t0 = std::chrono::steady_clock::now();
            auto shuffled = byte_shuffle_encode(raw, raw_len, best_stride, best_mode);
            uint8_t sub_flags = 0;
            auto sub_payload = compress_split_or_core(shuffled.data(), shuffled.size(), false, sub_flags, 0.0, false);
            log_eng("SHUF", 2u + sub_payload.size(), ms_since(t0));
        }
    }
}

static std::vector<uint8_t> compress_block(const uint8_t* raw, size_t raw_len, bool use_bcj,
                                           uint8_t& out_flags, uint32_t& out_crc, double decode_floor_mbps = 0.0) {
    out_crc = crc32_calc(raw, raw_len);
    bool is_elf = use_bcj && is_supported_elf(raw, raw_len);
    uint8_t best_stride = 0;
    uint8_t best_mode = 0;
    if (!is_elf && !looks_like_text(raw, raw_len)) {
        best_stride = probe_shuffle_stride(raw, raw_len, best_mode);
    }

    std::vector<uint8_t> shuf_out;
    uint8_t shuf_flags = FLAG_RAW;
    bool has_shuf = false;
    if (best_stride != 0) {
        auto shuffled = byte_shuffle_encode(raw, raw_len, best_stride, best_mode);
        uint8_t sub_flags = 0;
        auto sub_payload = compress_split_or_core(shuffled.data(), shuffled.size(), false, sub_flags, decode_floor_mbps, false);
        if (!(sub_flags & FLAG_RAW) && 2u + sub_payload.size() < raw_len) {
            shuf_out.reserve(2u + sub_payload.size());
            shuf_out.push_back(best_stride);
            shuf_out.push_back(best_mode);
            shuf_out.insert(shuf_out.end(), sub_payload.begin(), sub_payload.end());
            shuf_flags = static_cast<uint8_t>(FLAG_SHUFFLE | sub_flags);
            has_shuf = true;
            if (best_mode != 4u || shuf_out.size() * 4u <= raw_len || decode_floor_mbps > 20.0) {
                out_flags = shuf_flags;
                return shuf_out;
            }
        }
    }

    uint8_t raw_flags = 0;
    auto raw_out = compress_split_or_core(raw, raw_len, use_bcj, raw_flags, decode_floor_mbps);
    if (has_shuf && shuf_out.size() <= raw_out.size()) {
        out_flags = shuf_flags;
        return shuf_out;
    }
    out_flags = raw_flags;
    return raw_out;
}

static std::vector<uint8_t> decompress_core(const uint8_t* payload, size_t comp_len,
                                            size_t raw_len, uint8_t flags) {
    if (raw_len == 0 || raw_len > MAX_BLOCK_SIZE) {
        throw std::runtime_error("Invalid block raw length");
    }
    std::vector<uint8_t> work;
    if (flags & FLAG_SHUFFLE) {
        if (comp_len < 2) throw std::runtime_error("Truncated shuffle header");
        uint8_t stride = payload[0];
        uint8_t mode = payload[1];
        if (stride < 2 || stride > 64) throw std::runtime_error("Invalid shuffle stride");
        if (mode > 4) throw std::runtime_error("Invalid shuffle mode");
        work = decompress_core(payload + 2, comp_len - 2, raw_len,
                               static_cast<uint8_t>(flags & ~FLAG_SHUFFLE));
        work = byte_shuffle_decode(work.data(), work.size(), stride, mode);
    } else if (flags & FLAG_RAW) {
        if (comp_len != raw_len) throw std::runtime_error("Corrupt raw block length");
        work.assign(payload, payload + comp_len);
    } else if ((flags & (FLAG_LZ77_SEQ | FLAG_BWT | 128u)) == FLAG_LZMA) {
        work = lzma_decompress(payload, comp_len, raw_len);
    } else if (flags & FLAG_LZ77_SEQ) {
        work = lz77_seq_decompress(payload, comp_len, raw_len);
    } else {
        size_t off = 0;
        uint8_t lzp_esc = 0;
        size_t pre_bwt_len = raw_len;
        if (flags & FLAG_LZP) {
            if (comp_len < 5) throw std::runtime_error("Truncated LZP header");
            lzp_esc = payload[0];
            pre_bwt_len = read_u32_le(payload + 1);
            if (pre_bwt_len == 0 || pre_bwt_len > raw_len) {
                throw std::runtime_error("Invalid LZP length");
            }
            off = 5;
        }

        if (flags & FLAG_BWT) {
            if (off + 8 > comp_len) throw std::runtime_error("Truncated BWT header");
            uint32_t primary = read_u32_le(payload + off);
            uint32_t mtf_len = read_u32_le(payload + off + 4);
            if (primary >= pre_bwt_len || mtf_len > pre_bwt_len) {
                throw std::runtime_error("Invalid BWT length");
            }
            off += 8;
            MTFContextMixer mx;
            ArithmeticDecoder dec(payload + off, comp_len - off);
            std::vector<uint8_t> mtf_out(mtf_len);
            for (uint32_t idx = 0; idx < mtf_len; ++idx) {
                uint8_t byte = 0;
                for (int s = 0; s < 8; ++s) {
                    int bit = dec.decode_bit(mx.predict());
                    mx.update(bit);
                    byte = static_cast<uint8_t>((byte << 1) | static_cast<uint8_t>(bit));
                }
                mtf_out[idx] = byte;
            }
            auto bwt_data = (flags & FLAG_BWT_WFC)
                                ? wfc_zrle_decode(mtf_out.data(), mtf_out.size(), pre_bwt_len)
                                : mtf_zrle_decode(mtf_out.data(), mtf_out.size(), pre_bwt_len);
            work = bwt_decode(bwt_data.data(), bwt_data.size(), primary);
        } else {
            RawContextMixer mx(pre_bwt_len);
            ArithmeticDecoder dec(payload + off, comp_len - off);
            work.resize(pre_bwt_len);
            for (size_t idx = 0; idx < pre_bwt_len; ++idx) {
                uint8_t byte = 0;
                for (int s = 0; s < 8; ++s) {
                    int bit = dec.decode_bit(mx.predict());
                    mx.update(bit);
                    byte = static_cast<uint8_t>((byte << 1) | static_cast<uint8_t>(bit));
                }
                work[idx] = byte;
            }
        }

        if (flags & FLAG_LZP) {
            work = lzp_decode(work.data(), work.size(), lzp_esc, raw_len);
        }
    }

    if (flags & FLAG_BCJ) {
        if (is_arm64_elf(work.data(), work.size())) bcj_arm64_decode(work);
        else bcj_x86_decode(work);
    }
    if (work.size() != raw_len) {
        throw std::runtime_error("Decompressed block size mismatch");
    }
    return work;
}

static std::vector<uint8_t> decompress_block(const uint8_t* payload, size_t comp_len,
                                             size_t raw_len, uint8_t flags, uint32_t expected_crc) {
    bool has_shuffle = (flags & FLAG_SHUFFLE) != 0;
    uint8_t shuffle_stride = 0;
    uint8_t shuffle_mode = 0;
    if (has_shuffle) {
        if (comp_len < 2) throw std::runtime_error("Truncated shuffle header");
        shuffle_stride = payload[0];
        shuffle_mode = payload[1];
        if (shuffle_stride < 2 || shuffle_stride > 64) throw std::runtime_error("Invalid shuffle stride");
        if (shuffle_mode > 4) throw std::runtime_error("Invalid shuffle mode");
        payload += 2;
        comp_len -= 2;
        flags = static_cast<uint8_t>(flags & ~FLAG_SHUFFLE);
    }

    std::vector<uint8_t> out;
    if (flags & FLAG_SPLIT) {
        if (comp_len < 4) throw std::runtime_error("Truncated split header");
        uint32_t num_spans = read_u32_le(payload);
        if (num_spans == 0 || num_spans > raw_len) {
            throw std::runtime_error("Invalid split span count");
        }
        uint64_t table_end = 4ULL + static_cast<uint64_t>(num_spans) * 5ULL + 9ULL;
        if (table_end > comp_len) {
            throw std::runtime_error("Truncated split span table");
        }
        size_t pos = 4;
        std::vector<SpanInfo> spans(num_spans);
        size_t total_raw_span_len = 0;
        size_t total_all_span_len = 0;
        for (uint32_t i = 0; i < num_spans; ++i) {
            spans[i].is_raw = (payload[pos] != 0);
            spans[i].len = read_u32_le(payload + pos + 1);
            if (spans[i].len == 0 || spans[i].len > raw_len - total_all_span_len) {
                throw std::runtime_error("Invalid split span length");
            }
            total_all_span_len += spans[i].len;
            if (spans[i].is_raw) total_raw_span_len += spans[i].len;
            pos += 5;
        }
        uint8_t sub_flags = payload[pos];
        uint32_t comp_raw_len = read_u32_le(payload + pos + 1);
        uint32_t comp_pay_len = read_u32_le(payload + pos + 5);
        pos += 9;
        if (comp_raw_len > raw_len || total_raw_span_len + comp_raw_len != raw_len) {
            throw std::runtime_error("Invalid split compressed length");
        }
        if (static_cast<uint64_t>(comp_pay_len) > comp_len - pos || comp_pay_len > comp_raw_len) {
            throw std::runtime_error("Truncated split compressed payload");
        }
        auto comp_buf = decompress_core(payload + pos, comp_pay_len, comp_raw_len, sub_flags);
        pos += comp_pay_len;
        size_t raw_avail = comp_len - pos;
        if (raw_avail < total_raw_span_len) {
            throw std::runtime_error("Split raw span overflow");
        }
        size_t pad_len = raw_avail - total_raw_span_len;
        if (pad_len >= 4096) {
            throw std::runtime_error("Corrupt split alignment padding");
        }
        const uint8_t* raw_ptr = payload + pos + pad_len;
        size_t raw_span_avail = raw_avail - pad_len;

        out.reserve(raw_len);
        size_t c_off = 0, r_off = 0;
        for (const auto& sp : spans) {
            if (sp.is_raw) {
                if (r_off + sp.len > raw_span_avail) throw std::runtime_error("Split raw span overflow");
                out.insert(out.end(), raw_ptr + r_off, raw_ptr + r_off + sp.len);
                r_off += sp.len;
            } else {
                if (c_off + sp.len > comp_buf.size()) throw std::runtime_error("Split comp span overflow");
                out.insert(out.end(), comp_buf.data() + c_off, comp_buf.data() + c_off + sp.len);
                c_off += sp.len;
            }
        }
    } else {
        out = decompress_core(payload, comp_len, raw_len, flags);
    }

    if (has_shuffle) {
        out = byte_shuffle_decode(out.data(), out.size(), shuffle_stride, shuffle_mode);
    }

    if (out.size() != raw_len) {
        throw std::runtime_error("Decompressed block size mismatch");
    }
    uint32_t actual_crc = crc32_calc(out.data(), out.size());
    if (actual_crc != expected_crc) {
        throw std::runtime_error("CRC32 mismatch");
    }
    return out;
}

// ---------------------------------------------------------------------------
// Streaming File/Pipe I/O
// ---------------------------------------------------------------------------
static bool read_exact(std::FILE* f, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        size_t r = std::fread(dst + got, 1, n - got, f);
        if (r == 0) return false;
        got += r;
    }
    return true;
}

static void write_exact(std::FILE* f, const uint8_t* src, size_t n) {
    size_t put = 0;
    while (put < n) {
        size_t w = std::fwrite(src + put, 1, n - put, f);
        if (w == 0) throw std::runtime_error("Write error");
        put += w;
    }
}

static void flush_or_throw(std::FILE* f) {
    if (std::fflush(f) != 0) {
        throw std::runtime_error("Output flush error");
    }
}

static void validate_block_header(uint32_t raw_len, uint8_t bflags, uint32_t comp_len) {
    if (raw_len == 0 || raw_len > MAX_BLOCK_SIZE) {
        throw std::runtime_error("Invalid block length");
    }
    uint64_t max_comp = static_cast<uint64_t>(raw_len) + ((bflags & FLAG_SPLIT) ? MAX_ALIGN_PAD : 0u);
    if (static_cast<uint64_t>(comp_len) > max_comp) {
        throw std::runtime_error("Invalid block compressed length");
    }
}

static uint64_t detect_available_ram_bytes() {
    std::ifstream f("/proc/meminfo");
    std::string key;
    uint64_t kb = 0;
    std::string unit;
    while (f >> key >> kb >> unit) {
        if (key == "MemAvailable:") {
            return kb * 1024ULL;
        }
    }
    return 0;
}

struct SeekEntry {
    uint64_t comp_offset;
    uint64_t raw_offset;
    uint32_t comp_len;
    uint32_t raw_len;
    uint8_t  bflags;
    uint8_t  reserved[3];
};

static std::vector<SeekEntry> read_seek_table(std::FILE* f, uint8_t* out_sflags = nullptr) {
    if (::fseeko(f, 0, SEEK_SET) != 0) {
        throw std::runtime_error("Input is not seekable (CLZ1 seek table requires a seekable file)");
    }
    uint8_t shdr[5]{};
    if (read_exact(f, shdr, 5) && std::memcmp(shdr, MAGIC_CLZ1, 4) == 0) {
        if ((shdr[4] & 0x3Fu) != 0) throw std::runtime_error("Unsupported CLZ1 stream flags");
        if (shdr[4] & FLAG_LONG_LDM) throw std::runtime_error("Cannot slice/grep a --long solid archive; use -d to decompress");
        if (out_sflags) *out_sflags = shdr[4];
    }
    if (::fseeko(f, 0, SEEK_END) != 0) {
        throw std::runtime_error("Input is not seekable (CLZ1 seek table requires a seekable file)");
    }
    off_t fsz_off = ::ftello(f);
    if (fsz_off < 25) {
        throw std::runtime_error("File too small to contain CLZ1 seek table");
    }
    uint64_t file_size = static_cast<uint64_t>(fsz_off);
    if (::fseeko(f, static_cast<off_t>(file_size - 16ULL), SEEK_SET) != 0) {
        throw std::runtime_error("Failed to seek to CLZ1 footer");
    }
    uint8_t tail[16]{};
    if (!read_exact(f, tail, 16)) {
        throw std::runtime_error("Failed to read CLZ1 footer");
    }
    uint64_t num_blocks = read_u64_le(tail);
    uint32_t table_crc = read_u32_le(tail + 8);
    if (std::memcmp(tail + 12, MAGIC_CLZ1, 4) != 0) {
        throw std::runtime_error("Missing CLZ1 footer magic (not a CLZ1 file)");
    }
    if (num_blocks > (file_size - 25ULL) / 28ULL) {
        throw std::runtime_error("Corrupt CLZ1 footer num_blocks");
    }
    uint64_t table_bytes = num_blocks * 28ULL;
    uint64_t table_start = file_size - 16ULL - table_bytes;
    if (::fseeko(f, static_cast<off_t>(table_start), SEEK_SET) != 0) {
        throw std::runtime_error("Failed to seek to CLZ1 seek entries");
    }
    std::vector<uint8_t> buf(static_cast<size_t>(table_bytes));
    if (table_bytes > 0 && !read_exact(f, buf.data(), buf.size())) {
        throw std::runtime_error("Failed to read CLZ1 seek entries");
    }
    uint32_t actual_crc = crc32_calc(buf.data(), buf.size());
    if (actual_crc != table_crc) {
        throw std::runtime_error("Footer Seek Table CRC32 mismatch");
    }
    std::vector<SeekEntry> entries;
    entries.reserve(static_cast<size_t>(num_blocks));
    for (uint64_t i = 0; i < num_blocks; ++i) {
        const uint8_t* p = buf.data() + static_cast<size_t>(i) * 28u;
        SeekEntry e{};
        e.comp_offset = read_u64_le(p);
        e.raw_offset = read_u64_le(p + 8);
        e.comp_len = read_u32_le(p + 16);
        e.raw_len = read_u32_le(p + 20);
        e.bflags = p[24];
        e.reserved[0] = p[25];
        e.reserved[1] = p[26];
        e.reserved[2] = p[27];
        validate_block_header(e.raw_len, e.bflags, e.comp_len);
        if (e.comp_offset < 5ULL || e.comp_offset > table_start ||
            13ULL + static_cast<uint64_t>(e.comp_len) > table_start - e.comp_offset) {
            throw std::runtime_error("Corrupt CLZ1 seek entry offset/length");
        }
        if (e.raw_offset > UINT64_MAX - e.raw_len) {
            throw std::runtime_error("Corrupt CLZ1 seek entry raw_offset");
        }
        entries.push_back(e);
    }
    return entries;
}

static void align_split_payload(std::vector<uint8_t>& payload, uint64_t block_file_offset, uint8_t bflags) {
    size_t base = (bflags & FLAG_SHUFFLE) ? 2u : 0u;
    if (payload.size() < base + 4u) return;
    uint32_t num_spans = read_u32_le(payload.data() + base);
    size_t pos = base + 4u + static_cast<size_t>(num_spans) * 5u;
    if (pos + 9u > payload.size()) return;
    uint32_t comp_pay_len = read_u32_le(payload.data() + pos + 5u);
    size_t insert_pos = pos + 9u + static_cast<size_t>(comp_pay_len);
    if (insert_pos > payload.size()) return;
    uint64_t raw_buf_offset = block_file_offset + 13ULL + static_cast<uint64_t>(insert_pos);
    uint32_t pad_len = static_cast<uint32_t>((4096ULL - (raw_buf_offset % 4096ULL)) % 4096ULL);
    if (pad_len > 0) {
        payload.insert(payload.begin() + static_cast<std::ptrdiff_t>(insert_pos), pad_len, 0u);
    }
}


// ---------------------------------------------------------------------------
// Cross-block 64 MiB Long-Distance Matcher (LDM) for --long
// Format: esc=0xFE; [0xFE, 0x00] => literal 0xFE;
//         [0xFE, 0x01, u32_le off (1..64MiB), u16_le (len - 32)] => match
// ---------------------------------------------------------------------------
class LDMEncoder {
    static constexpr size_t WIN_SIZE = 64u << 20;
    static constexpr size_t WIN_MASK = WIN_SIZE - 1u;
    static constexpr size_t HT_SIZE = 1u << 20;
    static constexpr size_t HT_MASK = HT_SIZE - 1u;
    static constexpr uint8_t ESC = 0xFEu;
    static constexpr uint64_t BASE = 0x9E3779B185EBCA87ULL;

    std::vector<uint8_t> ring;
    std::vector<uint64_t> ht;
    uint64_t pow32 = 1;
    uint64_t rhash = 0;
    uint64_t total_in = 0;
    size_t match_skip = 0;

public:
    LDMEncoder() : ring(WIN_SIZE, 0), ht(HT_SIZE, UINT64_MAX) {
        for (int i = 0; i < 32; ++i) pow32 *= BASE;
    }

    void process(const uint8_t* data, size_t n, std::vector<uint8_t>& out) {
        out.reserve(out.size() + n + n / 128 + 16);
        size_t i = 0;
        while (i < n) {
            if (match_skip > 0) {
                uint8_t b = data[i];
                uint8_t old_b = (total_in >= 32) ? ring[(total_in - 32) & WIN_MASK] : 0;
                ring[total_in & WIN_MASK] = b;
                rhash = rhash * BASE + b - static_cast<uint64_t>(old_b) * pow32;
                ++total_in;
                ++i;
                --match_skip;
                continue;
            }
            if (total_in >= 32 && i + 32 <= n) {
                uint64_t h_fwd = 0;
                for (size_t k = 0; k < 32; ++k) h_fwd = h_fwd * BASE + data[i + k];
                uint64_t slot = h_fwd & HT_MASK;
                uint64_t cand = ht[slot];
                if (cand != UINT64_MAX && total_in > cand && (total_in - cand) <= WIN_SIZE - 65568u) {
                    size_t max_l = std::min<size_t>(65567u, n - i);
                    bool eq = true;
                    for (size_t k = 0; k < 32; ++k) {
                        if (ring[(cand + k) & WIN_MASK] != data[i + k]) { eq = false; break; }
                    }
                    if (eq) {
                        size_t mlen = 32;
                        while (mlen < max_l && ring[(cand + mlen) & WIN_MASK] == data[i + mlen]) {
                            ++mlen;
                        }
                        uint32_t off = static_cast<uint32_t>(total_in - cand);
                        uint16_t lcode = static_cast<uint16_t>(mlen - 32u);
                        out.push_back(ESC);
                        out.push_back(0x01u);
                        write_u32_le(out, off);
                        out.push_back(static_cast<uint8_t>(lcode & 0xFFu));
                        out.push_back(static_cast<uint8_t>(lcode >> 8));
                        match_skip = mlen;
                        continue;
                    }
                }
            }
            uint8_t b = data[i];
            if (b == ESC) {
                out.push_back(ESC);
                out.push_back(0x00u);
            } else {
                out.push_back(b);
            }
            uint8_t old_b = (total_in >= 32) ? ring[(total_in - 32) & WIN_MASK] : 0;
            ring[total_in & WIN_MASK] = b;
            rhash = rhash * BASE + b - static_cast<uint64_t>(old_b) * pow32;
            if (total_in >= 31) ht[rhash & HT_MASK] = total_in - 31u;
            ++total_in;
            ++i;
        }
    }
};

class LDMDecoder {
    static constexpr size_t WIN_SIZE = 64u << 20;
    static constexpr size_t WIN_MASK = WIN_SIZE - 1u;
    static constexpr uint8_t ESC = 0xFEu;
    enum State { ST_LIT, ST_ESC, ST_OFF0, ST_OFF1, ST_OFF2, ST_OFF3, ST_LEN0, ST_LEN1 };

    std::vector<uint8_t> ring;
    uint64_t total_out = 0;
    State state = ST_LIT;
    uint32_t cur_off = 0;
    uint16_t cur_len = 0;

    inline void emit_byte(uint8_t b, std::vector<uint8_t>& out) {
        ring[total_out & WIN_MASK] = b;
        ++total_out;
        out.push_back(b);
    }

public:
    LDMDecoder() : ring(WIN_SIZE, 0) {}

    void process(const uint8_t* data, size_t n, std::vector<uint8_t>& out) {
        out.reserve(out.size() + n);
        for (size_t i = 0; i < n; ++i) {
            uint8_t b = data[i];
            switch (state) {
                case ST_LIT:
                    if (b == ESC) state = ST_ESC;
                    else emit_byte(b, out);
                    break;
                case ST_ESC:
                    if (b == 0x00u) {
                        emit_byte(ESC, out);
                        state = ST_LIT;
                    } else if (b == 0x01u) {
                        cur_off = 0;
                        state = ST_OFF0;
                    } else {
                        throw std::runtime_error("Corrupt LDM escape sequence");
                    }
                    break;
                case ST_OFF0: cur_off = b; state = ST_OFF1; break;
                case ST_OFF1: cur_off |= static_cast<uint32_t>(b) << 8; state = ST_OFF2; break;
                case ST_OFF2: cur_off |= static_cast<uint32_t>(b) << 16; state = ST_OFF3; break;
                case ST_OFF3: cur_off |= static_cast<uint32_t>(b) << 24; state = ST_LEN0; break;
                case ST_LEN0: cur_len = b; state = ST_LEN1; break;
                case ST_LEN1: {
                    cur_len |= static_cast<uint16_t>(b) << 8;
                    if (cur_off == 0 || static_cast<uint64_t>(cur_off) > total_out || cur_off > WIN_SIZE) {
                        throw std::runtime_error("Invalid LDM match offset");
                    }
                    uint32_t mlen = 32u + static_cast<uint32_t>(cur_len);
                    uint64_t src_pos = total_out - cur_off;
                    for (uint32_t k = 0; k < mlen; ++k) {
                        uint8_t mb = ring[(src_pos + k) & WIN_MASK];
                        emit_byte(mb, out);
                    }
                    state = ST_LIT;
                    break;
                }
            }
        }
    }

    void finish() const {
        if (state != ST_LIT) throw std::runtime_error("Truncated LDM stream");
    }
};

static bool is_valid_tar_header(const uint8_t* h) {
    if (std::memcmp(h + 257, "ustar", 5) != 0) return false;
    uint32_t stored = 0;
    bool any_digit = false;
    for (int i = 148; i < 156; ++i) {
        uint8_t c = h[i];
        if (c >= '0' && c <= '7') {
            stored = (stored << 3) | static_cast<uint32_t>(c - '0');
            any_digit = true;
        } else if (any_digit && (c == 0 || c == ' ')) {
            break;
        } else if (c != ' ') {
            return false;
        }
    }
    if (!any_digit) return false;
    uint32_t sum = 0;
    for (int i = 0; i < 512; ++i) {
        sum += (i >= 148 && i < 156) ? static_cast<uint32_t>(' ') : static_cast<uint32_t>(h[i]);
    }
    return sum == stored;
}

static uint64_t parse_tar_size(const uint8_t* h) {
    if (h[124] & 0x80u) {
        // GNU/POSIX base-256 size
        uint64_t v = h[124] & 0x7Fu;
        for (int i = 125; i < 136; ++i) v = (v << 8) | h[i];
        return v;
    }
    uint64_t v = 0;
    for (int i = 124; i < 136; ++i) {
        uint8_t c = h[i];
        if (c >= '0' && c <= '7') v = (v << 3) | static_cast<uint64_t>(c - '0');
        else if (v > 0 && (c == 0 || c == ' ')) break;
    }
    return v;
}

static void compress_stream(std::FILE* fin, std::FILE* fout, uint32_t block_size,
                            bool use_bcj, bool verbose, bool progress, uint64_t total_hint,
                            uint32_t threads, bool page_align = false, double decode_floor_mbps = 0.0, bool long_ldm = false,
                            bool verbose_blocks = false, bool explore = false) {
    uint8_t stream_flags = static_cast<uint8_t>((page_align ? FLAG_PAGE_ALIGN : 0u) |
                                                (long_ldm ? FLAG_LONG_LDM : 0u));
    uint8_t hdr[5] = {MAGIC_CLZ1[0], MAGIC_CLZ1[1], MAGIC_CLZ1[2], MAGIC_CLZ1[3], stream_flags};
    write_exact(fout, hdr, 5);
    const uint32_t crc_mask = stream_crc_mask(stream_flags);

    if (threads == 0) {
        threads = std::thread::hardware_concurrency();
        if (threads == 0) threads = 1;
    }
    if (threads > 32) threads = 32;
    if (block_size >= 16u * 1024u * 1024u) {
        // SA-IS BWT + buffers use ~20x block_size RAM per concurrent worker;
        // scale worker cap to 75% of MemAvailable (fallback 4/2 if unavailable).
        uint64_t avail = detect_available_ram_bytes();
        uint32_t max_bwt_threads = (block_size >= 24u * 1024u * 1024u) ? 2u : 4u;
        if (avail > 0) {
            uint64_t ram_budget = (avail * 3ULL) / 4ULL;
            uint64_t per_worker = std::max<uint64_t>(64ULL << 20, 20ULL * block_size);
            max_bwt_threads = static_cast<uint32_t>(std::max<uint64_t>(1ULL, ram_budget / per_worker));
        }
        if (threads > max_bwt_threads) threads = max_bwt_threads;
    }

    uint64_t total_in = 0, total_out = 5;
    std::vector<SeekEntry> seek_entries;
    auto t0 = std::chrono::steady_clock::now();

    std::vector<uint8_t> pending_buf;
    std::unique_ptr<LDMEncoder> ldm_enc;
    if (long_ldm) ldm_enc = std::make_unique<LDMEncoder>();
    std::vector<uint8_t> ldm_in_buf;
    bool ldm_eof = false;
    bool tar_checked = false;
    bool tar_active = false;
    uint64_t tar_next_hdr = 0;
    uint64_t tar_stream_pos = 0;

    auto read_next_block = [&](std::vector<uint8_t>& out_buf) -> bool {
        out_buf.resize(block_size);
        size_t filled = 0;
        if (!pending_buf.empty()) {
            size_t take = std::min(pending_buf.size(), static_cast<size_t>(block_size));
            std::memcpy(out_buf.data(), pending_buf.data(), take);
            if (take < pending_buf.size()) {
                pending_buf.erase(pending_buf.begin(), pending_buf.begin() + static_cast<std::ptrdiff_t>(take));
            } else {
                pending_buf.clear();
            }
            filled = take;
        }
        if (long_ldm) {
            while (filled < block_size && !ldm_eof) {
                ldm_in_buf.resize(std::min<size_t>(block_size, 1048576u));
                size_t got = std::fread(ldm_in_buf.data(), 1, ldm_in_buf.size(), fin);
                if (std::ferror(fin)) throw std::runtime_error("Read error on input stream");
                if (got == 0) { ldm_eof = true; break; }
                std::vector<uint8_t> encoded_chunk;
                ldm_enc->process(ldm_in_buf.data(), got, encoded_chunk);
                size_t space = block_size - filled;
                size_t take = std::min(space, encoded_chunk.size());
                if (take > 0) {
                    std::memcpy(out_buf.data() + filled, encoded_chunk.data(), take);
                    filled += take;
                }
                if (take < encoded_chunk.size()) {
                    pending_buf.insert(pending_buf.end(),
                                       encoded_chunk.begin() + static_cast<std::ptrdiff_t>(take),
                                       encoded_chunk.end());
                }
            }
        } else {
            while (filled < block_size) {
                size_t got = std::fread(out_buf.data() + filled, 1, block_size - filled, fin);
                if (std::ferror(fin)) throw std::runtime_error("Read error on input stream");
                if (got == 0) break;
                filled += got;
            }
        }
        if (filled == 0) return false;
        out_buf.resize(filled);

        if (!tar_checked) {
            tar_checked = true;
            if (filled >= 512 && is_valid_tar_header(out_buf.data())) {
                tar_active = true;
                tar_next_hdr = 0;
            }
        }
        if (tar_active && filled == block_size && block_size >= 262144u) {
            size_t best_cut = 0;
            uint64_t best_hdr = tar_next_hdr;
            uint64_t cur_hdr = tar_next_hdr;
            while (cur_hdr >= tar_stream_pos && (cur_hdr - tar_stream_pos) + 512u <= filled) {
                size_t rel = static_cast<size_t>(cur_hdr - tar_stream_pos);
                const uint8_t* h = out_buf.data() + rel;
                if (!is_valid_tar_header(h)) {
                    tar_active = false;
                    break;
                }
                if (rel >= block_size / 2u) {
                    size_t probe_w = std::min<size_t>(4096u, rel);
                    size_t probe_a = std::min<size_t>(4096u, filled - rel);
                    bool t_before = looks_like_text(out_buf.data() + rel - probe_w, probe_w);
                    bool t_after = (probe_a >= 512u + 64u) ? looks_like_text(h + 512u, probe_a - 512u) : t_before;
                    if (t_before != t_after || rel >= (block_size * 3u) / 4u) {
                        best_cut = rel;
                        best_hdr = cur_hdr;
                        if (t_before != t_after) break;
                    }
                }
                uint64_t fsz = parse_tar_size(h);
                uint64_t padded = (fsz + 511ULL) & ~511ULL;
                cur_hdr = cur_hdr + 512ULL + padded;
            }
            if (best_cut > 0 && best_cut < filled) {
                pending_buf.assign(out_buf.begin() + static_cast<std::ptrdiff_t>(best_cut), out_buf.end());
                out_buf.resize(best_cut);
                tar_next_hdr = best_hdr;
            } else if (tar_active) {
                tar_next_hdr = cur_hdr;
            }
        }
        tar_stream_pos += out_buf.size();
        return true;
    };

    if (threads == 1) {
        std::vector<uint8_t> raw;
        while (read_next_block(raw)) {
            size_t n = raw.size();
            if (progress) {
                std::fprintf(stderr, "CLENCH_PROG %llu %llu Compressing (1T)\n",
                             static_cast<unsigned long long>(total_in),
                             static_cast<unsigned long long>(total_hint));
                std::fflush(stderr);
            }
            uint64_t raw_off = total_in;
            total_in += n;
            uint8_t bflags = 0;
            uint32_t crc = 0;
            if (explore) explore_block(raw.data(), n, use_bcj, seek_entries.size());
            auto blk_t0 = std::chrono::steady_clock::now();
            auto payload = compress_block(raw.data(), n, use_bcj, bflags, crc, decode_floor_mbps);
            double blk_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - blk_t0).count();
            if (verbose_blocks) {
                std::fprintf(stderr, "%zu\t%zu\t%zu\t%s\t%.2f\n",
                             seek_entries.size(), n, payload.size(), describe_engine(bflags).c_str(), blk_ms);
            }
            if (page_align && (bflags & FLAG_SPLIT)) {
                align_split_payload(payload, total_out, bflags);
            }

            std::vector<uint8_t> bh;
            bh.reserve(13);
            write_u32_le(bh, static_cast<uint32_t>(n));
            bh.push_back(bflags);
            write_u32_le(bh, static_cast<uint32_t>(payload.size()));
            write_u32_le(bh, crc ^ crc_mask);
            write_exact(fout, bh.data(), bh.size());
            if (!payload.empty()) write_exact(fout, payload.data(), payload.size());
            seek_entries.push_back(SeekEntry{
                total_out, raw_off, static_cast<uint32_t>(payload.size()),
                static_cast<uint32_t>(n), bflags, {0, 0, 0}
            });
            total_out += bh.size() + payload.size();
        }
    } else {
        struct InJob {
            uint64_t seq;
            std::vector<uint8_t> raw;
        };
        struct OutJob {
            uint32_t raw_len;
            uint8_t bflags;
            uint32_t crc;
            double ms;
            std::vector<uint8_t> payload;
        };

        std::mutex mtx;
        std::condition_variable cv_in, cv_out;
        std::deque<InJob> in_q;
        std::map<uint64_t, OutJob> out_map;
        bool eof_read = false;
        std::exception_ptr worker_err = nullptr;
        uint64_t completed_in = 0;
        uint64_t last_prog_in = 0;
        const size_t max_inflight = static_cast<size_t>(threads) * 2u;

        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (uint32_t t = 0; t < threads; ++t) {
            workers.emplace_back([&]() {
                try {
                    while (true) {
                        InJob job;
                        {
                            std::unique_lock<std::mutex> lk(mtx);
                            cv_in.wait(lk, [&]() { return !in_q.empty() || eof_read || worker_err; });
                            if (worker_err || (in_q.empty() && eof_read)) return;
                            job = std::move(in_q.front());
                            in_q.pop_front();
                            cv_in.notify_all();
                        }
                        OutJob res;
                        res.raw_len = static_cast<uint32_t>(job.raw.size());
                        if (explore) explore_block(job.raw.data(), job.raw.size(), use_bcj, job.seq);
                        auto blk_t0 = std::chrono::steady_clock::now();
                        res.payload = compress_block(job.raw.data(), job.raw.size(), use_bcj, res.bflags, res.crc, decode_floor_mbps);
                        res.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - blk_t0).count();
                        {
                            std::lock_guard<std::mutex> lk(mtx);
                            completed_in += res.raw_len;
                            out_map.emplace(job.seq, std::move(res));
                        }
                        cv_out.notify_all();
                    }
                } catch (...) {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (!worker_err) worker_err = std::current_exception();
                    cv_in.notify_all();
                    cv_out.notify_all();
                }
            });
        }

        uint64_t next_seq = 0;
        uint64_t next_write = 0;
        std::string stage_label = "Compressing (" + std::to_string(threads) + "T)";

        auto emit_progress = [&](uint64_t prog_in) {
            if (progress && prog_in > last_prog_in) {
                last_prog_in = prog_in;
                std::fprintf(stderr, "CLENCH_PROG %llu %llu %s\n",
                             static_cast<unsigned long long>(prog_in),
                             static_cast<unsigned long long>(total_hint),
                             stage_label.c_str());
                std::fflush(stderr);
            }
        };

        auto flush_ready = [&](bool wait_one) {
            while (true) {
                OutJob res;
                uint64_t snap_done = 0;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    if (wait_one) {
                        cv_out.wait(lk, [&]() {
                            return out_map.count(next_write) || (progress && completed_in > last_prog_in) || worker_err != nullptr;
                        });
                    }
                    if (worker_err) std::rethrow_exception(worker_err);
                    snap_done = completed_in;
                    auto it = out_map.find(next_write);
                    if (it == out_map.end()) {
                        lk.unlock();
                        emit_progress(snap_done);
                        if (wait_one) continue;
                        break;
                    }
                    res = std::move(it->second);
                    out_map.erase(it);
                }
                ++next_write;
                if (page_align && (res.bflags & FLAG_SPLIT)) {
                    align_split_payload(res.payload, total_out, res.bflags);
                }
                std::vector<uint8_t> bh;
                bh.reserve(13);
                write_u32_le(bh, res.raw_len);
                bh.push_back(res.bflags);
                write_u32_le(bh, static_cast<uint32_t>(res.payload.size()));
                write_u32_le(bh, res.crc ^ crc_mask);
                write_exact(fout, bh.data(), bh.size());
                if (!res.payload.empty()) write_exact(fout, res.payload.data(), res.payload.size());
                if (verbose_blocks) {
                    std::fprintf(stderr, "%zu\t%u\t%zu\t%s\t%.2f\n",
                                 seek_entries.size(), res.raw_len, res.payload.size(), describe_engine(res.bflags).c_str(), res.ms);
                }
                seek_entries.push_back(SeekEntry{
                    total_out, total_in, static_cast<uint32_t>(res.payload.size()),
                    res.raw_len, res.bflags, {0, 0, 0}
                });
                total_out += bh.size() + res.payload.size();
                total_in += res.raw_len;
                emit_progress(snap_done);
                if (wait_one) break;
            }
        };

        try {
            while (true) {
                std::vector<uint8_t> raw;
                if (!read_next_block(raw)) break;
                while (true) {
                    {
                        std::unique_lock<std::mutex> lk(mtx);
                        if (worker_err) std::rethrow_exception(worker_err);
                        if ((in_q.size() + out_map.size()) < max_inflight) break;
                    }
                    flush_ready(true);
                }
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    in_q.push_back(InJob{next_seq++, std::move(raw)});
                }
                cv_in.notify_one();
                flush_ready(false);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            while (next_write < next_seq) {
                flush_ready(true);
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            for (auto& w : workers) if (w.joinable()) w.join();
            throw;
        }
        for (auto& w : workers) if (w.joinable()) w.join();
    }

    uint8_t eof_mark[4] = {0, 0, 0, 0};
    write_exact(fout, eof_mark, 4);
    total_out += 4;

    // Write CLZ1 Footer Seek Table
    std::vector<uint8_t> footer;
    footer.reserve(seek_entries.size() * 28u + 16u);
    for (const auto& e : seek_entries) {
        write_u64_le(footer, e.comp_offset);
        write_u64_le(footer, e.raw_offset);
        write_u32_le(footer, e.comp_len);
        write_u32_le(footer, e.raw_len);
        footer.push_back(e.bflags);
        footer.push_back(e.reserved[0]);
        footer.push_back(e.reserved[1]);
        footer.push_back(e.reserved[2]);
    }
    uint32_t table_crc = crc32_calc(footer.data(), footer.size());
    write_u64_le(footer, static_cast<uint64_t>(seek_entries.size()));
    write_u32_le(footer, table_crc);
    footer.insert(footer.end(), MAGIC_CLZ1, MAGIC_CLZ1 + 4);
    write_exact(fout, footer.data(), footer.size());
    total_out += footer.size();
    flush_or_throw(fout);
    if (progress) {
        std::fprintf(stderr, "CLENCH_PROG %llu %llu Done\n",
                     static_cast<unsigned long long>(total_in),
                     static_cast<unsigned long long>(total_hint > 0 ? total_hint : total_in));
        std::fflush(stderr);
    }

    if (verbose && total_in > 0) {
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        double ratio = (static_cast<double>(total_out) / static_cast<double>(total_in)) * 100.0;
        double bpb = (static_cast<double>(total_out) * 8.0) / static_cast<double>(total_in);
        std::fprintf(stderr, "clench (%uT): %llu -> %llu bytes (%.2f%%, %.3f bpb) in %.2fs\n",
                     threads,
                     static_cast<unsigned long long>(total_in),
                     static_cast<unsigned long long>(total_out), ratio, bpb, dt);
    }
}

static void decompress_stream(std::FILE* fin, std::FILE* fout, bool verbose,
                              bool progress, uint64_t total_hint, uint32_t threads) {
    uint8_t hdr[5]{};
    if (!read_exact(fin, hdr, 5) || std::memcmp(hdr, MAGIC_CLZ1, 4) != 0) {
        throw std::runtime_error("Invalid CLZ1 stream magic");
    }
    if ((hdr[4] & 0x3Fu) != 0) {
        throw std::runtime_error("Unsupported CLZ1 stream flags");
    }
    const uint32_t crc_mask = stream_crc_mask(hdr[4]);
    bool long_ldm = (hdr[4] & FLAG_LONG_LDM) != 0;
    std::unique_ptr<LDMDecoder> ldm_dec;
    if (long_ldm) ldm_dec = std::make_unique<LDMDecoder>();
    auto emit_decompressed = [&](const std::vector<uint8_t>& raw) {
        if (raw.empty()) return;
        if (ldm_dec) {
            std::vector<uint8_t> decoded;
            ldm_dec->process(raw.data(), raw.size(), decoded);
            if (!decoded.empty()) write_exact(fout, decoded.data(), decoded.size());
        } else {
            write_exact(fout, raw.data(), raw.size());
        }
    };

    if (threads == 0) {
        threads = std::thread::hardware_concurrency();
        if (threads == 0) threads = 1;
    }
    if (threads > 32) threads = 32;

    uint64_t total_in = 5, total_out = 0;
    auto t0 = std::chrono::steady_clock::now();

    if (threads == 1) {
        while (true) {
            uint8_t len_b[4]{};
            if (!read_exact(fin, len_b, 4)) throw std::runtime_error("Unexpected EOF reading block length");
            total_in += 4;
            uint32_t raw_len = read_u32_le(len_b);
            if (raw_len == 0) break;

            uint8_t meta[9]{};
            if (!read_exact(fin, meta, 9)) throw std::runtime_error("Unexpected EOF reading block metadata");
            total_in += 9;
            uint8_t bflags = meta[0];
            uint32_t comp_len = read_u32_le(meta + 1);
            uint32_t crc = read_u32_le(meta + 5);
            validate_block_header(raw_len, bflags, comp_len);

            std::vector<uint8_t> payload(comp_len);
            if (comp_len > 0 && !read_exact(fin, payload.data(), comp_len)) {
                throw std::runtime_error("Unexpected EOF reading payload");
            }
            total_in += comp_len;
            if (progress) {
                std::fprintf(stderr, "CLENCH_PROG %llu %llu Decompressing (1T)\n",
                             static_cast<unsigned long long>(total_in),
                             static_cast<unsigned long long>(total_hint));
                std::fflush(stderr);
            }
            auto raw = decompress_block(payload.data(), comp_len, raw_len, bflags, crc ^ crc_mask);
            emit_decompressed(raw);
            total_out += raw.size();
        }
    } else {
        struct InJob {
            uint64_t seq;
            uint32_t raw_len;
            uint8_t bflags;
            uint32_t crc;
            std::vector<uint8_t> payload;
        };
        struct OutJob {
            uint32_t comp_bytes;
            std::vector<uint8_t> raw;
        };

        std::mutex mtx;
        std::condition_variable cv_in, cv_out;
        std::deque<InJob> in_q;
        std::map<uint64_t, OutJob> out_map;
        bool eof_read = false;
        std::exception_ptr worker_err = nullptr;
        uint64_t completed_in = 0;
        uint64_t last_prog_in = 0;
        const size_t max_inflight = static_cast<size_t>(threads) * 2u;

        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (uint32_t t = 0; t < threads; ++t) {
            workers.emplace_back([&]() {
                try {
                    while (true) {
                        InJob job;
                        {
                            std::unique_lock<std::mutex> lk(mtx);
                            cv_in.wait(lk, [&]() { return !in_q.empty() || eof_read || worker_err; });
                            if (worker_err || (in_q.empty() && eof_read)) return;
                            job = std::move(in_q.front());
                            in_q.pop_front();
                            cv_in.notify_all();
                        }
                        OutJob res;
                        res.comp_bytes = 13u + static_cast<uint32_t>(job.payload.size());
                        res.raw = decompress_block(job.payload.data(), job.payload.size(),
                                                   job.raw_len, job.bflags, job.crc ^ crc_mask);
                        {
                            std::lock_guard<std::mutex> lk(mtx);
                            completed_in += res.comp_bytes;
                            out_map.emplace(job.seq, std::move(res));
                        }
                        cv_out.notify_all();
                    }
                } catch (...) {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (!worker_err) worker_err = std::current_exception();
                    cv_in.notify_all();
                    cv_out.notify_all();
                }
            });
        }

        uint64_t next_seq = 0;
        uint64_t next_write = 0;
        std::string stage_label = "Decompressing (" + std::to_string(threads) + "T)";

        auto emit_progress = [&](uint64_t prog_in) {
            if (progress && prog_in > last_prog_in) {
                last_prog_in = prog_in;
                std::fprintf(stderr, "CLENCH_PROG %llu %llu %s\n",
                             static_cast<unsigned long long>(prog_in),
                             static_cast<unsigned long long>(total_hint),
                             stage_label.c_str());
                std::fflush(stderr);
            }
        };

        auto flush_ready = [&](bool wait_one) {
            while (true) {
                OutJob res;
                uint64_t snap_done = 0;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    if (wait_one) {
                        cv_out.wait(lk, [&]() {
                            return out_map.count(next_write) || (progress && completed_in > last_prog_in) || worker_err != nullptr;
                        });
                    }
                    if (worker_err) std::rethrow_exception(worker_err);
                    snap_done = completed_in;
                    auto it = out_map.find(next_write);
                    if (it == out_map.end()) {
                        lk.unlock();
                        emit_progress(snap_done);
                        if (wait_one) continue;
                        break;
                    }
                    res = std::move(it->second);
                    out_map.erase(it);
                }
                ++next_write;
                emit_decompressed(res.raw);
                total_out += res.raw.size();
                total_in += res.comp_bytes;
                emit_progress(snap_done);
                if (wait_one) break;
            }
        };

        try {
            while (true) {
                uint8_t len_b[4]{};
                if (!read_exact(fin, len_b, 4)) throw std::runtime_error("Unexpected EOF reading block length");
                uint32_t raw_len = read_u32_le(len_b);
                if (raw_len == 0) break;

                uint8_t meta[9]{};
                if (!read_exact(fin, meta, 9)) throw std::runtime_error("Unexpected EOF reading block metadata");
                uint8_t bflags = meta[0];
                uint32_t comp_len = read_u32_le(meta + 1);
                uint32_t crc = read_u32_le(meta + 5);
                validate_block_header(raw_len, bflags, comp_len);

                std::vector<uint8_t> payload(comp_len);
                if (comp_len > 0 && !read_exact(fin, payload.data(), comp_len)) {
                    throw std::runtime_error("Unexpected EOF reading payload");
                }
                while (true) {
                    {
                        std::unique_lock<std::mutex> lk(mtx);
                        if (worker_err) std::rethrow_exception(worker_err);
                        if ((in_q.size() + out_map.size()) < max_inflight) break;
                    }
                    flush_ready(true);
                }
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    in_q.push_back(InJob{next_seq++, raw_len, bflags, crc, std::move(payload)});
                }
                cv_in.notify_one();
                flush_ready(false);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            while (next_write < next_seq) {
                flush_ready(true);
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            for (auto& w : workers) if (w.joinable()) w.join();
            throw;
        }
        for (auto& w : workers) if (w.joinable()) w.join();
    }

    if (ldm_dec) ldm_dec->finish();
    flush_or_throw(fout);
    if (progress) {
        std::fprintf(stderr, "CLENCH_PROG %llu %llu Done\n",
                     static_cast<unsigned long long>(total_in),
                     static_cast<unsigned long long>(total_hint > 0 ? total_hint : total_in));
        std::fflush(stderr);
    }

    if (verbose && total_out > 0) {
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "clench (%uT): decompressed %llu -> %llu bytes in %.2fs\n",
                     threads,
                     static_cast<unsigned long long>(total_in),
                     static_cast<unsigned long long>(total_out), dt);
    }
}


static std::vector<uint8_t> read_and_decompress_entry(std::FILE* f, const SeekEntry& e, uint8_t sflags = 0) {
    if (::fseeko(f, static_cast<off_t>(e.comp_offset), SEEK_SET) != 0) {
        throw std::runtime_error("Failed to seek to block offset");
    }
    uint8_t bh[13]{};
    if (!read_exact(f, bh, 13)) {
        throw std::runtime_error("Unexpected EOF reading block header");
    }
    uint32_t raw_len = read_u32_le(bh);
    uint8_t bflags = bh[4];
    uint32_t comp_len = read_u32_le(bh + 5);
    uint32_t crc = read_u32_le(bh + 9);
    if (raw_len != e.raw_len || bflags != e.bflags || comp_len != e.comp_len) {
        throw std::runtime_error("Block header does not match CLZ1 Seek Table");
    }
    validate_block_header(raw_len, bflags, comp_len);
    std::vector<uint8_t> payload(comp_len);
    if (comp_len > 0 && !read_exact(f, payload.data(), comp_len)) {
        throw std::runtime_error("Unexpected EOF reading block payload");
    }
    return decompress_block(payload.data(), comp_len, raw_len, bflags, crc ^ stream_crc_mask(sflags));
}

static void info_stream(std::FILE* fin) {
    if (::fseeko(fin, 0, SEEK_SET) != 0) {
        throw std::runtime_error("Input is not seekable");
    }
    uint8_t shdr[5]{};
    if (!read_exact(fin, shdr, 5) || std::memcmp(shdr, MAGIC_CLZ1, 4) != 0) {
        throw std::runtime_error("Invalid CLZ1 stream magic");
    }
    if (shdr[4] & FLAG_LONG_LDM) {
        std::printf("Format: CLZ1 (--long solid LDM stream; no seek table)\n");
        return;
    }
    uint8_t sflags = 0;
    auto entries = read_seek_table(fin, &sflags);
    const uint32_t crc_mask = stream_crc_mask(sflags);
    (void)crc_mask;
    uint64_t total_raw = 0, total_comp = 0;
    for (const auto& e : entries) {
        total_raw += e.raw_len;
        total_comp += e.comp_len;
    }
    double ratio = total_raw > 0 ? (static_cast<double>(total_comp) * 100.0 / static_cast<double>(total_raw)) : 0.0;
    std::printf("Format: CLZ1 | Blocks: %llu | Raw: %llu B | Comp: %llu B (%.2f%%)\n",
                static_cast<unsigned long long>(entries.size()),
                static_cast<unsigned long long>(total_raw),
                static_cast<unsigned long long>(total_comp),
                ratio);
    std::printf("idx\tcomp_off\traw_off\traw_len\tcomp_len\tflags\tengine\n");
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        std::printf("%zu\t%llu\t%llu\t%u\t%u\t0x%02X\t%s\n",
                    i,
                    static_cast<unsigned long long>(e.comp_offset),
                    static_cast<unsigned long long>(e.raw_offset),
                    e.raw_len,
                    e.comp_len,
                    static_cast<unsigned>(e.bflags),
                    describe_engine(e.bflags).c_str());
    }
}

static void slice_stream(std::FILE* fin, std::FILE* fout, uint64_t offset, uint64_t len, uint32_t threads) {
    uint8_t sflags = 0;
    auto entries = read_seek_table(fin, &sflags);
    const uint32_t crc_mask = stream_crc_mask(sflags);
    (void)crc_mask;
    if (len == 0 || entries.empty()) {
        flush_or_throw(fout);
        return;
    }
    uint64_t total_raw = entries.back().raw_offset + entries.back().raw_len;
    if (offset >= total_raw) {
        flush_or_throw(fout);
        return;
    }
    uint64_t end_off = (len > total_raw - offset) ? total_raw : (offset + len);

    std::vector<SeekEntry> target;
    for (const auto& e : entries) {
        uint64_t b_end = e.raw_offset + e.raw_len;
        if (b_end > offset && e.raw_offset < end_off) {
            target.push_back(e);
        }
    }
    if (target.empty()) {
        flush_or_throw(fout);
        return;
    }

    if (threads == 0) {
        threads = std::thread::hardware_concurrency();
        if (threads == 0) threads = 1;
    }
    if (threads > 32) threads = 32;

    auto write_sliced = [&](const SeekEntry& e, const std::vector<uint8_t>& raw) {
        uint64_t s = (offset > e.raw_offset) ? (offset - e.raw_offset) : 0ULL;
        uint64_t e_local = (end_off < e.raw_offset + e.raw_len) ? (end_off - e.raw_offset) : e.raw_len;
        if (e_local > s) {
            write_exact(fout, raw.data() + s, static_cast<size_t>(e_local - s));
        }
    };

    if (threads == 1 || target.size() == 1) {
        for (const auto& e : target) {
            auto raw = read_and_decompress_entry(fin, e, sflags);
            write_sliced(e, raw);
        }
    } else {
        uint32_t nworkers = std::min<uint32_t>(threads, static_cast<uint32_t>(target.size()));
        struct Job {
            size_t idx;
            uint32_t raw_len;
            uint8_t bflags;
            uint32_t crc;
            std::vector<uint8_t> payload;
        };
        std::mutex mtx;
        std::condition_variable cv_in, cv_out;
        std::deque<Job> in_q;
        std::map<size_t, std::vector<uint8_t>> out_map;
        bool eof_read = false;
        std::exception_ptr worker_err = nullptr;
        const size_t max_inflight = static_cast<size_t>(nworkers) * 2u;

        std::vector<std::thread> workers;
        workers.reserve(nworkers);
        for (uint32_t t = 0; t < nworkers; ++t) {
            workers.emplace_back([&]() {
                try {
                    while (true) {
                        Job job;
                        {
                            std::unique_lock<std::mutex> lk(mtx);
                            cv_in.wait(lk, [&]() { return !in_q.empty() || eof_read || worker_err; });
                            if (worker_err || (in_q.empty() && eof_read)) return;
                            job = std::move(in_q.front());
                            in_q.pop_front();
                            cv_in.notify_all();
                        }
                        auto raw = decompress_block(job.payload.data(), job.payload.size(),
                                                    job.raw_len, job.bflags, job.crc ^ crc_mask);
                        {
                            std::lock_guard<std::mutex> lk(mtx);
                            out_map.emplace(job.idx, std::move(raw));
                        }
                        cv_out.notify_all();
                    }
                } catch (...) {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (!worker_err) worker_err = std::current_exception();
                    cv_in.notify_all();
                    cv_out.notify_all();
                }
            });
        }

        size_t next_write = 0;
        auto flush_ready = [&](bool wait_one) {
            while (true) {
                std::vector<uint8_t> raw;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    if (wait_one) {
                        cv_out.wait(lk, [&]() { return out_map.count(next_write) || worker_err != nullptr; });
                    }
                    if (worker_err) std::rethrow_exception(worker_err);
                    auto it = out_map.find(next_write);
                    if (it == out_map.end()) break;
                    raw = std::move(it->second);
                    out_map.erase(it);
                }
                write_sliced(target[next_write], raw);
                ++next_write;
                if (wait_one) break;
            }
        };

        try {
            for (size_t idx = 0; idx < target.size(); ++idx) {
                const auto& e = target[idx];
                if (::fseeko(fin, static_cast<off_t>(e.comp_offset), SEEK_SET) != 0) {
                    throw std::runtime_error("Failed to seek to block offset");
                }
                uint8_t bh[13]{};
                if (!read_exact(fin, bh, 13)) throw std::runtime_error("Unexpected EOF reading block header");
                uint32_t raw_len = read_u32_le(bh);
                uint8_t bflags = bh[4];
                uint32_t comp_len = read_u32_le(bh + 5);
                uint32_t crc = read_u32_le(bh + 9);
                if (raw_len != e.raw_len || bflags != e.bflags || comp_len != e.comp_len) {
                    throw std::runtime_error("Block header does not match CLZ1 Seek Table");
                }
                validate_block_header(raw_len, bflags, comp_len);
                std::vector<uint8_t> payload(comp_len);
                if (comp_len > 0 && !read_exact(fin, payload.data(), comp_len)) {
                    throw std::runtime_error("Unexpected EOF reading block payload");
                }
                while (true) {
                    {
                        std::unique_lock<std::mutex> lk(mtx);
                        if (worker_err) std::rethrow_exception(worker_err);
                        if (in_q.size() + out_map.size() < max_inflight) break;
                    }
                    flush_ready(true);
                }
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    in_q.push_back(Job{idx, raw_len, bflags, crc, std::move(payload)});
                }
                cv_in.notify_one();
                flush_ready(false);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            while (next_write < target.size()) {
                flush_ready(true);
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            for (auto& w : workers) if (w.joinable()) w.join();
            throw;
        }
        for (auto& w : workers) if (w.joinable()) w.join();
    }
    flush_or_throw(fout);
}

static inline uint8_t ascii_tolower(uint8_t c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c;
}

static bool line_contains_pattern(const uint8_t* line, size_t len, const std::string& pat, bool ignore_case) {
    if (pat.empty()) return true;
    if (len < pat.size()) return false;
    if (!ignore_case) {
        const auto* res = std::search(line, line + len,
                                      reinterpret_cast<const uint8_t*>(pat.data()),
                                      reinterpret_cast<const uint8_t*>(pat.data() + pat.size()));
        return res != line + len;
    } else {
        auto eq_ci = [](uint8_t a, uint8_t b) { return ascii_tolower(a) == ascii_tolower(b); };
        const auto* res = std::search(line, line + len,
                                      reinterpret_cast<const uint8_t*>(pat.data()),
                                      reinterpret_cast<const uint8_t*>(pat.data() + pat.size()),
                                      eq_ci);
        return res != line + len;
    }
}

static uint64_t grep_stream(std::FILE* fin, std::FILE* fout, const std::string& pattern,
                            bool ignore_case, bool count_only, bool line_numbers, uint32_t threads) {
    uint8_t sflags = 0;
    auto entries = read_seek_table(fin, &sflags);
    const uint32_t crc_mask = stream_crc_mask(sflags);
    (void)crc_mask;
    if (entries.empty()) {
        if (count_only) std::fprintf(fout, "0\n");
        flush_or_throw(fout);
        return 0;
    }

    if (threads == 0) {
        threads = std::thread::hardware_concurrency();
        if (threads == 0) threads = 1;
    }
    if (threads > 32) threads = 32;

    std::vector<uint8_t> carry;
    uint64_t line_no = 1;
    uint64_t match_count = 0;

    auto emit_line = [&](const uint8_t* ptr, size_t len) {
        if (line_contains_pattern(ptr, len, pattern, ignore_case)) {
            ++match_count;
            if (!count_only) {
                if (line_numbers) {
                    std::fprintf(fout, "%llu:", static_cast<unsigned long long>(line_no));
                }
                if (len > 0) write_exact(fout, ptr, len);
                std::fputc('\n', fout);
            }
        }
        ++line_no;
    };

    auto process_block = [&](const std::vector<uint8_t>& raw) {
        const uint8_t* base = raw.data();
        size_t n = raw.size();
        const void* first_nl_v = std::memchr(base, '\n', n);
        if (!first_nl_v) {
            carry.insert(carry.end(), base, base + n);
            return;
        }
        size_t pos = static_cast<const uint8_t*>(first_nl_v) - base;
        if (!carry.empty()) {
            carry.insert(carry.end(), base, base + pos);
            emit_line(carry.data(), carry.size());
            carry.clear();
        } else {
            emit_line(base, pos);
        }
        size_t start = pos + 1;
        while (start < n) {
            const void* nl_v = std::memchr(base + start, '\n', n - start);
            if (!nl_v) {
                carry.assign(base + start, base + n);
                return;
            }
            size_t nl_pos = static_cast<const uint8_t*>(nl_v) - base;
            emit_line(base + start, nl_pos - start);
            start = nl_pos + 1;
        }
    };

    if (threads == 1 || entries.size() == 1) {
        for (const auto& e : entries) {
            auto raw = read_and_decompress_entry(fin, e, sflags);
            process_block(raw);
        }
    } else {
        uint32_t nworkers = std::min<uint32_t>(threads, static_cast<uint32_t>(entries.size()));
        struct Job {
            size_t idx;
            uint32_t raw_len;
            uint8_t bflags;
            uint32_t crc;
            std::vector<uint8_t> payload;
        };
        std::mutex mtx;
        std::condition_variable cv_in, cv_out;
        std::deque<Job> in_q;
        std::map<size_t, std::vector<uint8_t>> out_map;
        bool eof_read = false;
        std::exception_ptr worker_err = nullptr;
        const size_t max_inflight = static_cast<size_t>(nworkers) * 2u;

        std::vector<std::thread> workers;
        workers.reserve(nworkers);
        for (uint32_t t = 0; t < nworkers; ++t) {
            workers.emplace_back([&]() {
                try {
                    while (true) {
                        Job job;
                        {
                            std::unique_lock<std::mutex> lk(mtx);
                            cv_in.wait(lk, [&]() { return !in_q.empty() || eof_read || worker_err; });
                            if (worker_err || (in_q.empty() && eof_read)) return;
                            job = std::move(in_q.front());
                            in_q.pop_front();
                            cv_in.notify_all();
                        }
                        auto raw = decompress_block(job.payload.data(), job.payload.size(),
                                                    job.raw_len, job.bflags, job.crc ^ crc_mask);
                        {
                            std::lock_guard<std::mutex> lk(mtx);
                            out_map.emplace(job.idx, std::move(raw));
                        }
                        cv_out.notify_all();
                    }
                } catch (...) {
                    std::lock_guard<std::mutex> lk(mtx);
                    if (!worker_err) worker_err = std::current_exception();
                    cv_in.notify_all();
                    cv_out.notify_all();
                }
            });
        }

        size_t next_write = 0;
        auto flush_ready = [&](bool wait_one) {
            while (true) {
                std::vector<uint8_t> raw;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    if (wait_one) {
                        cv_out.wait(lk, [&]() { return out_map.count(next_write) || worker_err != nullptr; });
                    }
                    if (worker_err) std::rethrow_exception(worker_err);
                    auto it = out_map.find(next_write);
                    if (it == out_map.end()) break;
                    raw = std::move(it->second);
                    out_map.erase(it);
                }
                process_block(raw);
                ++next_write;
                if (wait_one) break;
            }
        };

        try {
            for (size_t idx = 0; idx < entries.size(); ++idx) {
                const auto& e = entries[idx];
                if (::fseeko(fin, static_cast<off_t>(e.comp_offset), SEEK_SET) != 0) {
                    throw std::runtime_error("Failed to seek to block offset");
                }
                uint8_t bh[13]{};
                if (!read_exact(fin, bh, 13)) throw std::runtime_error("Unexpected EOF reading block header");
                uint32_t raw_len = read_u32_le(bh);
                uint8_t bflags = bh[4];
                uint32_t comp_len = read_u32_le(bh + 5);
                uint32_t crc = read_u32_le(bh + 9);
                if (raw_len != e.raw_len || bflags != e.bflags || comp_len != e.comp_len) {
                    throw std::runtime_error("Block header does not match CLZ1 Seek Table");
                }
                std::vector<uint8_t> payload(comp_len);
                if (comp_len > 0 && !read_exact(fin, payload.data(), comp_len)) {
                    throw std::runtime_error("Unexpected EOF reading block payload");
                }
                while (true) {
                    {
                        std::unique_lock<std::mutex> lk(mtx);
                        if (worker_err) std::rethrow_exception(worker_err);
                        if (in_q.size() + out_map.size() < max_inflight) break;
                    }
                    flush_ready(true);
                }
                {
                    std::lock_guard<std::mutex> lk(mtx);
                    in_q.push_back(Job{idx, raw_len, bflags, crc, std::move(payload)});
                }
                cv_in.notify_one();
                flush_ready(false);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            while (next_write < entries.size()) {
                flush_ready(true);
            }
        } catch (...) {
            {
                std::lock_guard<std::mutex> lk(mtx);
                eof_read = true;
            }
            cv_in.notify_all();
            for (auto& w : workers) if (w.joinable()) w.join();
            throw;
        }
        for (auto& w : workers) if (w.joinable()) w.join();
    }

    if (!carry.empty()) {
        emit_line(carry.data(), carry.size());
    }
    if (count_only) {
        std::fprintf(fout, "%llu\n", static_cast<unsigned long long>(match_count));
    }
    flush_or_throw(fout);
    return match_count;
}

} // namespace clench

static void print_help() {
    std::printf(
        "Clench 1.0.0 (CLZ1 C++17) - Live-Addressable Linux CLI compressor/decompressor\n"
        "Usage:\n"
        "  clench [-c | -d] [-t THREADS] [-b BLOCK_SIZE] [--no-bcj] [--page-align] [-v] [INPUT] [-o OUTPUT]\n"
        "  clench slice <INPUT.clz> --offset <N> --len <M> [-o OUTPUT] [-t THREADS]\n"
        "  clench grep [-i] [-c] [-n] [-t THREADS] <PATTERN> <INPUT.clz>\n\n"
        "Options:\n"
        "  -c, --compress    Compress input (default)\n"
        "  -d, --decompress  Decompress input\n"
        "  -o, --output      Output file path (default: stdout)\n"
        "  -t, --threads     Worker threads (default: 0 = auto all CPU cores)\n"
        "  -b, --block-size  Block size in bytes (default: 8388608 = 8 MiB, max 32 MiB)\n"
        "      --no-bcj      Disable x86/x86-64 ELF BCJ filter\n"
        "      --page-align  Align raw_buf in FLAG_SPLIT to 4 KiB page boundaries\n"
        "      --decode-floor <MB/s>  Enforce minimum single-core decode speed floor\n"
        "      --long        Enable 64 MiB cross-block Long-Distance Matcher\n"
        "  -p, --progress    Emit machine-readable progress to stderr\n"
        "  -v, --verbose     Print stats to stderr\n"
        "  -h, --help        Show this help\n");
}

int main(int argc, char** argv) {
    struct FileDeleter {
        bool close_on_exit;
        void operator()(std::FILE* f) const noexcept {
            if (f && close_on_exit) std::fclose(f);
        }
    };
    using UniqueFile = std::unique_ptr<std::FILE, FileDeleter>;

    auto open_output_safe = [](const std::string& out_path, std::FILE* fin_ptr,
                               bool fin_is_file, bool& out_is_reg) -> std::FILE* {
        out_is_reg = false;
        if (out_path == "-") return stdout;
        int fd = ::open(out_path.c_str(), O_WRONLY | O_CREAT, 0666);
        if (fd < 0) {
            std::perror(("clench: cannot open output " + out_path).c_str());
            return nullptr;
        }
        struct stat st_out{};
        if (::fstat(fd, &st_out) != 0) {
            ::close(fd);
            std::perror(("clench: cannot stat output " + out_path).c_str());
            return nullptr;
        }
        if (fin_is_file && fin_ptr) {
            struct stat st_in{};
            if (::fstat(::fileno(fin_ptr), &st_in) == 0 &&
                !S_ISCHR(st_out.st_mode) && !S_ISFIFO(st_out.st_mode) &&
                st_in.st_dev == st_out.st_dev && st_in.st_ino == st_out.st_ino) {
                ::close(fd);
                std::fprintf(stderr, "clench error: input and output refer to the same file ('%s')\n",
                             out_path.c_str());
                return nullptr;
            }
        }
        out_is_reg = S_ISREG(st_out.st_mode);
        if (out_is_reg && ::ftruncate(fd, 0) != 0) {
            ::close(fd);
            std::perror(("clench: cannot truncate output " + out_path).c_str());
            return nullptr;
        }
        std::FILE* f = ::fdopen(fd, "wb");
        if (!f) {
            ::close(fd);
            std::perror(("clench: cannot fdopen output " + out_path).c_str());
            return nullptr;
        }
        return f;
    };

    auto close_output_or_throw = [](UniqueFile& fout_ref, const std::string& out_path,
                                    bool out_is_reg) -> bool {
        std::FILE* raw_f = fout_ref.release();
        if (!raw_f) return true;
        if (out_path == "-") {
            if (std::fflush(raw_f) != 0) {
                std::perror("clench: error flushing stdout");
                return false;
            }
            return true;
        }
        if (std::fclose(raw_f) != 0) {
            std::perror(("clench: error closing output " + out_path).c_str());
            if (out_is_reg) ::unlink(out_path.c_str());
            return false;
        }
        return true;
    };

    if (argc >= 2 && std::string(argv[1]) == "info") {
        if (argc != 3) {
            std::fprintf(stderr, "clench info error: requires <INPUT.clz>\n");
            return 1;
        }
        UniqueFile fin(std::fopen(argv[2], "rb"), FileDeleter{true});
        if (!fin) { std::perror(("clench: cannot open input " + std::string(argv[2])).c_str()); return 1; }
        try {
            clench::info_stream(fin.get());
            return 0;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "clench info error: %s\n", e.what());
            return 1;
        }
    }

    if (argc >= 2 && std::string(argv[1]) == "slice") {
        std::string input_path;
        std::string output_path = "-";
        uint64_t offset = 0;
        uint64_t len = 0;
        bool has_offset = false, has_len = false;
        uint32_t threads = 0;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-h" || a == "--help") { print_help(); return 0; }
            else if (a == "--offset" && i + 1 < argc) { offset = std::strtoull(argv[++i], nullptr, 10); has_offset = true; }
            else if (a == "--len" && i + 1 < argc) { len = std::strtoull(argv[++i], nullptr, 10); has_len = true; }
            else if ((a == "-o" || a == "--output") && i + 1 < argc) output_path = argv[++i];
            else if ((a == "-t" || a == "--threads") && i + 1 < argc) {
                long t = std::atol(argv[++i]);
                threads = (t < 0) ? 0u : static_cast<uint32_t>(t);
            } else if (!a.empty() && a[0] == '-') {
                std::fprintf(stderr, "clench slice error: unknown option '%s'\n", a.c_str());
                return 1;
            } else if (input_path.empty()) {
                input_path = a;
            } else {
                std::fprintf(stderr, "clench slice error: unexpected argument '%s'\n", a.c_str());
                return 1;
            }
        }
        if (input_path.empty() || !has_offset || !has_len) {
            std::fprintf(stderr, "clench slice error: requires <INPUT.clz> --offset <N> --len <M>\n");
            return 1;
        }
        UniqueFile fin(std::fopen(input_path.c_str(), "rb"), FileDeleter{true});
        if (!fin) { std::perror(("clench: cannot open input " + input_path).c_str()); return 1; }
        bool out_is_reg = false;
        UniqueFile fout(open_output_safe(output_path, fin.get(), true, out_is_reg),
                        FileDeleter{output_path != "-"});
        if (!fout) return 1;
        try {
            clench::slice_stream(fin.get(), fout.get(), offset, len, threads);
            if (!close_output_or_throw(fout, output_path, out_is_reg)) return 1;
            return 0;
        } catch (const std::exception& e) {
            fout.reset();
            if (out_is_reg) ::unlink(output_path.c_str());
            std::fprintf(stderr, "clench slice error: %s\n", e.what());
            return 1;
        }
    }

    if (argc >= 2 && std::string(argv[1]) == "grep") {
        bool ignore_case = false, count_only = false, line_numbers = false;
        uint32_t threads = 0;
        std::vector<std::string> pos_args;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-h" || a == "--help") { print_help(); return 0; }
            else if (a == "-i") ignore_case = true;
            else if (a == "-c") count_only = true;
            else if (a == "-n") line_numbers = true;
            else if ((a == "-t" || a == "--threads") && i + 1 < argc) {
                long t = std::atol(argv[++i]);
                threads = (t < 0) ? 0u : static_cast<uint32_t>(t);
            } else if (!a.empty() && a[0] == '-') {
                std::fprintf(stderr, "clench grep error: unknown option '%s'\n", a.c_str());
                return 2;
            } else {
                pos_args.push_back(a);
            }
        }
        if (pos_args.size() != 2) {
            std::fprintf(stderr, "clench grep error: requires <PATTERN> <INPUT.clz>\n");
            return 2;
        }
        UniqueFile fin(std::fopen(pos_args[1].c_str(), "rb"), FileDeleter{true});
        if (!fin) { std::perror(("clench: cannot open input " + pos_args[1]).c_str()); return 2; }
        try {
            uint64_t matches = clench::grep_stream(fin.get(), stdout, pos_args[0], ignore_case, count_only, line_numbers, threads);
            return (matches > 0) ? 0 : 1;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "clench grep error: %s\n", e.what());
            return 2;
        }
    }

    bool decompress = false;
    bool use_bcj = true;
    bool page_align = false;
    bool verbose = false;
    bool verbose_blocks = false;
    bool explore = false;
    bool progress = false;
    uint32_t block_size = clench::DEFAULT_BLOCK_SIZE;
    double decode_floor_mbps = 0.0;
    bool long_ldm = false;
    uint32_t threads = 0;
    std::string input_path = "-";
    std::string output_path = "-";

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "--help") { print_help(); return 0; }
        else if (a == "-c" || a == "--compress") decompress = false;
        else if (a == "-d" || a == "--decompress") decompress = true;
        else if (a == "--no-bcj") use_bcj = false;
        else if (a == "--page-align") page_align = true;
        else if (a == "--long") long_ldm = true;
        else if (a == "--decode-floor" && i + 1 < argc) {
            decode_floor_mbps = std::atof(argv[++i]);
            if (decode_floor_mbps < 0.0) decode_floor_mbps = 0.0;
        }
        else if (a == "-v" || a == "--verbose") verbose = true;
        else if (a == "-vv") { verbose = true; verbose_blocks = true; }
        else if (a == "--explore") explore = true;
        else if (a == "-p" || a == "--progress") progress = true;
        else if ((a == "-o" || a == "--output") && i + 1 < argc) output_path = argv[++i];
        else if ((a == "-t" || a == "--threads") && i + 1 < argc) {
            long t = std::atol(argv[++i]);
            threads = (t < 0) ? 0u : static_cast<uint32_t>(t);
        }
        else if ((a == "-b" || a == "--block-size") && i + 1 < argc) {
            long long v = std::atoll(argv[++i]);
            if (v < 1024 || v > 32LL * 1024 * 1024) {
                std::fprintf(stderr, "clench error: block-size must be 1024..33554432\n");
                return 1;
            }
            block_size = static_cast<uint32_t>(v);
        } else if (!a.empty() && a[0] == '-' && a != "-") {
            std::fprintf(stderr, "clench error: unknown option '%s'\n", a.c_str());
            return 1;
        } else {
            if (input_path != "-") {
                std::fprintf(stderr, "clench error: unexpected extra input argument '%s'\n", a.c_str());
                return 1;
            }
            input_path = a;
        }
    }

    UniqueFile fin((input_path == "-") ? stdin : std::fopen(input_path.c_str(), "rb"),
                   FileDeleter{input_path != "-"});
    if (!fin) {
        std::perror(("clench: cannot open input " + input_path).c_str());
        return 1;
    }
    bool out_is_reg = false;
    UniqueFile fout(open_output_safe(output_path, fin.get(), input_path != "-", out_is_reg),
                    FileDeleter{output_path != "-"});
    if (!fout) {
        return 1;
    }

    uint64_t total_hint = 0;
    if (input_path != "-") {
        if (::fseeko(fin.get(), 0, SEEK_END) == 0) {
            off_t sz = ::ftello(fin.get());
            if (sz > 0) total_hint = static_cast<uint64_t>(sz);
            ::fseeko(fin.get(), 0, SEEK_SET);
        }
    }

    int rc = 0;
    try {
        if (decompress) clench::decompress_stream(fin.get(), fout.get(), verbose, progress, total_hint, threads);
        else clench::compress_stream(fin.get(), fout.get(), block_size, use_bcj, verbose, progress, total_hint, threads, page_align, decode_floor_mbps, long_ldm, verbose_blocks, explore);
        if (!close_output_or_throw(fout, output_path, out_is_reg)) {
            rc = 1;
        }
    } catch (const std::exception& e) {
        fout.reset();
        if (out_is_reg) ::unlink(output_path.c_str());
        std::fprintf(stderr, "clench error: %s\n", e.what());
        rc = 1;
    }
    return rc;
}