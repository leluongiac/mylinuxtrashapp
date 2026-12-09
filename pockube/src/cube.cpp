#include "cube.hpp"
#include <algorithm>
#include <random>

namespace rubik {

namespace {
constexpr std::array<std::string_view, 18> kMoveNames = {
    "U", "U'", "U2",
    "D", "D'", "D2",
    "R", "R'", "R2",
    "L", "L'", "L2",
    "F", "F'", "F2",
    "B", "B'", "B2"
};
} // namespace

std::string_view moveToString(Move m) {
    const auto idx = static_cast<size_t>(m);
    if (idx >= kMoveNames.size()) return "?";
    return kMoveNames.at(idx);
}

std::optional<Move> parseMove(std::string_view sv) {
    for (size_t i = 0; i < kMoveNames.size(); ++i) {
        if (kMoveNames.at(i) == sv) {
            return static_cast<Move>(i);
        }
    }
    return std::nullopt;
}

bool CubeState::isValid() const {
    std::array<bool, 8> seen{};
    int orientSum = 0;
    for (size_t i = 0; i < 8; ++i) {
        const uint8_t p = perm.at(i);
        const uint8_t o = orient.at(i);
        if (p >= 8 || o >= 3 || seen.at(p)) return false;
        seen.at(p) = true;
        orientSum += o;
    }
    return (orientSum % 3) == 0;
}

bool CubeState::isSolved() const {
    for (size_t i = 0; i < 8; ++i) {
        if (perm.at(i) != i || orient.at(i) != 0) return false;
    }
    return true;
}

void CubeState::applyQuarterTurn(Face f, bool cw) {
    static constexpr std::array<std::array<size_t, 4>, 6> cycles = {{
        {{0, 1, 2, 3}}, // U
        {{4, 7, 6, 5}}, // D
        {{0, 3, 7, 4}}, // R
        {{1, 5, 6, 2}}, // L
        {{0, 4, 5, 1}}, // F
        {{2, 6, 7, 3}}  // B
    }};

    static constexpr std::array<std::array<int, 4>, 6> twist = {{
        {{0, 0, 0, 0}}, // U
        {{0, 0, 0, 0}}, // D
        {{1, 2, 1, 2}}, // R
        {{2, 1, 2, 1}}, // L
        {{2, 1, 2, 1}}, // F
        {{2, 1, 2, 1}}  // B
    }};

    const auto fi = static_cast<size_t>(f);
    const auto& c = cycles.at(fi);
    const auto& t = twist.at(fi);

    const auto oldPerm = perm;
    const auto oldOrient = orient;

    if (cw) {
        for (size_t i = 0; i < 4; ++i) {
            const size_t src = c.at(i);
            const size_t dst = c.at((i + 1) % 4);
            perm.at(dst) = oldPerm.at(src);
            orient.at(dst) = static_cast<uint8_t>((oldOrient.at(src) + t.at(i)) % 3);
        }
    } else {
        for (size_t i = 0; i < 4; ++i) {
            const size_t src = c.at((i + 1) % 4);
            const size_t dst = c.at(i);
            perm.at(dst) = oldPerm.at(src);
            orient.at(dst) = static_cast<uint8_t>((oldOrient.at(src) + (3 - t.at(i)) % 3) % 3);
        }
    }
}

void CubeState::applyMove(Move m) {
    const Face f = moveFace(m);
    const int turns = moveQuarterTurns(m);
    if (turns == 1) {
        applyQuarterTurn(f, true);
    } else if (turns == 3) {
        applyQuarterTurn(f, false);
    } else {
        applyQuarterTurn(f, true);
        applyQuarterTurn(f, true);
    }
}

void CubeState::applyMoves(std::span<const Move> moves) {
    for (const Move m : moves) {
        applyMove(m);
    }
}

int CubeState::encodeOrient() const {
    int code = 0;
    for (size_t i = 0; i < 7; ++i) {
        code = code * 3 + orient.at(i);
    }
    return code;
}

CubeState CubeState::decodeOrient(int code) {
    CubeState s;
    int clamped = std::clamp(code, 0, 2186);
    int sum = 0;
    for (int i = 6; i >= 0; --i) {
        const auto idx = static_cast<size_t>(i);
        s.orient.at(idx) = static_cast<uint8_t>(clamped % 3);
        sum += s.orient.at(idx);
        clamped /= 3;
    }
    s.orient.at(7) = static_cast<uint8_t>((3 - (sum % 3)) % 3);
    return s;
}

int CubeState::encodePerm() const {
    static constexpr std::array<int, 8> fact = {5040, 720, 120, 24, 6, 2, 1, 1};
    int code = 0;
    for (size_t i = 0; i < 7; ++i) {
        int smaller = 0;
        for (size_t j = i + 1; j < 8; ++j) {
            if (perm.at(j) < perm.at(i)) ++smaller;
        }
        code += smaller * fact.at(i);
    }
    return code;
}

CubeState CubeState::decodePerm(int code) {
    static constexpr std::array<int, 8> fact = {5040, 720, 120, 24, 6, 2, 1, 1};
    std::array<uint8_t, 8> avail = {0, 1, 2, 3, 4, 5, 6, 7};
    CubeState s;
    int clamped = std::clamp(code, 0, 40319);
    for (size_t i = 0; i < 7; ++i) {
        const size_t idx = static_cast<size_t>(clamped / fact.at(i));
        clamped %= fact.at(i);
        s.perm.at(i) = avail.at(idx);
        for (size_t j = idx; j < 7 - i; ++j) {
            avail.at(j) = avail.at(j + 1);
        }
    }
    s.perm.at(7) = avail.at(0);
    return s;
}

std::vector<Move> generateScramble(int length) {
    if (length <= 0) return {};

    static std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> faceDist(0, 5);
    std::uniform_int_distribution<int> turnDist(0, 2);

    std::vector<Move> moves;
    moves.reserve(static_cast<size_t>(length));

    int prevFace = -1;
    int prevPrevFace = -1;
    for (int i = 0; i < length; ++i) {
        int f = 0;
        do {
            f = faceDist(rng);
        } while (f == prevFace || (f == prevPrevFace && (f / 2) == (prevFace / 2)));
        prevPrevFace = prevFace;
        prevFace = f;
        const int t = turnDist(rng);
        moves.push_back(static_cast<Move>(f * 3 + t));
    }
    return moves;
}

} // namespace rubik
