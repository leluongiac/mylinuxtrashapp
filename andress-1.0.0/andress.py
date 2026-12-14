#!/usr/bin/env python3
"""
andress — Công cụ nén tệp tin Android APK với tỷ lệ nén cao nhất (Android + Compress)
====================================================================================
Nén tệp tin .apk xuống dung lượng nhỏ nhất nhưng vẫn đảm bảo:
  1. Luồng RFC 1951 Deflate chuẩn 100% (tốc độ giải nén trên Android nhanh như ZIP)
  2. Tuân thủ chuẩn Android APK (resources.arsc không nén & căn lề 4-byte, zipalign)
  3. Ký lại chữ ký số APK Signature Scheme v1 (JAR) + v2 (APK Sig Block 42)
"""

import argparse
import base64
import datetime
import hashlib
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor, as_completed

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from cryptography.hazmat.primitives.serialization import pkcs7
from cryptography.x509.oid import NameOID

__version__ = "1.0.0"

# Embedded C11 source for Multi-threaded Zopfli-grade Optimal Deflate (pthread + convergence early-exit)
ZOPFLI_OPT_C = r"""
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <pthread.h>

#define WINDOW_SIZE 32768
#define MIN_MATCH 3
#define MAX_MATCH 258
#define HASH_BITS 15
#define HASH_SIZE (1 << HASH_BITS)
#define HASH_MASK (HASH_SIZE - 1)
#define MAX_CHAIN 1024
#define BLOCK_SIZE (512U * 1024U)
#define INF_COST 1e30

static const int LEN_BASE[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const int LEN_EXTRA[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const int DIST_BASE[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577
};
static const int DIST_EXTRA[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const int CL_ORDER[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static uint8_t len_to_sym[259];
static uint8_t dist_to_sym_table[32769];

static void init_tables(void) {
    for (int i = 0; i < 29; i++) {
        int start = LEN_BASE[i];
        int end = (i == 28) ? 258 : LEN_BASE[i + 1] - 1;
        for (int l = start; l <= end; l++) len_to_sym[l] = (uint8_t)i;
    }
    for (int i = 0; i < 30; i++) {
        int start = DIST_BASE[i];
        int end = (i == 29) ? 32768 : DIST_BASE[i + 1] - 1;
        for (int d = start; d <= end; d++) dist_to_sym_table[d] = (uint8_t)i;
    }
}

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t byte_pos;
    uint32_t bit_buf;
    int bit_cnt;
} BitWriter;

static void bw_init(BitWriter *bw) {
    bw->cap = 65536;
    bw->buf = (uint8_t *)malloc(bw->cap);
    bw->byte_pos = 0;
    bw->bit_buf = 0;
    bw->bit_cnt = 0;
}

static inline void bw_ensure(BitWriter *bw, size_t extra) {
    if (bw->byte_pos + extra + 16U >= bw->cap) {
        while (bw->byte_pos + extra + 16U >= bw->cap) bw->cap *= 2U;
        bw->buf = (uint8_t *)realloc(bw->buf, bw->cap);
    }
}

static inline void bw_write_bits(BitWriter *bw, uint32_t val, int nbits) {
    bw_ensure(bw, 8U);
    bw->bit_buf |= (val << bw->bit_cnt);
    bw->bit_cnt += nbits;
    while (bw->bit_cnt >= 8) {
        bw->buf[bw->byte_pos++] = (uint8_t)(bw->bit_buf & 0xFFU);
        bw->bit_buf >>= 8;
        bw->bit_cnt -= 8;
    }
}

static inline void bw_write_huff(BitWriter *bw, uint32_t code, int len) {
    uint32_t rev = 0;
    for (int i = 0; i < len; i++) {
        rev = (rev << 1) | (code & 1U);
        code >>= 1;
    }
    bw_write_bits(bw, rev, len);
}

static void bw_align_byte(BitWriter *bw) {
    if (bw->bit_cnt > 0) {
        bw_ensure(bw, 1U);
        bw->buf[bw->byte_pos++] = (uint8_t)(bw->bit_buf & 0xFFU);
        bw->bit_buf = 0;
        bw->bit_cnt = 0;
    }
}

static void bw_write_bytes(BitWriter *bw, const uint8_t *data, size_t len) {
    bw_align_byte(bw);
    bw_ensure(bw, len);
    memcpy(bw->buf + bw->byte_pos, data, len);
    bw->byte_pos += len;
}

static void bw_append_bitwriter(BitWriter *dst, const BitWriter *src) {
    if (dst->bit_cnt == 0) {
        bw_ensure(dst, src->byte_pos + 4U);
        if (src->byte_pos > 0) {
            memcpy(dst->buf + dst->byte_pos, src->buf, src->byte_pos);
            dst->byte_pos += src->byte_pos;
        }
        dst->bit_buf = src->bit_buf;
        dst->bit_cnt = src->bit_cnt;
    } else {
        for (size_t i = 0; i < src->byte_pos; i++) {
            bw_write_bits(dst, (uint32_t)src->buf[i], 8);
        }
        if (src->bit_cnt > 0) {
            bw_write_bits(dst, src->bit_buf, src->bit_cnt);
        }
    }
}

static int cmp_sym_freq(const void *a, const void *b) {
    const uint64_t *pa = (const uint64_t *)a;
    const uint64_t *pb = (const uint64_t *)b;
    if (*pa < *pb) return -1;
    if (*pa > *pb) return 1;
    return 0;
}

static void build_huffman_lengths(const uint64_t *freqs, int num_syms, int max_bits, int *lengths) {
    memset(lengths, 0, sizeof(int) * (size_t)num_syms);
    int active_syms[288];
    uint64_t active_freqs[288];
    int n = 0;
    for (int i = 0; i < num_syms; i++) {
        if (freqs[i] > 0) {
            active_syms[n] = i;
            active_freqs[n] = freqs[i];
            n++;
        }
    }
    if (n == 0) return;
    if (n == 1) { lengths[active_syms[0]] = 1; return; }
    if (n == 2) { lengths[active_syms[0]] = 1; lengths[active_syms[1]] = 1; return; }

    uint64_t packed[288];
    for (int i = 0; i < n; i++) packed[i] = (active_freqs[i] << 10) | (uint64_t)i;
    qsort(packed, (size_t)n, sizeof(uint64_t), cmp_sym_freq);

    int sorted_syms[288];
    uint64_t sorted_freqs[288];
    for (int i = 0; i < n; i++) {
        int idx = (int)(packed[i] & 0x3FFU);
        sorted_syms[i] = active_syms[idx];
        sorted_freqs[i] = active_freqs[idx];
    }

    typedef struct BNode {
        uint64_t weight;
        int sym;
        struct BNode *left;
        struct BNode *right;
    } BNode;

    size_t pool_cap = (size_t)max_bits * 2U * (size_t)n + 16U;
    size_t list_cap = 2U * (size_t)n + 4U;
    BNode *bpool = (BNode *)malloc(sizeof(BNode) * pool_cap);
    size_t bidx = 0;
    BNode **blist = (BNode **)malloc(sizeof(BNode *) * list_cap);
    BNode **bnlist = (BNode **)malloc(sizeof(BNode *) * list_cap);
    int blen = 0;

    for (int level = 0; level < max_bits; level++) {
        int nlen = 0, il = 0, ip = 0, np = blen / 2;
        while (il < n || ip < np) {
            int take_leaf = 0;
            if (il < n && ip < np) {
                uint64_t pw = blist[2 * ip]->weight + blist[2 * ip + 1]->weight;
                if (sorted_freqs[il] <= pw) take_leaf = 1;
            } else if (il < n) {
                take_leaf = 1;
            }
            BNode *nd = &bpool[bidx++];
            if (take_leaf) {
                nd->weight = sorted_freqs[il];
                nd->sym = sorted_syms[il];
                nd->left = nd->right = NULL;
                il++;
            } else {
                nd->left = blist[2 * ip];
                nd->right = blist[2 * ip + 1];
                nd->weight = nd->left->weight + nd->right->weight;
                nd->sym = -1;
                ip++;
            }
            bnlist[nlen++] = nd;
        }
        memcpy(blist, bnlist, sizeof(BNode *) * (size_t)nlen);
        blen = nlen;
    }

    int take = 2 * n - 2;
    if (take > blen) take = blen;
    BNode **stack = (BNode **)malloc(sizeof(BNode *) * (bidx + 16U));
    size_t sp = 0;
    for (int i = 0; i < take; i++) stack[sp++] = blist[i];
    while (sp > 0) {
        BNode *nd = stack[--sp];
        if (nd->sym >= 0) lengths[nd->sym]++;
        else {
            if (nd->left) stack[sp++] = nd->left;
            if (nd->right) stack[sp++] = nd->right;
        }
    }
    free(stack); free(bpool); free(blist); free(bnlist);
}

static void build_canonical_codes(const int *lengths, int num_syms, uint32_t *codes) {
    uint32_t bl_count[16] = {0};
    for (int i = 0; i < num_syms; i++) if (lengths[i] > 0) bl_count[lengths[i]]++;
    uint32_t next_code[16] = {0}, code = 0;
    for (int bits = 1; bits <= 15; bits++) {
        code = (code + bl_count[bits - 1]) << 1;
        next_code[bits] = code;
    }
    for (int i = 0; i < num_syms; i++) {
        int len = lengths[i];
        codes[i] = (len != 0) ? next_code[len]++ : 0U;
    }
}

typedef struct { uint8_t sym[320]; uint8_t extra[320]; int count; } RLESeq;
typedef struct { uint16_t litlen; uint16_t dist; } LZToken;

static void rle_encode_lengths(const int *lit_lens, int hlit, const int *dist_lens, int hdist, RLESeq *out) {
    int all[320], total = hlit + hdist;
    for (int i = 0; i < hlit; i++) all[i] = lit_lens[i];
    for (int i = 0; i < hdist; i++) all[hlit + i] = dist_lens[i];
    out->count = 0;
    int i = 0;
    while (i < total) {
        int val = all[i], run = 1;
        while (i + run < total && all[i + run] == val) run++;
        if (val == 0) {
            while (run >= 11) {
                int r = run > 138 ? 138 : run;
                out->sym[out->count] = 18; out->extra[out->count++] = (uint8_t)(r - 11);
                run -= r; i += r;
            }
            if (run >= 3) {
                out->sym[out->count] = 17; out->extra[out->count++] = (uint8_t)(run - 3);
                i += run; run = 0;
            }
            while (run > 0) { out->sym[out->count] = 0; out->extra[out->count++] = 0; i++; run--; }
        } else {
            out->sym[out->count] = (uint8_t)val; out->extra[out->count++] = 0; i++; run--;
            while (run >= 3) {
                int r = run > 6 ? 6 : run;
                out->sym[out->count] = 16; out->extra[out->count++] = (uint8_t)(r - 3);
                run -= r; i += r;
            }
            while (run > 0) { out->sym[out->count] = (uint8_t)val; out->extra[out->count++] = 0; i++; run--; }
        }
    }
}

static double compute_block_bit_cost(
    const LZToken *tokens, int ntokens,
    int *lit_lens, int *dist_lens,
    int *out_hlit, int *out_hdist, int *out_hclen,
    int cl_lens[19], RLESeq *rle_out
) {
    uint64_t lfreq[286] = {0}, dfreq[30] = {0};
    for (int i = 0; i < ntokens; i++) {
        if (tokens[i].dist == 0) lfreq[tokens[i].litlen]++;
        else {
            int len = (int)tokens[i].litlen - 254;
            lfreq[257 + (int)len_to_sym[len]]++;
            dfreq[dist_to_sym_table[tokens[i].dist]]++;
        }
    }
    lfreq[256] = 1;
    int has_dist = 0;
    for (int i = 0; i < 30; i++) if (dfreq[i] > 0) { has_dist = 1; break; }
    if (!has_dist) dfreq[0] = 1;

    build_huffman_lengths(lfreq, 286, 15, lit_lens);
    build_huffman_lengths(dfreq, 30, 15, dist_lens);

    int hlit = 286;
    while (hlit > 257 && lit_lens[hlit - 1] == 0) hlit--;
    int hdist = 30;
    while (hdist > 1 && dist_lens[hdist - 1] == 0) hdist--;

    rle_encode_lengths(lit_lens, hlit, dist_lens, hdist, rle_out);

    uint64_t clfreq[19] = {0};
    for (int i = 0; i < rle_out->count; i++) clfreq[rle_out->sym[i]]++;
    build_huffman_lengths(clfreq, 19, 7, cl_lens);

    int hclen = 19;
    while (hclen > 4 && cl_lens[CL_ORDER[hclen - 1]] == 0) hclen--;

    double bits = 17.0 + 3.0 * (double)hclen;
    for (int i = 0; i < rle_out->count; i++) {
        int s = rle_out->sym[i];
        bits += (double)cl_lens[s] + (s == 16 ? 2.0 : (s == 17 ? 3.0 : (s == 18 ? 7.0 : 0.0)));
    }
    for (int i = 0; i < 286; i++) {
        if (lfreq[i] > 0) bits += (double)lfreq[i] * (double)(lit_lens[i] + ((i >= 257) ? LEN_EXTRA[i - 257] : 0));
    }
    for (int i = 0; i < 30; i++) {
        if (dfreq[i] > 0) bits += (double)dfreq[i] * (double)(dist_lens[i] + DIST_EXTRA[i]);
    }
    *out_hlit = hlit; *out_hdist = hdist; *out_hclen = hclen;
    return bits;
}

static void write_dynamic_block(
    BitWriter *bw, int is_final,
    const LZToken *tokens, int ntokens,
    const int *lit_lens, const int *dist_lens,
    int hlit, int hdist, int hclen,
    const int cl_lens[19], const RLESeq *rle
) {
    uint32_t lit_codes[286], dist_codes[30], cl_codes[19];
    build_canonical_codes(lit_lens, 286, lit_codes);
    build_canonical_codes(dist_lens, 30, dist_codes);
    build_canonical_codes(cl_lens, 19, cl_codes);

    bw_write_bits(bw, (uint32_t)is_final, 1);
    bw_write_bits(bw, 2U, 2);
    bw_write_bits(bw, (uint32_t)(hlit - 257), 5);
    bw_write_bits(bw, (uint32_t)(hdist - 1), 5);
    bw_write_bits(bw, (uint32_t)(hclen - 4), 4);
    for (int i = 0; i < hclen; i++) bw_write_bits(bw, (uint32_t)cl_lens[CL_ORDER[i]], 3);
    for (int i = 0; i < rle->count; i++) {
        int s = rle->sym[i];
        bw_write_huff(bw, cl_codes[s], cl_lens[s]);
        if (s == 16) bw_write_bits(bw, rle->extra[i], 2);
        else if (s == 17) bw_write_bits(bw, rle->extra[i], 3);
        else if (s == 18) bw_write_bits(bw, rle->extra[i], 7);
    }
    for (int i = 0; i < ntokens; i++) {
        if (tokens[i].dist == 0) {
            int lit = tokens[i].litlen;
            bw_write_huff(bw, lit_codes[lit], lit_lens[lit]);
        } else {
            int len = (int)tokens[i].litlen - 254;
            int lsym_idx = (int)len_to_sym[len];
            int lsym = 257 + lsym_idx;
            bw_write_huff(bw, lit_codes[lsym], lit_lens[lsym]);
            if (LEN_EXTRA[lsym_idx] > 0) bw_write_bits(bw, (uint32_t)(len - LEN_BASE[lsym_idx]), LEN_EXTRA[lsym_idx]);
            int d = (int)tokens[i].dist;
            int dsym = (int)dist_to_sym_table[d];
            bw_write_huff(bw, dist_codes[dsym], dist_lens[dsym]);
            if (DIST_EXTRA[dsym] > 0) bw_write_bits(bw, (uint32_t)(d - DIST_BASE[dsym]), DIST_EXTRA[dsym]);
        }
    }
    bw_write_huff(bw, lit_codes[256], lit_lens[256]);
}

static void write_fixed_block(BitWriter *bw, int is_final, const LZToken *tokens, int ntokens) {
    int lit_lens[288], dist_lens[32];
    uint32_t lit_codes[288], dist_codes[32];
    for (int i = 0; i <= 143; i++) lit_lens[i] = 8;
    for (int i = 144; i <= 255; i++) lit_lens[i] = 9;
    for (int i = 256; i <= 279; i++) lit_lens[i] = 7;
    for (int i = 280; i <= 287; i++) lit_lens[i] = 8;
    for (int i = 0; i < 32; i++) dist_lens[i] = 5;
    build_canonical_codes(lit_lens, 288, lit_codes);
    build_canonical_codes(dist_lens, 32, dist_codes);

    bw_write_bits(bw, (uint32_t)is_final, 1);
    bw_write_bits(bw, 1U, 2);
    for (int i = 0; i < ntokens; i++) {
        if (tokens[i].dist == 0) {
            int lit = tokens[i].litlen;
            bw_write_huff(bw, lit_codes[lit], lit_lens[lit]);
        } else {
            int len = (int)tokens[i].litlen - 254;
            int lsym_idx = (int)len_to_sym[len];
            int lsym = 257 + lsym_idx;
            bw_write_huff(bw, lit_codes[lsym], lit_lens[lsym]);
            if (LEN_EXTRA[lsym_idx] > 0) bw_write_bits(bw, (uint32_t)(len - LEN_BASE[lsym_idx]), LEN_EXTRA[lsym_idx]);
            int d = (int)tokens[i].dist;
            int dsym = (int)dist_to_sym_table[d];
            bw_write_huff(bw, dist_codes[dsym], dist_lens[dsym]);
            if (DIST_EXTRA[dsym] > 0) bw_write_bits(bw, (uint32_t)(d - DIST_BASE[dsym]), DIST_EXTRA[dsym]);
        }
    }
    bw_write_huff(bw, lit_codes[256], lit_lens[256]);
}

static double compute_fixed_bit_cost(const LZToken *tokens, int ntokens) {
    double bits = 10.0;
    for (int i = 0; i < ntokens; i++) {
        if (tokens[i].dist == 0) bits += (tokens[i].litlen <= 143) ? 8.0 : 9.0;
        else {
            int lsym_idx = (int)len_to_sym[(int)tokens[i].litlen - 254];
            bits += (double)(((257 + lsym_idx) <= 279 ? 7 : 8) + LEN_EXTRA[lsym_idx] + 5 + DIST_EXTRA[dist_to_sym_table[tokens[i].dist]]);
        }
    }
    return bits;
}

static void compress_block(const uint8_t *data, size_t start, size_t end, const int *prev, int iterations, int is_final, BitWriter *bw) {
    size_t n = end - start;
    if (n == 0) return;

    #define MAX_MATCHES_POS 16U
    typedef struct { uint16_t len; uint16_t dist; } PosMatch;
    PosMatch *pos_matches = (PosMatch *)malloc(sizeof(PosMatch) * n * MAX_MATCHES_POS);
    uint8_t *num_pos_matches = (uint8_t *)calloc(n, sizeof(uint8_t));

    uint16_t *same = (uint16_t *)malloc(sizeof(uint16_t) * n);
    if (n > 0) {
        same[n - 1U] = 1U;
        for (size_t i = n - 1U; i > 0U; i--) {
            if (data[start + i - 1U] == data[start + i]) {
                uint16_t s = (uint16_t)(same[i] + 1U);
                same[i - 1U] = (s > MAX_MATCH) ? (uint16_t)MAX_MATCH : s;
            } else {
                same[i - 1U] = 1U;
            }
        }
    }

    for (size_t idx = 0; idx < n; idx++) {
        size_t pos = start + idx;
        int limit = (pos > WINDOW_SIZE) ? (int)(pos - WINDOW_SIZE) : 0;
        int cur = prev[pos], best_l = MIN_MATCH - 1, chain = 0;
        uint8_t cnt = 0;
        size_t avail = end - pos;
        if (avail > MAX_MATCH) avail = MAX_MATCH;
        if (avail >= MIN_MATCH) {
            if (idx > 0 && data[pos - 1U] == data[pos] && same[idx] >= MIN_MATCH) {
                size_t rle_l = (same[idx] < avail) ? (size_t)same[idx] : avail;
                best_l = (int)rle_l;
                pos_matches[idx * MAX_MATCHES_POS + cnt].len = (uint16_t)best_l;
                pos_matches[idx * MAX_MATCHES_POS + cnt].dist = 1U;
                cnt++;
            }
            if (best_l < (int)avail) {
                int max_chain = (best_l >= 64) ? 64 : ((best_l >= 32) ? 256 : MAX_CHAIN);
                while (cur >= limit && chain < max_chain) {
                    size_t cur_u = (size_t)cur;
                    size_t dist = pos - cur_u;
                    if (dist > WINDOW_SIZE) break;
                    if ((best_l < MIN_MATCH || ((size_t)best_l < avail && data[cur_u + (size_t)best_l] == data[pos + (size_t)best_l])) &&
                        data[cur_u] == data[pos] && data[cur_u + 1U] == data[pos + 1U] && data[cur_u + 2U] == data[pos + 2U]) {
                        size_t l = 3;
                        while (l < avail && data[cur_u + l] == data[pos + l]) l++;
                        if ((int)l > best_l) {
                            best_l = (int)l;
                            if (cnt < MAX_MATCHES_POS) {
                                pos_matches[idx * MAX_MATCHES_POS + cnt].len = (uint16_t)best_l;
                                pos_matches[idx * MAX_MATCHES_POS + cnt].dist = (uint16_t)dist;
                                cnt++;
                            } else {
                                pos_matches[idx * MAX_MATCHES_POS + MAX_MATCHES_POS - 1U].len = (uint16_t)best_l;
                                pos_matches[idx * MAX_MATCHES_POS + MAX_MATCHES_POS - 1U].dist = (uint16_t)dist;
                            }
                            if (best_l >= (int)avail) break;
                            if (best_l >= 64) max_chain = 64;
                            else if (best_l >= 32 && max_chain > 256) max_chain = 256;
                        }
                    }
                    cur = prev[cur_u]; chain++;
                }
            }
        }
        num_pos_matches[idx] = cnt;
    }
    free(same);

    double lit_cost[286], dist_cost[30];
    for (int i = 0; i < 256; i++) lit_cost[i] = 8.0;
    lit_cost[256] = 10.0;
    for (int i = 257; i < 286; i++) lit_cost[i] = 7.0;
    for (int i = 0; i < 30; i++) dist_cost[i] = 5.0;

    double *dp_cost = (double *)malloc(sizeof(double) * (n + 1U));
    uint16_t *dp_len = (uint16_t *)malloc(sizeof(uint16_t) * (n + 1U));
    uint16_t *dp_dist = (uint16_t *)malloc(sizeof(uint16_t) * (n + 1U));
    LZToken *tokens = (LZToken *)malloc(sizeof(LZToken) * (n + 1U));
    LZToken *best_tokens = (LZToken *)malloc(sizeof(LZToken) * (n + 1U));
    int best_ntokens = 0, best_is_fixed = 0;
    double best_bits = INF_COST;
    double prev_iter_bits = INF_COST;
    int stale_iters = 0;
    int best_lit_lens[286] = {0}, best_dist_lens[30] = {0}, best_cl_lens[19] = {0};
    int best_hlit = 286, best_hdist = 1, best_hclen = 4;
    RLESeq best_rle;
    memset(&best_rle, 0, sizeof(best_rle));

    for (int iter = 0; iter < iterations; iter++) {
        for (size_t i = 0; i <= n; i++) dp_cost[i] = INF_COST;
        dp_cost[0] = 0.0;

        for (size_t idx = 0; idx < n; idx++) {
            double c0 = dp_cost[idx];
            if (c0 >= INF_COST) continue;
            double lc = c0 + lit_cost[data[start + idx]];
            if (lc < dp_cost[idx + 1U]) {
                dp_cost[idx + 1U] = lc; dp_len[idx + 1U] = 1; dp_dist[idx + 1U] = 0;
            }
            uint8_t cnt = num_pos_matches[idx];
            if (cnt > 0) {
                size_t prev_l = 2;
                for (size_t m = 0; m < (size_t)cnt; m++) {
                    size_t mlen = pos_matches[idx * MAX_MATCHES_POS + m].len;
                    uint16_t mdist = pos_matches[idx * MAX_MATCHES_POS + m].dist;
                    int dsym = (int)dist_to_sym_table[mdist];
                    double dcost = dist_cost[dsym] + (double)DIST_EXTRA[dsym];
                    for (size_t l = prev_l + 1U; l <= mlen; l++) {
                        int lsym_idx = (int)len_to_sym[l];
                        double mc = c0 + lit_cost[257 + lsym_idx] + (double)LEN_EXTRA[lsym_idx] + dcost;
                        if (mc < dp_cost[idx + l]) {
                            dp_cost[idx + l] = mc; dp_len[idx + l] = (uint16_t)l; dp_dist[idx + l] = mdist;
                        }
                    }
                    prev_l = mlen;
                }
            }
        }

        int ntok = 0;
        size_t p = n;
        while (p > 0) {
            uint16_t l = dp_len[p], d = dp_dist[p];
            if (d == 0) { tokens[ntok].litlen = data[start + p - 1U]; tokens[ntok].dist = 0; p -= 1U; }
            else { tokens[ntok].litlen = (uint16_t)(254U + l); tokens[ntok].dist = d; p -= (size_t)l; }
            ntok++;
        }
        for (int i = 0; i < ntok / 2; i++) {
            LZToken tmp = tokens[i]; tokens[i] = tokens[ntok - 1 - i]; tokens[ntok - 1 - i] = tmp;
        }

        int lit_lens[286], dist_lens[30], cl_lens[19], hlit, hdist, hclen;
        RLESeq rle;
        double dyn_bits = compute_block_bit_cost(tokens, ntok, lit_lens, dist_lens, &hlit, &hdist, &hclen, cl_lens, &rle);
        double fix_bits = compute_fixed_bit_cost(tokens, ntok);
        int is_fix = (fix_bits < dyn_bits);
        double cur_bits = is_fix ? fix_bits : dyn_bits;

        if (cur_bits < best_bits) {
            best_bits = cur_bits; best_is_fixed = is_fix; best_ntokens = ntok;
            memcpy(best_tokens, tokens, sizeof(LZToken) * (size_t)ntok);
            memcpy(best_lit_lens, lit_lens, sizeof(lit_lens));
            memcpy(best_dist_lens, dist_lens, sizeof(dist_lens));
            memcpy(best_cl_lens, cl_lens, sizeof(cl_lens));
            best_hlit = hlit; best_hdist = hdist; best_hclen = hclen; best_rle = rle;
            stale_iters = 0;
        } else {
            stale_iters++;
        }

        if (iter >= 2 && (fabs(cur_bits - prev_iter_bits) < 0.5 || stale_iters >= 2)) {
            break;
        }
        prev_iter_bits = cur_bits;

        for (int i = 0; i < 286; i++) lit_cost[i] = (lit_lens[i] > 0) ? (double)lit_lens[i] : 15.0;
        for (int i = 0; i < 30; i++) dist_cost[i] = (dist_lens[i] > 0) ? (double)dist_lens[i] : 15.0;
    }

    double stored_bits = 35.0 + (double)n * 8.0;
    if (stored_bits < best_bits && n <= 65535U) {
        bw_write_bits(bw, (uint32_t)is_final, 1); bw_write_bits(bw, 0U, 2); bw_align_byte(bw);
        uint16_t len16 = (uint16_t)n, nlen16 = (uint16_t)(~len16);
        uint8_t hdr[4] = {(uint8_t)(len16 & 0xFFU), (uint8_t)(len16 >> 8), (uint8_t)(nlen16 & 0xFFU), (uint8_t)(nlen16 >> 8)};
        bw_write_bytes(bw, hdr, 4); bw_write_bytes(bw, data + start, n);
    } else if (best_is_fixed) {
        write_fixed_block(bw, is_final, best_tokens, best_ntokens);
    } else {
        write_dynamic_block(bw, is_final, best_tokens, best_ntokens, best_lit_lens, best_dist_lens, best_hlit, best_hdist, best_hclen, best_cl_lens, &best_rle);
    }

    free(pos_matches); free(num_pos_matches); free(dp_cost); free(dp_len); free(dp_dist); free(tokens); free(best_tokens);
}

typedef struct {
    const uint8_t *data;
    size_t fsize;
    const int *prev;
    int iterations;
    size_t num_blocks;
    const size_t *block_order;
    BitWriter *block_bws;
    size_t next_block;
    int report_progress;
    pthread_mutex_t lock;
} WorkQueue;

static void *worker_fn(void *arg) {
    WorkQueue *q = (WorkQueue *)arg;
    for (;;) {
        size_t seq;
        pthread_mutex_lock(&q->lock);
        seq = q->next_block++;
        pthread_mutex_unlock(&q->lock);
        if (seq >= q->num_blocks) break;
        size_t b = q->block_order[seq];

        size_t start = b * (size_t)BLOCK_SIZE;
        size_t end = start + (size_t)BLOCK_SIZE;
        if (end > q->fsize) end = q->fsize;
        int is_final = (b + 1U == q->num_blocks) ? 1 : 0;

        bw_init(&q->block_bws[b]);
        compress_block(q->data, start, end, q->prev, q->iterations, is_final, &q->block_bws[b]);

        if (q->report_progress) {
            pthread_mutex_lock(&q->lock);
            fprintf(stderr, "P %zu\n", end - start);
            fflush(stderr);
            pthread_mutex_unlock(&q->lock);
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 3) return 1;
    int iterations = (argc >= 4) ? atoi(argv[3]) : 15;
    if (iterations < 1) iterations = 1;
    int threads = (argc >= 5) ? atoi(argv[4]) : 1;
    if (threads < 1) threads = 1;
    int report_progress = (argc >= 6) ? atoi(argv[5]) : 0;
    init_tables();

    FILE *fin = fopen(argv[1], "rb");
    if (!fin) return 1;
    fseek(fin, 0, SEEK_END);
    long raw_sz = ftell(fin);
    if (raw_sz < 0) { fclose(fin); return 1; }
    size_t fsize = (size_t)raw_sz;
    fseek(fin, 0, SEEK_SET);
    uint8_t *data = (uint8_t *)malloc(fsize ? fsize : 1U);
    if (fsize > 0 && fread(data, 1, fsize, fin) != fsize) { free(data); fclose(fin); return 1; }
    fclose(fin);

    BitWriter bw;
    bw_init(&bw);
    if (fsize == 0) {
        bw_write_bits(&bw, 1U, 1); bw_write_bits(&bw, 1U, 2); bw_write_bits(&bw, 0U, 7); bw_align_byte(&bw);
    } else {
        int *head = (int *)malloc(sizeof(int) * HASH_SIZE);
        int *prev = (int *)malloc(sizeof(int) * fsize);
        for (int i = 0; i < HASH_SIZE; i++) head[i] = -1;
        for (size_t i = 0; i < fsize; i++) prev[i] = -1;
        for (size_t i = 0; i + 2U < fsize; i++) {
            uint32_t h = (((uint32_t)data[i] << 10) ^ ((uint32_t)data[i + 1U] << 5) ^ (uint32_t)data[i + 2U]) & HASH_MASK;
            prev[i] = head[h]; head[h] = (int)i;
        }

        size_t num_blocks = (fsize + (size_t)BLOCK_SIZE - 1U) / (size_t)BLOCK_SIZE;
        if ((size_t)threads > num_blocks) threads = (int)num_blocks;
        BitWriter *block_bws = (BitWriter *)calloc(num_blocks, sizeof(BitWriter));

        size_t *block_order = (size_t *)malloc(sizeof(size_t) * num_blocks);
        size_t bo_idx = 0;
        size_t stride = (num_blocks >= 8U) ? 8U : 1U;
        for (size_t off = 0; off < stride; off++) {
            for (size_t b = off; b < num_blocks; b += stride) {
                block_order[bo_idx++] = b;
            }
        }

        WorkQueue q;
        q.data = data;
        q.fsize = fsize;
        q.prev = prev;
        q.iterations = iterations;
        q.num_blocks = num_blocks;
        q.block_order = block_order;
        q.block_bws = block_bws;
        q.next_block = 0;
        q.report_progress = report_progress;
        pthread_mutex_init(&q.lock, NULL);

        if (threads <= 1) {
            worker_fn(&q);
        } else {
            pthread_t *tids = (pthread_t *)malloc(sizeof(pthread_t) * (size_t)threads);
            for (int t = 0; t < threads; t++) pthread_create(&tids[t], NULL, worker_fn, &q);
            for (int t = 0; t < threads; t++) pthread_join(tids[t], NULL);
            free(tids);
        }
        pthread_mutex_destroy(&q.lock);

        for (size_t b = 0; b < num_blocks; b++) {
            bw_append_bitwriter(&bw, &block_bws[b]);
            free(block_bws[b].buf);
        }
        bw_align_byte(&bw);
        free(block_order);
        free(block_bws);
        free(head); free(prev);
    }

    FILE *fout = fopen(argv[2], "wb");
    if (!fout) { free(bw.buf); free(data); return 1; }
    fwrite(bw.buf, 1, bw.byte_pos, fout);
    fclose(fout);
    free(bw.buf); free(data);
    return 0;
}
"""


class AnsiTheme:
    """Bảng màu Cyberpunk Neon (Tím -> Hồng -> Cyan), tự động tắt khi NO_COLOR hoặc không phải TTY."""

    RESET = "\033[0m"
    BOLD = "\033[1m"
    DIM = "\033[38;2;108;112;134m"
    PURPLE = "\033[38;2;157;78;221m"
    PINK = "\033[38;2;255;42;133m"
    CYAN = "\033[38;2;0;245;212m"
    GREEN = "\033[38;2;0;255;156m"
    AMBER = "\033[38;2;255;214;10m"
    WHITE = "\033[38;2;248;248;242m"
    TRACK = "\033[38;2;68;71;90m"

    STOPS = ((157, 78, 221), (255, 42, 133), (0, 245, 212))  # Tím -> Hồng -> Cyan

    def __init__(self, stream=None, force_color: bool | None = None):
        self.stream = stream if stream is not None else sys.stdout
        if force_color is not None:
            self.enabled = force_color
        elif os.environ.get("NO_COLOR"):
            self.enabled = False
        elif os.environ.get("TERM") == "dumb":
            self.enabled = False
        else:
            self.enabled = hasattr(self.stream, "isatty") and self.stream.isatty()

    def c(self, color: str, text: str, bold: bool = False) -> str:
        if not self.enabled:
            return text
        prefix = f"{self.BOLD}{color}" if bold else color
        return f"{prefix}{text}{self.RESET}"

    def gradient_bar(self, ratio: float, width: int = 28) -> str:
        ratio = max(0.0, min(1.0, ratio))
        exact = ratio * width
        full = int(exact)
        frac = exact - full
        partials = " ▏▎▍▌▋▊▉"
        has_partial = full < width and frac > 0.05
        part_char = partials[min(7, max(1, int(frac * 8)))] if has_partial else ""
        empty = width - full - (1 if has_partial else 0)

        if not self.enabled:
            return "█" * full + (part_char if has_partial else "") + "░" * empty

        out = []
        for idx in range(full):
            t = idx / max(1, width - 1)
            r, g, b = self._interp_rgb(t)
            out.append(f"\033[38;2;{r};{g};{b}m█")
        if has_partial:
            t = full / max(1, width - 1)
            r, g, b = self._interp_rgb(t)
            out.append(f"\033[38;2;{r};{g};{b}m{part_char}")
        if empty > 0:
            out.append(f"{self.TRACK}" + ("░" * empty))
        out.append(self.RESET)
        return "".join(out)

    @classmethod
    def _interp_rgb(cls, t: float) -> tuple[int, int, int]:
        t = max(0.0, min(1.0, t))
        if t <= 0.5:
            u = t * 2.0
            c0, c1 = cls.STOPS[0], cls.STOPS[1]
        else:
            u = (t - 0.5) * 2.0
            c0, c1 = cls.STOPS[1], cls.STOPS[2]
        return (
            int(c0[0] + (c1[0] - c0[0]) * u),
            int(c0[1] + (c1[1] - c0[1]) * u),
            int(c0[2] + (c1[2] - c0[2]) * u),
        )


def estimate_work_weight(raw_data: bytes) -> float:
    """Ước lượng độ phức tạp CPU mỗi byte dựa trên tỷ lệ nén nhanh zlib -1."""
    import zlib
    n = len(raw_data)
    if n == 0:
        return 1.0
    sample = raw_data if n <= 262144 else raw_data[:262144]
    c_len = len(zlib.compress(sample, 1))
    ratio = c_len / len(sample)
    if ratio >= 0.90:
        return 0.35
    if ratio < 0.25:
        return 1.0 + (0.25 - ratio) * 7.5
    return 1.0


class ProgressTracker:
    """
    Thanh tiến trình Cyberpunk + bộ ước lượng ETA bằng Bộ lọc Kalman 1D (1D Kalman Filter)
    kết hợp trọng số độ phức tạp entropy từng khối dữ liệu (workload-weighted progress):
      - Chuẩn hóa khối lượng CPU giữa .so, .dex, .ctex và dữ liệu khó nén.
      - Bộ lọc Kalman 1D lọc nhiễu tức thời và bám sát tốc độ thực tế để ETA chính xác cao.
    """

    SPINNER = ("⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠏")

    def __init__(
        self,
        total_entries: int,
        total_bytes: int,
        total_work: float | None = None,
        stream=None,
        force_color: bool | None = None,
    ):
        self.total_entries = max(1, total_entries)
        self.total_bytes = max(1, total_bytes)
        self.total_work = max(1.0, float(total_work) if total_work is not None else float(self.total_bytes))
        self.done_entries = 0
        self.done_bytes = 0
        self.done_work = 0.0
        self.start_time = time.monotonic()
        self._last_sample_t = self.start_time
        self._last_sample_work = 0.0
        # 1D Kalman Filter state for work-rate (work_units / sec)
        self._kf_rate: float | None = None
        self._kf_var: float = 1.0
        self._kf_q: float = 0.02
        self._kf_r: float = 0.35
        self._samples = 0
        self.stream = stream if stream is not None else sys.stderr
        self.theme = AnsiTheme(self.stream, force_color=force_color)
        self.is_tty = hasattr(self.stream, "isatty") and self.stream.isatty()
        self._last_print = 0.0
        self._tick = 0
        self._lock = threading.Lock()

    def _update_kalman_rate(self, now: float) -> float:
        dt = now - self._last_sample_t
        dwork = self.done_work - self._last_sample_work
        elapsed = max(0.001, now - self.start_time)
        avg_rate = self.done_work / elapsed
        if dt >= 0.15 and dwork > 0.0:
            inst_rate = dwork / dt
            self._samples += 1
            if self._kf_rate is None:
                self._kf_rate = inst_rate
                self._kf_var = 0.5
            else:
                p_pred = self._kf_var + self._kf_q
                k = p_pred / (p_pred + self._kf_r)
                self._kf_rate = self._kf_rate + k * (inst_rate - self._kf_rate)
                self._kf_var = (1.0 - k) * p_pred
            self._last_sample_t = now
            self._last_sample_work = self.done_work
        if self._kf_rate is None:
            return avg_rate
        blend = min(0.50, self._samples / 6.0)
        return blend * self._kf_rate + (1.0 - blend) * avg_rate

    def format_line(self, now: float | None = None) -> str:
        cur = time.monotonic() if now is None else now
        elapsed = max(0.001, cur - self.start_time)
        ratio = min(1.0, self.done_work / self.total_work)
        pct = ratio * 100.0
        bar = self.theme.gradient_bar(ratio, width=28)

        work_rate = self._update_kalman_rate(cur)
        raw_rate = self.done_bytes / elapsed
        if self.done_work <= 0.0 or work_rate <= 0.0:
            eta_str = "đang tính..."
        elif ratio >= 1.0:
            eta_str = "0s"
        else:
            rem_work = max(0.0, self.total_work - self.done_work)
            eta_sec = max(0, int(round(rem_work / work_rate)))
            eta_str = f"~{eta_sec}s"

        mb_s = raw_rate / (1024.0 * 1024.0)
        if ratio >= 1.0:
            icon = self.theme.c(AnsiTheme.GREEN, "✔", bold=True)
        else:
            spin = self.SPINNER[self._tick % len(self.SPINNER)]
            icon = self.theme.c(AnsiTheme.CYAN, spin, bold=True)

        pct_txt = self.theme.c(AnsiTheme.CYAN, f"{pct:5.1f}%", bold=True)
        cnt_txt = self.theme.c(AnsiTheme.PURPLE, f"({self.done_entries}/{self.total_entries} mục)")
        spd_txt = self.theme.c(AnsiTheme.WHITE, f"{mb_s:4.1f} MB/s")
        el_txt = self.theme.c(AnsiTheme.DIM, f"Đã chạy: {int(elapsed)}s")
        eta_txt = self.theme.c(AnsiTheme.PINK, f"Còn lại: {eta_str}", bold=True)
        sep = self.theme.c(AnsiTheme.DIM, "│")

        return f"{icon} {bar} {pct_txt} {cnt_txt} {sep} {spd_txt} {sep} {el_txt} {sep} {eta_txt}"

    def add_bytes(self, delta_bytes: int, weight: float = 1.0, entry_done: bool = False, force: bool = False) -> None:
        with self._lock:
            if entry_done:
                self.done_entries = min(self.total_entries, self.done_entries + 1)
            db = max(0, delta_bytes)
            self.done_bytes = min(self.total_bytes, self.done_bytes + db)
            self.done_work = min(self.total_work, self.done_work + float(db) * weight)
            self._tick += 1
            now = time.monotonic()
            finished = (self.done_entries >= self.total_entries and self.done_bytes >= self.total_bytes)
            if not force and not self.is_tty and (now - self._last_print < 0.5) and not finished:
                return
            self._last_print = now
            line = self.format_line(now)
            if self.is_tty:
                end = "\n" if finished else ""
                self.stream.write(f"\r\033[2K{line}{end}")
            else:
                self.stream.write(f"{line}\n")
            self.stream.flush()

    def update(self, entry_bytes: int, force: bool = False) -> None:
        self.add_bytes(max(1, entry_bytes), weight=1.0, entry_done=True, force=force)


def detect_hardware_profile() -> dict:
    """Đọc cấu hình CPU và RAM của hệ thống để tối ưu thông số nén cho --fullsucmanh."""
    cpu_cores = os.cpu_count() or 2
    ram_mb = 2048
    try:
        if os.path.isfile("/proc/meminfo"):
            with open("/proc/meminfo", "r", encoding="utf-8") as f:
                for line in f:
                    if line.startswith("MemTotal:"):
                        kb = int(line.split()[1])
                        ram_mb = max(256, kb // 1024)
                        break
        elif hasattr(os, "sysconf"):
            pages = os.sysconf("SC_PHYS_PAGES")
            page_sz = os.sysconf("SC_PAGE_SIZE")
            if pages > 0 and page_sz > 0:
                ram_mb = max(256, (pages * page_sz) // (1024 * 1024))
    except (OSError, ValueError):
        pass

    if cpu_cores >= 8 and ram_mb >= 8192:
        iterations = 60
    elif cpu_cores >= 4 and ram_mb >= 4096:
        iterations = 45
    elif ram_mb >= 2048:
        iterations = 30
    else:
        iterations = 20

    return {
        "cpu_cores": cpu_cores,
        "ram_mb": ram_mb,
        "mode": "ultra",
        "jobs": cpu_cores,
        "iterations": iterations,
    }


def get_zopfli_binary(work_dir: str) -> str | None:
    script_dir = os.path.dirname(os.path.abspath(__file__))
    # Kiểm tra xem tệp biên dịch sẵn có khớp phiên bản mới nhất không
    c_hash = hashlib.sha256(ZOPFLI_OPT_C.encode("utf-8")).hexdigest()[:12]
    cache_dir = os.path.join(os.environ.get("XDG_CACHE_HOME", os.path.expanduser("~/.cache")), "andress")
    cached_bin = os.path.join(cache_dir, f"andress-engine-{c_hash}")

    for candidate in (cached_bin, os.path.join(script_dir, "andress-engine")):
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate

    gcc = shutil.which("gcc")
    if not gcc:
        return None

    try:
        os.makedirs(cache_dir, exist_ok=True)
        target_dir = cache_dir
    except OSError:
        target_dir = work_dir

    bin_path = os.path.join(target_dir, f"andress-engine-{c_hash}")
    c_path = os.path.join(target_dir, "andress_engine.c")
    with open(c_path, "w", encoding="utf-8") as f:
        f.write(ZOPFLI_OPT_C)
    res = subprocess.run(
        [gcc, "-std=c11", "-O3", "-march=native", "-pthread", "-o", bin_path, c_path],
        capture_output=True, text=True,
    )
    if res.returncode == 0 and os.path.isfile(bin_path):
        return bin_path
    return None


def optimal_deflate(
    raw_bytes: bytes,
    zopfli_bin: str | None,
    iterations: int,
    work_dir: str,
    threads: int = 1,
    progress_cb=None,
) -> bytes:
    """Trả về luồng RFC 1951 Deflate nhỏ nhất (hỗ trợ đa luồng pthread và báo tiến độ theo khối)."""
    import zlib
    c_obj = zlib.compressobj(9, zlib.DEFLATED, -15)
    best = c_obj.compress(raw_bytes) + c_obj.flush()

    if zopfli_bin and len(raw_bytes) > 0:
        fd_in, p_in = tempfile.mkstemp(dir=work_dir, suffix=".raw")
        fd_out, p_out = tempfile.mkstemp(dir=work_dir, suffix=".def")
        os.close(fd_in)
        os.close(fd_out)
        reported_bytes = 0
        try:
            with open(p_in, "wb") as f:
                f.write(raw_bytes)
            report_flag = "1" if progress_cb is not None else "0"
            with subprocess.Popen(
                [zopfli_bin, p_in, p_out, str(iterations), str(max(1, threads)), report_flag],
                stderr=subprocess.PIPE,
                text=True,
            ) as proc:
                if proc.stderr is not None:
                    for line in proc.stderr:
                        line = line.strip()
                        if line.startswith("P ") and progress_cb is not None:
                            try:
                                b = int(line[2:])
                                reported_bytes += b
                                progress_cb(b)
                            except ValueError:
                                pass
                rc = proc.wait()
            if rc != 0:
                raise subprocess.CalledProcessError(rc, zopfli_bin)
            with open(p_out, "rb") as f:
                zopt = f.read()
            if len(zopt) < len(best) and zlib.decompress(zopt, -15) == raw_bytes:
                best = zopt
        finally:
            for p in (p_in, p_out):
                if os.path.exists(p):
                    os.remove(p)
        if progress_cb is not None and reported_bytes < len(raw_bytes):
            progress_cb(len(raw_bytes) - reported_bytes)
    elif progress_cb is not None and len(raw_bytes) > 0:
        progress_cb(len(raw_bytes))

    return best


def optimize_png_lossless(png_bytes: bytes, zopfli_bin: str | None, iterations: int, work_dir: str) -> bytes:
    """Nén lại khối IDAT của PNG không mất dữ liệu bằng Deflate tối ưu nếu nhỏ hơn."""
    import zlib
    if not png_bytes.startswith(b"\x89PNG\r\n\x1a\n"):
        return png_bytes
    pos = 8
    chunks_before = []
    idat_data = bytearray()
    chunks_after = []
    seen_idat = False
    while pos + 12 <= len(png_bytes):
        length = struct.unpack_from(">I", png_bytes, pos)[0]
        ctype = png_bytes[pos + 4 : pos + 8]
        if pos + 12 + length > len(png_bytes):
            return png_bytes
        cdata = png_bytes[pos + 8 : pos + 8 + length]
        if ctype == b"IDAT":
            seen_idat = True
            idat_data.extend(cdata)
        elif not seen_idat:
            chunks_before.append((ctype, cdata))
        else:
            chunks_after.append((ctype, cdata))
        pos += 12 + length
    if not idat_data:
        return png_bytes
    try:
        raw_scanlines = zlib.decompress(bytes(idat_data))
    except Exception:
        return png_bytes
    opt_def = optimal_deflate(raw_scanlines, zopfli_bin, iterations, work_dir)
    adler = zlib.adler32(raw_scanlines) & 0xFFFFFFFF
    new_idat = b"\x78\xda" + opt_def + struct.pack(">I", adler)

    out = bytearray(b"\x89PNG\r\n\x1a\n")
    for ct, cd in chunks_before:
        out.extend(struct.pack(">I", len(cd)) + ct + cd + struct.pack(">I", zlib.crc32(ct + cd) & 0xFFFFFFFF))
    out.extend(struct.pack(">I", len(new_idat)) + b"IDAT" + new_idat + struct.pack(">I", zlib.crc32(b"IDAT" + new_idat) & 0xFFFFFFFF))
    for ct, cd in chunks_after:
        out.extend(struct.pack(">I", len(cd)) + ct + cd + struct.pack(">I", zlib.crc32(ct + cd) & 0xFFFFFFFF))
    return bytes(out) if len(out) < len(png_bytes) else png_bytes


def generate_self_signed_cert():
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    subject = issuer = x509.Name([
        x509.NameAttribute(NameOID.COMMON_NAME, "andress"),
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, "Android Release"),
    ])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(issuer)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=3650 * 3))
        .sign(key, hashes.SHA256())
    )
    return key, cert


def build_v1_signatures(entries: list[tuple[str, bytes]], key, cert) -> list[tuple[str, bytes]]:
    """Tạo META-INF/MANIFEST.MF, CERT.SF và CERT.RSA (PKCS#7)."""
    mf_lines = ["Manifest-Version: 1.0", "Created-By: andress", ""]
    sf_entries = []
    for name, data in entries:
        if name.startswith("META-INF/"):
            continue
        digest_b64 = base64.b64encode(hashlib.sha256(data).digest()).decode("ascii")
        block = f"Name: {name}\r\nSHA-256-Digest: {digest_b64}\r\n\r\n"
        mf_lines.append(block.rstrip("\r\n"))
        mf_lines.append("")
        sf_block = f"Name: {name}\r\nSHA-256-Digest: {base64.b64encode(hashlib.sha256(block.encode('utf-8')).digest()).decode('ascii')}\r\n\r\n"
        sf_entries.append(sf_block)

    manifest_bytes = "\r\n".join(mf_lines).encode("utf-8")
    mf_sha256 = base64.b64encode(hashlib.sha256(manifest_bytes).digest()).decode("ascii")
    sf_header = (
        "Signature-Version: 1.0\r\n"
        "Created-By: andress\r\n"
        f"SHA-256-Digest-Manifest: {mf_sha256}\r\n\r\n"
    )
    sf_bytes = (sf_header + "".join(sf_entries)).encode("utf-8")

    p7_bytes = (
        pkcs7.PKCS7SignatureBuilder()
        .set_data(sf_bytes)
        .add_signer(cert, key, hashes.SHA256())
        .sign(serialization.Encoding.DER, [pkcs7.PKCS7Options.DetachedSignature, pkcs7.PKCS7Options.Binary])
    )
    return [
        ("META-INF/MANIFEST.MF", manifest_bytes),
        ("META-INF/CERT.SF", sf_bytes),
        ("META-INF/CERT.RSA", p7_bytes),
    ]


def write_zip_aligned(entries: list[tuple[str, bytes, int, bytes]], out_path: str):
    """Ghi tệp tin ZIP kèm zipalign (4-byte cho STORED, 4096-byte cho .so STORED)."""
    import zlib
    cd_records = []
    offset = 0
    with open(out_path, "wb") as f:
        for name, raw_data, method, payload in entries:
            fname_b = name.encode("utf-8")
            crc = zlib.crc32(raw_data) & 0xFFFFFFFF
            u_size = len(raw_data)
            c_size = len(payload) if method == 8 else u_size

            extra = b""
            if method == 0:
                align = 4096 if name.endswith(".so") else 4
                lfh_base_len = 30 + len(fname_b)
                rem = (offset + lfh_base_len) % align
                if rem != 0:
                    extra = b"\x00" * (align - rem)

            lfh = struct.pack(
                "<IHHHHHIIIHH",
                0x04034B50, 20, 0x0800, method, 0, 0, crc, c_size, u_size, len(fname_b), len(extra),
            )
            f.write(lfh)
            f.write(fname_b)
            f.write(extra)
            f.write(payload if method == 8 else raw_data)

            cd_rec = struct.pack(
                "<IHHHHHHIIIHHHHHII",
                0x02014B50, 20, 20, 0x0800, method, 0, 0, crc, c_size, u_size,
                len(fname_b), 0, 0, 0, 0, 0, offset,
            ) + fname_b
            cd_records.append(cd_rec)
            offset += len(lfh) + len(fname_b) + len(extra) + c_size

        cd_offset = offset
        cd_data = b"".join(cd_records)
        f.write(cd_data)
        eocd = struct.pack(
            "<IHHHHIIH", 0x06054B50, 0, 0, len(entries), len(entries), len(cd_data), cd_offset, 0,
        )
        f.write(eocd)


def lp32(data: bytes) -> bytes:
    return struct.pack("<I", len(data)) + data


def sign_apk_v2_inplace(apk_path: str, key, cert):
    """Chèn khối APK Signature Scheme v2 trước Central Directory."""
    with open(apk_path, "rb") as f:
        data = f.read()

    eocd_off = data.rfind(b"PK\x05\x06")
    if eocd_off < 0:
        raise ValueError("Không tìm thấy EOCD trong tệp tin ZIP/APK.")
    cd_off = struct.unpack_from("<I", data, eocd_off + 16)[0]
    sec1, sec2, sec3 = data[:cd_off], data[cd_off:eocd_off], data[eocd_off:]

    chunks = []
    for sec in (sec1, sec2, sec3):
        for i in range(0, len(sec), 1048576):
            c = sec[i : i + 1048576]
            chunks.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(c)) + c).digest())
    root_digest = hashlib.sha256(b"\x5a" + struct.pack("<I", len(chunks)) + b"".join(chunks)).digest()

    alg_id = 0x0103
    digests_bytes = lp32(lp32(struct.pack("<I", alg_id) + lp32(root_digest)))
    certs_bytes = lp32(lp32(cert.public_bytes(serialization.Encoding.DER)))
    signed_data = digests_bytes + certs_bytes + lp32(b"")

    sig = key.sign(signed_data, padding.PKCS1v15(), hashes.SHA256())
    sigs_bytes = lp32(lp32(struct.pack("<I", alg_id) + lp32(sig)))
    pub_der = key.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    v2_block_val = lp32(lp32(lp32(signed_data) + sigs_bytes + lp32(pub_der)))

    pair = struct.pack("<QI", 4 + len(v2_block_val), 0x7109871A) + v2_block_val
    raw_block_len = 8 + len(pair) + 8 + 16
    rem = (cd_off + raw_block_len) % 4096
    pad_pair = b""
    if rem != 0:
        pad_needed = 4096 - rem
        if pad_needed >= 12:
            pad_pair = struct.pack("<QI", pad_needed - 8, 0x42726577) + (b"\x00" * (pad_needed - 12))

    pairs = pair + pad_pair
    block_size_val = len(pairs) + 8 + 16
    sig_block = struct.pack("<Q", block_size_val) + pairs + struct.pack("<Q", block_size_val) + b"APK Sig Block 42"

    new_eocd = bytearray(sec3)
    struct.pack_into("<I", new_eocd, 16, cd_off + len(sig_block))

    with open(apk_path, "wb") as f:
        f.write(sec1)
        f.write(sig_block)
        f.write(sec2)
        f.write(bytes(new_eocd))


def validate_inputs(
    input_apk: str,
    output_apk: str,
    iterations: int,
    jobs: int,
    key_path: str | None,
    cert_path: str | None,
) -> None:
    """Kiểm tra toàn bộ tham số đầu vào; báo lỗi rõ nguyên nhân và cách khắc phục."""
    if not os.path.exists(input_apk):
        raise FileNotFoundError(
            f"Lỗi: Không tìm thấy tệp tin đầu vào '{input_apk}'. "
            f"Cách sửa: Kiểm tra lại đường dẫn tệp tin .apk hoặc thư mục hiện tại."
        )
    if os.path.isdir(input_apk):
        raise IsADirectoryError(
            f"Lỗi: '{input_apk}' là một thư mục, không phải tệp tin .apk. "
            f"Cách sửa: Truyền đường dẫn trực tiếp tới tệp tin .apk (ví dụ: app.apk)."
        )
    if not zipfile.is_zipfile(input_apk):
        raise zipfile.BadZipFile(
            f"Lỗi: '{input_apk}' không phải định dạng ZIP/APK hợp lệ hoặc tệp tin đã bị hỏng. "
            f"Cách sửa: Kiểm tra lại tệp tin gốc hoặc giải nén thử trước bằng 'unzip -t {input_apk}'."
        )
    if iterations < 1:
        raise ValueError(
            f"Lỗi: Giá trị --iterations ({iterations}) phải >= 1. "
            f"Cách sửa: Dùng số nguyên dương, ví dụ '-i 15' hoặc '--fullsucmanh'."
        )
    if jobs < 1:
        raise ValueError(
            f"Lỗi: Giá trị --jobs ({jobs}) phải >= 1. "
            f"Cách sửa: Dùng số nguyên dương, ví dụ '-j 4'."
        )
    if (key_path is None) != (cert_path is None):
        raise ValueError(
            "Lỗi: Phải truyền đồng thời cả --key và --cert khi dùng chữ ký riêng. "
            "Cách sửa: Cung cấp đủ '--key <PEM> --cert <PEM>' hoặc bỏ cả hai để tự tạo khóa RSA-2048."
        )
    if key_path and not os.path.isfile(key_path):
        raise FileNotFoundError(
            f"Lỗi: Không tìm thấy tệp tin khóa riêng '{key_path}'. "
            f"Cách sửa: Kiểm tra lại đường dẫn truyền vào cờ --key."
        )
    if cert_path and not os.path.isfile(cert_path):
        raise FileNotFoundError(
            f"Lỗi: Không tìm thấy tệp tin chứng chỉ '{cert_path}'. "
            f"Cách sửa: Kiểm tra lại đường dẫn truyền vào cờ --cert."
        )
    out_dir = os.path.dirname(os.path.abspath(output_apk))
    if not os.path.isdir(out_dir):
        raise FileNotFoundError(
            f"Lỗi: Thư mục đích '{out_dir}' không tồn tại. "
            f"Cách sửa: Tạo thư mục trước bằng 'mkdir -p {out_dir}' rồi chạy lại."
        )
    if not os.access(out_dir, os.W_OK):
        raise PermissionError(
            f"Lỗi: Không có quyền ghi vào thư mục '{out_dir}'. "
            f"Cách sửa: Chọn đường dẫn khác qua cờ '-o <PATH>' hoặc cấp quyền ghi cho thư mục."
        )


def compress_apk(
    input_apk: str,
    output_apk: str | None = None,
    mode: str = "safe",
    iterations: int = 15,
    jobs: int | None = None,
    key_path: str | None = None,
    cert_path: str | None = None,
    full_power: bool = False,
) -> dict:
    t0 = time.time()
    target_out = output_apk if output_apk else input_apk
    ui = AnsiTheme(sys.stdout)

    if full_power:
        hw = detect_hardware_profile()
        mode = hw["mode"]
        iterations = hw["iterations"]
        jobs = hw["jobs"]
        print(
            f"{ui.c(AnsiTheme.PINK, '[*]', bold=True)} Chế độ {ui.c(AnsiTheme.CYAN, '--fullsucmanh', bold=True)}: "
            f"Phát hiện {hw['cpu_cores']} CPU, {hw['ram_mb']} MB RAM -> Tự động cấu hình (--mode {mode}, -i {iterations}, -j {jobs})"
        )
    elif jobs is None:
        jobs = os.cpu_count() or 2

    validate_inputs(input_apk, target_out, iterations, jobs, key_path, cert_path)

    work_dir = tempfile.mkdtemp(prefix="andress_")
    out_dir = os.path.dirname(os.path.abspath(target_out))
    fd_tmp, tmp_apk = tempfile.mkstemp(dir=out_dir, prefix=".andress_tmp_", suffix=".apk")
    os.close(fd_tmp)

    try:
        zopfli_bin = get_zopfli_binary(work_dir)
        engine_desc = (
            f"andress-engine (C11 pthread Optimal DP Deflate, iter={iterations})"
            if zopfli_bin
            else "zlib -9 (dự phòng khi thiếu gcc)"
        )
        print(f"{ui.c(AnsiTheme.CYAN, '[*]', bold=True)} {ui.c(AnsiTheme.PURPLE, 'andress', bold=True)} v{__version__} │ Engine: {ui.c(AnsiTheme.WHITE, engine_desc)}")
        print(f"{ui.c(AnsiTheme.CYAN, '[*]', bold=True)} Chế độ: {ui.c(AnsiTheme.PINK, mode.upper(), bold=True)} │ Luồng: {jobs} │ Đầu ra: {ui.c(AnsiTheme.CYAN, target_out)}")

        raw_entries = []
        with zipfile.ZipFile(input_apk, "r") as zin:
            for info in zin.infolist():
                if info.filename.startswith("META-INF/") and any(
                    info.filename.endswith(ext) for ext in (".SF", ".RSA", ".DSA", ".EC", "MANIFEST.MF")
                ):
                    continue
                if info.is_dir():
                    continue
                raw_entries.append((info.filename, zin.read(info.filename), info.compress_type))

        def is_compressible(name: str, orig_method: int) -> bool:
            if name == "resources.arsc":
                return False
            if name.lower().endswith(".png") and orig_method == 0:
                return False
            if orig_method == 8:
                return True
            if mode == "ultra" and orig_method == 0:
                return not name.lower().endswith((".webp", ".jpg", ".jpeg", ".png", ".ogg", ".mp3", ".mp4", ".aac"))
            return False

        # Chỉ tính dung lượng các mục thực sự cần nén và gắn trọng số entropy để ETA chính xác cao
        compressible_flags = [is_compressible(n, m) and len(d) > 0 for n, d, m in raw_entries]
        entry_weights = [
            estimate_work_weight(raw_entries[i][1]) if compressible_flags[i] else 1.0
            for i in range(len(raw_entries))
        ]
        total_work_bytes = sum(len(raw_entries[i][1]) for i, c in enumerate(compressible_flags) if c)
        total_work_units = sum(len(raw_entries[i][1]) * entry_weights[i] for i, c in enumerate(compressible_flags) if c)
        total_work_entries = sum(1 for c in compressible_flags if c)
        tracker = ProgressTracker(max(1, total_work_entries), max(1, total_work_bytes), total_work=max(1.0, total_work_units))

        # Sắp xếp: tệp lớn (>= 2 MB) chạy đa luồng nội bộ (pthread) tuần tự để tối đa hóa tất cả CPU;
        # tệp nhỏ chạy song song qua ThreadPoolExecutor.
        large_indices = [i for i, (n, d, _) in enumerate(raw_entries) if compressible_flags[i] and len(d) >= 2 * 1024 * 1024]
        small_indices = [i for i in range(len(raw_entries)) if i not in set(large_indices)]

        processed = [None] * len(raw_entries)

        def run_entry(idx: int, inner_threads: int) -> tuple:
            name, raw_data, orig_method = raw_entries[idx]
            if name == "resources.arsc":
                return (name, raw_data, 0, raw_data)
            if name.lower().endswith(".png") and orig_method == 0:
                opt_png = optimize_png_lossless(raw_data, zopfli_bin, iterations, work_dir)
                return (name, opt_png, 0, opt_png)
            if compressible_flags[idx]:
                w = entry_weights[idx]
                comp = optimal_deflate(
                    raw_data,
                    zopfli_bin,
                    iterations,
                    work_dir,
                    threads=inner_threads,
                    progress_cb=lambda b, w=w: tracker.add_bytes(b, weight=w, entry_done=False),
                )
                tracker.add_bytes(0, entry_done=True, force=(total_work_entries <= 5))
                if len(comp) < len(raw_data):
                    return (name, raw_data, 8, comp)
            return (name, raw_data, 0, raw_data)

        for idx in large_indices:
            processed[idx] = run_entry(idx, jobs)

        with ThreadPoolExecutor(max_workers=jobs) as ex:
            futs = {ex.submit(run_entry, idx, 1): idx for idx in small_indices}
            for fut in as_completed(futs):
                processed[futs[fut]] = fut.result()

        if key_path and cert_path:
            try:
                with open(key_path, "rb") as f:
                    key = serialization.load_pem_private_key(f.read(), password=None)
            except Exception as exc:
                raise ValueError(
                    f"Lỗi: Không thể đọc khóa riêng PEM từ '{key_path}' ({exc}). "
                    f"Cách sửa: Đảm bảo tệp tin đúng định dạng PEM không đặt mật khẩu."
                ) from exc
            try:
                with open(cert_path, "rb") as f:
                    cert = x509.load_pem_x509_certificate(f.read())
            except Exception as exc:
                raise ValueError(
                    f"Lỗi: Không thể đọc chứng chỉ X.509 PEM từ '{cert_path}' ({exc}). "
                    f"Cách sửa: Đảm bảo tệp tin đúng định dạng chứng chỉ PEM hợp lệ."
                ) from exc
        else:
            key, cert = generate_self_signed_cert()

        v1_files = build_v1_signatures([(n, d) for n, d, _, _ in processed], key, cert)
        for v1_name, v1_data in v1_files:
            comp = optimal_deflate(v1_data, zopfli_bin, iterations, work_dir)
            if len(comp) < len(v1_data):
                processed.append((v1_name, v1_data, 8, comp))
            else:
                processed.append((v1_name, v1_data, 0, v1_data))

        write_zip_aligned(processed, tmp_apk)
        sign_apk_v2_inplace(tmp_apk, key, cert)

        orig_sz = os.path.getsize(input_apk)
        new_sz = os.path.getsize(tmp_apk)
        os.replace(tmp_apk, target_out)

        saved = orig_sz - new_sz
        pct = (saved / orig_sz * 100.0) if orig_sz else 0.0
        dt = time.time() - t0
        print(f"{ui.c(AnsiTheme.GREEN, '[+]', bold=True)} {ui.c(AnsiTheme.GREEN, f'Hoàn tất sau {dt:.2f}s!', bold=True)}")
        print(f"    Gốc     : {orig_sz:>12,} bytes")
        print(f"    Sau nén : {ui.c(AnsiTheme.CYAN, f'{new_sz:>12,}', bold=True)} bytes ({ui.c(AnsiTheme.GREEN, f'giảm {saved:,} bytes / {pct:.2f}%', bold=True)})")
        return {"original_size": orig_sz, "compressed_size": new_sz, "saved_bytes": saved, "percent": pct}
    except Exception:
        if os.path.exists(tmp_apk):
            os.remove(tmp_apk)
        raise
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


class ViArgumentParser(argparse.ArgumentParser):
    def format_help(self):
        text = super().format_help()
        ui = AnsiTheme(sys.stdout)
        if not ui.enabled:
            return text
        text = text.replace("usage:", ui.c(AnsiTheme.PINK, "usage:", bold=True), 1)
        text = text.replace("positional arguments:", ui.c(AnsiTheme.CYAN, "positional arguments:", bold=True), 1)
        text = text.replace("options:", ui.c(AnsiTheme.CYAN, "options:", bold=True), 1)
        text = text.replace("Ví dụ sử dụng:", ui.c(AnsiTheme.PURPLE, "Ví dụ sử dụng:", bold=True), 1)
        return text

    def error(self, message):
        self.print_usage(sys.stderr)
        ui = AnsiTheme(sys.stderr)
        sys.stderr.write(
            f"{ui.c(AnsiTheme.PINK, 'Lỗi tham số dòng lệnh:', bold=True)} {message}\n"
            f"{ui.c(AnsiTheme.CYAN, 'Cách sửa:', bold=True)} Chạy '{self.prog} --help' để xem cú pháp và các lệnh mẫu.\n"
        )
        sys.exit(2)


def build_parser() -> argparse.ArgumentParser:
    examples = (
        "Ví dụ sử dụng:\n"
        "  andress app.apk\n"
        "      Nén và ghi đè trực tiếp tệp tin app.apk (chế độ safe mặc định).\n\n"
        "  andress app.apk -o app-compressed.apk\n"
        "      Nén app.apk và lưu sang tệp tin mới app-compressed.apk.\n\n"
        "  andress app.apk --fullsucmanh\n"
        "      Tự động đo CPU/RAM của máy để chạy mức nén tỷ lệ cao nhất và ghi đè app.apk.\n\n"
        "  andress app.apk -o app-ultra.apk --mode ultra -i 30 -j 4\n"
        "      Tùy chỉnh chế độ ultra, 30 vòng lặp Zopfli DP và 4 luồng song song.\n\n"
        "  andress app.apk --key release.key.pem --cert release.cert.pem\n"
        "      Nén và ký lại tệp tin APK bằng cặp khóa/chứng chỉ PEM riêng."
    )
    p = ViArgumentParser(
        prog="andress",
        description="andress — Công cụ nén tệp tin Android APK với tỷ lệ nén cao nhất (Zopfli-grade Deflate + zipalign + APK v1/v2).",
        epilog=examples,
        formatter_class=argparse.RawDescriptionHelpFormatter,
        add_help=False,
    )
    p.add_argument("input_apk", help="Đường dẫn tệp tin .apk đầu vào (mặc định sẽ ghi đè lên chính tệp tin này)")
    p.add_argument("-o", "--output", dest="output_apk", default=None, help="Đường dẫn tệp tin .apk đầu ra nếu muốn đổi tên thay vì ghi đè")
    p.add_argument("--mode", choices=["safe", "ultra"], default="safe",
                   help="safe: nén lại các mục Deflate sẵn có; ultra: nén thêm các tài nguyên STORED nén được")
    p.add_argument("--fullsucmanh", action="store_true",
                   help="Tự động dựa vào cấu hình CPU/RAM của máy để chạy lệnh nén có tỷ lệ nén cao nhất")
    p.add_argument("-i", "--iterations", type=int, default=15, help="Số vòng lặp tối ưu Zopfli DP (mặc định: 15)")
    p.add_argument("-j", "--jobs", type=int, default=None, help="Số luồng xử lý song song (mặc định: số CPU của máy)")
    p.add_argument("--key", help="Đường dẫn tệp tin khóa riêng RSA (<PEM>) để ký APK")
    p.add_argument("--cert", help="Đường dẫn tệp tin chứng chỉ X.509 (<PEM>) để ký APK")
    p.add_argument("-h", "--help", action="help", help="Hiển thị hướng dẫn sử dụng và các lệnh mẫu rồi thoát")
    p.add_argument("-v", "--version", action="version", version=f"%(prog)s {__version__}", help="Hiển thị phiên bản công cụ rồi thoát")
    return p


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        compress_apk(
            input_apk=args.input_apk,
            output_apk=args.output_apk,
            mode=args.mode,
            iterations=args.iterations,
            jobs=args.jobs,
            key_path=args.key,
            cert_path=args.cert,
            full_power=args.fullsucmanh,
        )
        return 0
    except Exception as exc:
        ui = AnsiTheme(sys.stderr)
        msg = str(exc)
        if ui.enabled:
            msg = msg.replace("Lỗi:", ui.c(AnsiTheme.PINK, "Lỗi:", bold=True), 1)
            msg = msg.replace("Cách sửa:", ui.c(AnsiTheme.CYAN, "Cách sửa:", bold=True), 1)
        print(msg, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
