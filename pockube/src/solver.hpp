#pragma once

#include "cube.hpp"
#include <array>
#include <vector>

namespace rubik {

class Solver {
public:
    Solver();
    std::vector<Move> solve(const CubeState& state) const;

private:
    static constexpr int kNumOrient = 2187;
    static constexpr int kNumPerm = 40320;
    static constexpr int kNumMoves = 18;

    std::array<uint8_t, kNumOrient> orientDist_{};
    std::array<uint8_t, kNumPerm> permDist_{};

    std::vector<uint16_t> orientMove_{};
    std::vector<uint16_t> permMove_{};

    bool dfs(int o, int p, int g, int bound, int prevFace, std::vector<Move>& path) const;
};

} // namespace rubik
