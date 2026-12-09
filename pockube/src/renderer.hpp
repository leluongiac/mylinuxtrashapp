#pragma once

#include "cube.hpp"
#include "gl_loader.hpp"
#include "math3d.hpp"
#include <array>
#include <optional>

namespace rubik {

class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init();
    void render(int width, int height,
                float camYaw, float camPitch, float camDist,
                std::optional<Move> activeMove, float animProgress);

    void applyMoveToVisuals(Move m);
    void resetVisuals();

private:
    GLuint program_ = 0;
    GLuint bodyVao_ = 0;
    GLuint bodyVbo_ = 0;
    GLuint stickerVao_ = 0;
    GLuint stickerVbo_ = 0;
    int bodyVertexCount_ = 0;

    std::array<math::Mat4, 8> cubieModels_{};

    static constexpr float kHalfSize = 0.47f;
    static constexpr float kSpacing = 0.51f;

    void buildGeometry();
    GLuint compileShader(GLenum type, const char* src);
    static math::Vec3 faceNormal(Face f);
    static float moveAngle(Move m);
};

} // namespace rubik
