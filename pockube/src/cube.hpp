#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rubik {

// 18 Half-Turn Metric (HTM) moves
enum class Move : uint8_t {
    U = 0, Up, U2,
    D, Dp, D2,
    R, Rp, R2,
    L, Lp, L2,
    F, Fp, F2,
    B, Bp, B2,
    Count
};

enum class Face : uint8_t {
    U = 0, D = 1, R = 2, L = 3, F = 4, B = 5
};

inline Face moveFace(Move m) {
    return static_cast<Face>(static_cast<uint8_t>(m) / 3);
}

inline int moveQuarterTurns(Move m) {
    int rem = static_cast<int>(m) % 3;
    return rem == 0 ? 1 : (rem == 1 ? 3 : 2);
}

inline Move inverseMove(Move m) {
    int base = (static_cast<int>(m) / 3) * 3;
    int rem = static_cast<int>(m) % 3;
    if (rem == 0) return static_cast<Move>(base + 1);
    if (rem == 1) return static_cast<Move>(base + 0);
    return m;
}

std::string_view moveToString(Move m);
std::optional<Move> parseMove(std::string_view sv);

// 8 corners:
// 0: URF (+x,+y,+z), 1: UFL (-x,+y,+z), 2: ULB (-x,+y,-z), 3: UBR (+x,+y,-z)
// 4: DFR (+x,-y,+z), 5: DLF (-x,-y,+z), 6: DBL (-x,-y,-z), 7: DRB (+x,-y,-z)
struct CubeState {
    std::array<uint8_t, 8> perm{0, 1, 2, 3, 4, 5, 6, 7};
    std::array<uint8_t, 8> orient{0, 0, 0, 0, 0, 0, 0, 0};

    CubeState() = default;
    bool isValid() const;
    bool isSolved() const;
    void applyMove(Move m);
    void applyMoves(std::span<const Move> moves);
    void applyQuarterTurn(Face f, bool cw);

    int encodeOrient() const;
    int encodePerm() const;
    static CubeState decodeOrient(int code);
    static CubeState decodePerm(int code);
};

std::vector<Move> generateScramble(int length = 14);

} // namespace rubik
