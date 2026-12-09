#include "cube.hpp"
#include "math3d.hpp"
#include "solver.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

#define TEST_ASSERT(cond)                                                     \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "TEST FAILED: " << #cond << " at " << __FILE__       \
                      << ":" << __LINE__ << "\n";                             \
            std::abort();                                                     \
        }                                                                     \
    } while (false)

namespace {

rubik::math::Mat4 rotForMove(rubik::Move mv) {
    using namespace rubik;
    const Face f = moveFace(mv);
    const int rem = static_cast<int>(mv) % 3;
    const float halfPi = math::radians(90.0f);
    const float angle = (rem == 0) ? -halfPi : (rem == 1 ? +halfPi : -2.0f * halfPi);

    math::Vec3 normal{0.f, 1.f, 0.f};
    if (f == Face::U) normal = { 0.f,  1.f,  0.f};
    else if (f == Face::D) normal = { 0.f, -1.f,  0.f};
    else if (f == Face::R) normal = { 1.f,  0.f,  0.f};
    else if (f == Face::L) normal = {-1.f,  0.f,  0.f};
    else if (f == Face::F) normal = { 0.f,  0.f,  1.f};
    else if (f == Face::B) normal = { 0.f,  0.f, -1.f};

    return math::rotate(angle, normal);
}

void testMath3d() {
    using namespace rubik::math;
    const Mat4 t = translate({1.f, 2.f, 3.f});
    TEST_ASSERT(t.translation().x == 1.f && t.translation().y == 2.f && t.translation().z == 3.f);

    const Mat4 r = rotate(radians(90.f), {0.f, 1.f, 0.f});
    TEST_ASSERT(std::abs(r.at(0, 0)) < 1e-5f);
    TEST_ASSERT(std::abs(r.at(0, 2) + 1.f) < 1e-5f);

    const Mat4 p = perspective(radians(45.f), 1.5f, 0.1f, 100.f);
    TEST_ASSERT(p.at(0, 0) > 0.f && p.at(1, 1) > 0.f);

    const Mat4 v = lookAt({0.f, 0.f, 5.f}, {0.f, 0.f, 0.f}, {0.f, 1.f, 0.f});
    TEST_ASSERT(std::abs(v.at(3, 2) + 5.f) < 1e-5f);
}

void testMoveIdentities() {
    using namespace rubik;
    for (int m = 0; m < 18; ++m) {
        const auto mv = static_cast<Move>(m);
        CubeState s1;
        s1.applyMove(mv);
        s1.applyMove(inverseMove(mv));
        TEST_ASSERT(s1.isSolved());

        CubeState s2;
        for (int k = 0; k < 4; ++k) {
            s2.applyMove(mv);
        }
        TEST_ASSERT(s2.isSolved());
    }
}

void testEdgeCases() {
    using namespace rubik;

    CubeState s;
    TEST_ASSERT(s.isValid());
    const std::vector<Move> emptyMoves{};
    s.applyMoves(emptyMoves);
    TEST_ASSERT(s.isSolved());

    CubeState badOrient;
    badOrient.orient.at(0) = 1;
    TEST_ASSERT(!badOrient.isValid());

    CubeState badPerm;
    badPerm.perm.at(0) = 1;
    TEST_ASSERT(!badPerm.isValid());

    TEST_ASSERT(generateScramble(0).empty());
    TEST_ASSERT(generateScramble(-10).empty());
    const auto large = generateScramble(500);
    TEST_ASSERT(large.size() == 500);
    for (size_t i = 1; i < large.size(); ++i) {
        TEST_ASSERT(moveFace(large.at(i)) != moveFace(large.at(i - 1)));
    }

    TEST_ASSERT(!parseMove("").has_value());
    TEST_ASSERT(!parseMove("INVALID").has_value());
    TEST_ASSERT(parseMove("U'") == Move::Up);
    TEST_ASSERT(parseMove("F2") == Move::F2);

    TEST_ASSERT(CubeState::decodeOrient(0).encodeOrient() == 0);
    TEST_ASSERT(CubeState::decodeOrient(2186).encodeOrient() == 2186);
    TEST_ASSERT(CubeState::decodeOrient(999999).encodeOrient() == 2186);

    TEST_ASSERT(CubeState::decodePerm(0).encodePerm() == 0);
    TEST_ASSERT(CubeState::decodePerm(40319).encodePerm() == 40319);
    TEST_ASSERT(CubeState::decodePerm(-42).encodePerm() == 0);
}

void testSolverAndMath4Sync() {
    using namespace rubik;
    const Solver solver;
    TEST_ASSERT(solver.solve(CubeState{}).empty());

    CubeState invalid;
    invalid.orient.at(0) = 1;
    TEST_ASSERT(solver.solve(invalid).empty());

    constexpr float kSpacing = 0.51f;
    constexpr std::array<math::Vec3, 8> kSigns = {{
        { 1.f,  1.f,  1.f}, {-1.f,  1.f,  1.f}, {-1.f,  1.f, -1.f}, { 1.f,  1.f, -1.f},
        { 1.f, -1.f,  1.f}, {-1.f, -1.f,  1.f}, {-1.f, -1.f, -1.f}, { 1.f, -1.f, -1.f}
    }};
    constexpr std::array<math::Vec3, 6> kNormals = {{
        {0.f, 1.f, 0.f}, {0.f, -1.f, 0.f}, {1.f, 0.f, 0.f},
        {-1.f, 0.f, 0.f}, {0.f, 0.f, 1.f}, {0.f, 0.f, -1.f}
    }};

    for (int t = 0; t < 50; ++t) {
        CubeState cs;
        std::array<math::Mat4, 8> models{};
        for (size_t i = 0; i < 8; ++i) {
            models.at(i) = math::translate(kSigns.at(i) * kSpacing);
        }

        auto applyBoth = [&](Move m) {
            cs.applyMove(m);
            const math::Vec3 n = kNormals.at(static_cast<size_t>(moveFace(m)));
            const math::Mat4 R = rotForMove(m);
            for (size_t i = 0; i < 8; ++i) {
                if (math::dot(models.at(i).translation(), n) > 0.1f) {
                    models.at(i) = R * models.at(i);
                    for (size_t col = 0; col < 3; ++col) {
                        for (size_t row = 0; row < 3; ++row) {
                            models.at(i).at(col, row) = std::round(models.at(i).at(col, row));
                        }
                    }
                    models.at(i).setTranslation({
                        (models.at(i).translation().x > 0.f) ? kSpacing : -kSpacing,
                        (models.at(i).translation().y > 0.f) ? kSpacing : -kSpacing,
                        (models.at(i).translation().z > 0.f) ? kSpacing : -kSpacing
                    });
                }
            }
        };

        const auto scr = generateScramble(1 + (t % 25));
        for (const Move m : scr) applyBoth(m);

        const auto sol = solver.solve(cs);
        TEST_ASSERT(!sol.empty() || cs.isSolved());
        for (const Move m : sol) applyBoth(m);

        TEST_ASSERT(cs.isSolved());
        for (size_t i = 0; i < 8; ++i) {
            const math::Vec3 p = models.at(i).translation();
            TEST_ASSERT(std::abs(p.x - kSigns.at(i).x * kSpacing) < 1e-4f);
            TEST_ASSERT(std::abs(p.y - kSigns.at(i).y * kSpacing) < 1e-4f);
            TEST_ASSERT(std::abs(p.z - kSigns.at(i).z * kSpacing) < 1e-4f);
            for (size_t col = 0; col < 3; ++col) {
                for (size_t row = 0; row < 3; ++row) {
                    TEST_ASSERT(models.at(i).at(col, row) == (col == row ? 1.f : 0.f));
                }
            }
        }
    }
}

} // namespace

int main() {
    testMath3d();
    testMoveIdentities();
    testEdgeCases();
    testSolverAndMath4Sync();
    std::cout << "[PASS] All C++20 ASan+UBSan Pockube + Math4 3D Sync unit tests passed!\n";
    return 0;
}
