#include "solver.hpp"
#include <algorithm>
#include <queue>

namespace rubik {

Solver::Solver()
    : orientMove_(static_cast<size_t>(kNumOrient) * kNumMoves, 0),
      permMove_(static_cast<size_t>(kNumPerm) * kNumMoves, 0) {
    for (int o = 0; o < kNumOrient; ++o) {
        const CubeState base = CubeState::decodeOrient(o);
        for (int m = 0; m < kNumMoves; ++m) {
            CubeState next = base;
            next.applyMove(static_cast<Move>(m));
            orientMove_.at(static_cast<size_t>(o) * kNumMoves + static_cast<size_t>(m)) =
                static_cast<uint16_t>(next.encodeOrient());
        }
    }

    for (int p = 0; p < kNumPerm; ++p) {
        const CubeState base = CubeState::decodePerm(p);
        for (int m = 0; m < kNumMoves; ++m) {
            CubeState next = base;
            next.applyMove(static_cast<Move>(m));
            permMove_.at(static_cast<size_t>(p) * kNumMoves + static_cast<size_t>(m)) =
                static_cast<uint16_t>(next.encodePerm());
        }
    }

    orientDist_.fill(255);
    {
        std::queue<int> q;
        orientDist_.at(0) = 0;
        q.push(0);
        while (!q.empty()) {
            const int cur = q.front();
            q.pop();
            const uint8_t d = orientDist_.at(static_cast<size_t>(cur));
            for (int m = 0; m < kNumMoves; ++m) {
                const int nxt = orientMove_.at(static_cast<size_t>(cur) * kNumMoves + static_cast<size_t>(m));
                if (orientDist_.at(static_cast<size_t>(nxt)) == 255) {
                    orientDist_.at(static_cast<size_t>(nxt)) = static_cast<uint8_t>(d + 1);
                    q.push(nxt);
                }
            }
        }
    }

    permDist_.fill(255);
    {
        std::queue<int> q;
        permDist_.at(0) = 0;
        q.push(0);
        while (!q.empty()) {
            const int cur = q.front();
            q.pop();
            const uint8_t d = permDist_.at(static_cast<size_t>(cur));
            for (int m = 0; m < kNumMoves; ++m) {
                const int nxt = permMove_.at(static_cast<size_t>(cur) * kNumMoves + static_cast<size_t>(m));
                if (permDist_.at(static_cast<size_t>(nxt)) == 255) {
                    permDist_.at(static_cast<size_t>(nxt)) = static_cast<uint8_t>(d + 1);
                    q.push(nxt);
                }
            }
        }
    }
}

bool Solver::dfs(int o, int p, int g, int bound, int prevFace, std::vector<Move>& path) const {
    const int h = std::max<int>(
        orientDist_.at(static_cast<size_t>(o)),
        permDist_.at(static_cast<size_t>(p))
    );
    if (g + h > bound) return false;
    if (o == 0 && p == 0) return true;

    for (int m = 0; m < kNumMoves; ++m) {
        const int face = m / 3;
        if (face == prevFace) continue;
        if ((prevFace == 1 && face == 0) ||
            (prevFace == 3 && face == 2) ||
            (prevFace == 5 && face == 4)) {
            continue;
        }

        const int no = orientMove_.at(static_cast<size_t>(o) * kNumMoves + static_cast<size_t>(m));
        const int np = permMove_.at(static_cast<size_t>(p) * kNumMoves + static_cast<size_t>(m));
        path.push_back(static_cast<Move>(m));
        if (dfs(no, np, g + 1, bound, face, path)) {
            return true;
        }
        path.pop_back();
    }
    return false;
}

std::vector<Move> Solver::solve(const CubeState& state) const {
    if (!state.isValid() || state.isSolved()) return {};

    const int o = state.encodeOrient();
    const int p = state.encodePerm();
    int bound = std::max<int>(
        orientDist_.at(static_cast<size_t>(o)),
        permDist_.at(static_cast<size_t>(p))
    );

    std::vector<Move> path;
    while (bound <= 20) {
        path.clear();
        if (dfs(o, p, 0, bound, -1, path)) {
            return path;
        }
        ++bound;
    }
    return {};
}

} // namespace rubik
