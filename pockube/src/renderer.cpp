#include "renderer.hpp"
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

namespace rubik {

namespace {

constexpr const char* kVertexShaderSrc = R"(
#version 330 core
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec3 aNormal;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uProj;

out vec3 vFragPos;
out vec3 vNormal;

void main() {
    vec4 worldPos = uModel * vec4(aPos, 1.0);
    vFragPos = worldPos.xyz;
    vNormal = mat3(transpose(inverse(uModel))) * aNormal;
    gl_Position = uProj * uView * worldPos;
}
)";

constexpr const char* kFragmentShaderSrc = R"(
#version 330 core
in vec3 vFragPos;
in vec3 vNormal;

uniform vec3 uColor;
uniform vec3 uViewPos;

out vec4 FragColor;

void main() {
    vec3 norm = normalize(vNormal);
    vec3 lightDir1 = normalize(vec3(4.0, 6.0, 5.0) - vFragPos);
    vec3 lightDir2 = normalize(vec3(-4.0, -3.0, -4.0) - vFragPos);

    vec3 ambient = 0.28 * uColor;

    float diff1 = max(dot(norm, lightDir1), 0.0);
    float diff2 = max(dot(norm, lightDir2), 0.0) * 0.30;
    vec3 diffuse = (diff1 * 0.72 + diff2) * uColor;

    vec3 viewDir = normalize(uViewPos - vFragPos);
    vec3 halfDir = normalize(lightDir1 + viewDir);
    float spec = pow(max(dot(norm, halfDir), 0.0), 48.0);
    vec3 specular = vec3(0.25) * spec;

    FragColor = vec4(ambient + diffuse + specular, 1.0);
}
)";

constexpr std::array<math::Vec3, 8> kCornerSigns = {{
    { 1.f,  1.f,  1.f},
    {-1.f,  1.f,  1.f},
    {-1.f,  1.f, -1.f},
    { 1.f,  1.f, -1.f},
    { 1.f, -1.f,  1.f},
    {-1.f, -1.f,  1.f},
    {-1.f, -1.f, -1.f},
    { 1.f, -1.f, -1.f}
}};

constexpr std::array<math::Vec3, 6> kFaceColors = {{
    {0.96f, 0.96f, 0.96f}, // U - White
    {0.98f, 0.84f, 0.10f}, // D - Yellow
    {0.85f, 0.14f, 0.14f}, // R - Red
    {0.98f, 0.45f, 0.06f}, // L - Orange
    {0.10f, 0.68f, 0.25f}, // F - Green
    {0.10f, 0.34f, 0.85f}  // B - Blue
}};

constexpr math::Vec3 kBodyColor = {0.09f, 0.09f, 0.11f};

void pushQuad(std::vector<float>& verts,
              const math::Vec3& a, const math::Vec3& b,
              const math::Vec3& c, const math::Vec3& d,
              const math::Vec3& n) {
    auto pushV = [&](const math::Vec3& p) {
        verts.push_back(p.x);
        verts.push_back(p.y);
        verts.push_back(p.z);
        verts.push_back(n.x);
        verts.push_back(n.y);
        verts.push_back(n.z);
    };
    pushV(a); pushV(b); pushV(c);
    pushV(a); pushV(c); pushV(d);
}

} // namespace

Renderer::~Renderer() {
    if (bodyVbo_ != 0) gl::deleteBuffers(1, &bodyVbo_);
    if (bodyVao_ != 0) gl::deleteVertexArrays(1, &bodyVao_);
    if (stickerVbo_ != 0) gl::deleteBuffers(1, &stickerVbo_);
    if (stickerVao_ != 0) gl::deleteVertexArrays(1, &stickerVao_);
    if (program_ != 0) gl::deleteProgram(program_);
}

GLuint Renderer::compileShader(GLenum type, const char* src) {
    const GLuint s = gl::createShader(type);
    gl::shaderSource(s, 1, &src, nullptr);
    gl::compileShader(s);
    GLint ok = 0;
    gl::getShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok == GL_FALSE) {
        std::array<char, 512> log{};
        gl::getShaderInfoLog(s, static_cast<GLsizei>(log.size()), nullptr, log.data());
        std::cerr << "Shader compile error: " << log.data() << "\n";
        gl::deleteShader(s);
        return 0;
    }
    return s;
}

bool Renderer::init() {
    const GLuint vs = compileShader(GL_VERTEX_SHADER, kVertexShaderSrc);
    const GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
    if (vs == 0 || fs == 0) {
        if (vs != 0) gl::deleteShader(vs);
        if (fs != 0) gl::deleteShader(fs);
        return false;
    }

    program_ = gl::createProgram();
    gl::attachShader(program_, vs);
    gl::attachShader(program_, fs);
    gl::linkProgram(program_);
    gl::deleteShader(vs);
    gl::deleteShader(fs);

    GLint ok = 0;
    gl::getProgramiv(program_, GL_LINK_STATUS, &ok);
    if (ok == GL_FALSE) {
        std::array<char, 512> log{};
        gl::getProgramInfoLog(program_, static_cast<GLsizei>(log.size()), nullptr, log.data());
        std::cerr << "Program link error: " << log.data() << "\n";
        gl::deleteProgram(program_);
        program_ = 0;
        return false;
    }

    buildGeometry();
    resetVisuals();
    return true;
}

void Renderer::buildGeometry() {
    std::vector<float> bodyVerts;
    constexpr float h = kHalfSize;
    pushQuad(bodyVerts, {-h,  h,  h}, { h,  h,  h}, { h,  h, -h}, {-h,  h, -h}, { 0,  1,  0});
    pushQuad(bodyVerts, {-h, -h, -h}, { h, -h, -h}, { h, -h,  h}, {-h, -h,  h}, { 0, -1,  0});
    pushQuad(bodyVerts, { h, -h,  h}, { h, -h, -h}, { h,  h, -h}, { h,  h,  h}, { 1,  0,  0});
    pushQuad(bodyVerts, {-h, -h, -h}, {-h, -h,  h}, {-h,  h,  h}, {-h,  h, -h}, {-1,  0,  0});
    pushQuad(bodyVerts, {-h, -h,  h}, { h, -h,  h}, { h,  h,  h}, {-h,  h,  h}, { 0,  0,  1});
    pushQuad(bodyVerts, { h, -h, -h}, {-h, -h, -h}, {-h,  h, -h}, { h,  h, -h}, { 0,  0, -1});
    bodyVertexCount_ = static_cast<int>(bodyVerts.size() / 6);

    gl::genVertexArrays(1, &bodyVao_);
    gl::genBuffers(1, &bodyVbo_);
    gl::bindVertexArray(bodyVao_);
    gl::bindBuffer(GL_ARRAY_BUFFER, bodyVbo_);
    gl::bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bodyVerts.size() * sizeof(float)), bodyVerts.data(), GL_STATIC_DRAW);
    gl::vertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
    gl::enableVertexAttribArray(0);
    gl::vertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::enableVertexAttribArray(1);

    std::vector<float> stVerts;
    constexpr float s = 0.39f;
    pushQuad(stVerts, {-s, -s, 0.f}, { s, -s, 0.f}, { s,  s, 0.f}, {-s,  s, 0.f}, {0, 0, 1});

    gl::genVertexArrays(1, &stickerVao_);
    gl::genBuffers(1, &stickerVbo_);
    gl::bindVertexArray(stickerVao_);
    gl::bindBuffer(GL_ARRAY_BUFFER, stickerVbo_);
    gl::bufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(stVerts.size() * sizeof(float)), stVerts.data(), GL_STATIC_DRAW);
    gl::vertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
    gl::enableVertexAttribArray(0);
    gl::vertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::enableVertexAttribArray(1);

    gl::bindVertexArray(0);
}

void Renderer::resetVisuals() {
    for (size_t i = 0; i < 8; ++i) {
        cubieModels_.at(i) = math::translate(kCornerSigns.at(i) * kSpacing);
    }
}

math::Vec3 Renderer::faceNormal(Face f) {
    switch (f) {
        case Face::U: return { 0.f,  1.f,  0.f};
        case Face::D: return { 0.f, -1.f,  0.f};
        case Face::R: return { 1.f,  0.f,  0.f};
        case Face::L: return {-1.f,  0.f,  0.f};
        case Face::F: return { 0.f,  0.f,  1.f};
        case Face::B: return { 0.f,  0.f, -1.f};
    }
    return {0.f, 1.f, 0.f};
}

float Renderer::moveAngle(Move m) {
    const int rem = static_cast<int>(m) % 3;
    const float halfPi = math::radians(90.0f);
    if (rem == 0) return -halfPi;
    if (rem == 1) return +halfPi;
    return -2.0f * halfPi;
}

void Renderer::applyMoveToVisuals(Move m) {
    const math::Vec3 n = faceNormal(moveFace(m));
    const float angle = moveAngle(m);
    const math::Mat4 rot = math::rotate(angle, n);

    for (size_t i = 0; i < 8; ++i) {
        const math::Vec3 pos = cubieModels_.at(i).translation();
        if (math::dot(pos, n) > 0.1f) {
            cubieModels_.at(i) = rot * cubieModels_.at(i);
            // Snap upper-left 3x3 rotation matrix to exact {-1, 0, 1} to prevent float drift
            for (size_t col = 0; col < 3; ++col) {
                for (size_t row = 0; row < 3; ++row) {
                    cubieModels_.at(i).at(col, row) = std::round(cubieModels_.at(i).at(col, row));
                }
            }
            const math::Vec3 snapped{
                (cubieModels_.at(i).translation().x > 0.0f) ? kSpacing : -kSpacing,
                (cubieModels_.at(i).translation().y > 0.0f) ? kSpacing : -kSpacing,
                (cubieModels_.at(i).translation().z > 0.0f) ? kSpacing : -kSpacing
            };
            cubieModels_.at(i).setTranslation(snapped);
        }
    }
}

void Renderer::render(int width, int height,
                      float camYaw, float camPitch, float camDist,
                      std::optional<Move> activeMove, float animProgress) {
    if (width <= 0 || height <= 0) return;
    glViewport(0, 0, width, height);
    glClearColor(0.11f, 0.12f, 0.15f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);

    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const math::Mat4 proj = math::perspective(math::radians(42.0f), aspect, 0.1f, 100.0f);

    const float cy = std::cos(camPitch);
    const math::Vec3 camPos = camDist * math::Vec3{
        cy * std::sin(camYaw),
        std::sin(camPitch),
        cy * std::cos(camYaw)
    };
    const math::Mat4 view = math::lookAt(camPos, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});

    gl::useProgram(program_);
    const GLint locModel = gl::getUniformLocation(program_, "uModel");
    const GLint locView  = gl::getUniformLocation(program_, "uView");
    const GLint locProj  = gl::getUniformLocation(program_, "uProj");
    const GLint locColor = gl::getUniformLocation(program_, "uColor");
    const GLint locVPos  = gl::getUniformLocation(program_, "uViewPos");

    gl::uniformMatrix4fv(locView, 1, GL_FALSE, view.data());
    gl::uniformMatrix4fv(locProj, 1, GL_FALSE, proj.data());
    const std::array<float, 3> camArr{camPos.x, camPos.y, camPos.z};
    gl::uniform3fv(locVPos, 1, camArr.data());

    math::Mat4 animRot{};
    math::Vec3 animNormal{0.0f, 0.0f, 0.0f};
    if (activeMove.has_value()) {
        animNormal = faceNormal(moveFace(*activeMove));
        const float t = 1.0f - std::pow(1.0f - animProgress, 3.0f);
        animRot = math::rotate(moveAngle(*activeMove) * t, animNormal);
    }

    constexpr float stickerOffset = kHalfSize + 0.005f;

    auto setColor = [&](const math::Vec3& c) {
        const std::array<float, 3> col{c.x, c.y, c.z};
        gl::uniform3fv(locColor, 1, col.data());
    };

    for (size_t i = 0; i < 8; ++i) {
        math::Mat4 model = cubieModels_.at(i);
        const math::Vec3 pos = model.translation();
        if (activeMove.has_value() && math::dot(pos, animNormal) > 0.1f) {
            model = animRot * model;
        }

        gl::bindVertexArray(bodyVao_);
        gl::uniformMatrix4fv(locModel, 1, GL_FALSE, model.data());
        setColor(kBodyColor);
        glDrawArrays(GL_TRIANGLES, 0, bodyVertexCount_);

        gl::bindVertexArray(stickerVao_);
        const math::Vec3 s = kCornerSigns.at(i);

        // X face
        {
            const Face f = (s.x > 0) ? Face::R : Face::L;
            const math::Mat4 st = math::translate({s.x * stickerOffset, 0.f, 0.f}) *
                math::rotate((s.x > 0) ? math::radians(90.0f) : math::radians(-90.0f), {0.f, 1.f, 0.f});
            const math::Mat4 m = model * st;
            gl::uniformMatrix4fv(locModel, 1, GL_FALSE, m.data());
            setColor(kFaceColors.at(static_cast<size_t>(f)));
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }

        // Y face
        {
            const Face f = (s.y > 0) ? Face::U : Face::D;
            const math::Mat4 st = math::translate({0.f, s.y * stickerOffset, 0.f}) *
                math::rotate((s.y > 0) ? math::radians(-90.0f) : math::radians(90.0f), {1.f, 0.f, 0.f});
            const math::Mat4 m = model * st;
            gl::uniformMatrix4fv(locModel, 1, GL_FALSE, m.data());
            setColor(kFaceColors.at(static_cast<size_t>(f)));
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }

        // Z face
        {
            const Face f = (s.z > 0) ? Face::F : Face::B;
            const math::Mat4 rot = (s.z > 0)
                ? math::Mat4{}
                : math::rotate(math::radians(180.0f), {0.f, 1.f, 0.f});
            const math::Mat4 st = math::translate({0.f, 0.f, s.z * stickerOffset}) * rot;
            const math::Mat4 m = model * st;
            gl::uniformMatrix4fv(locModel, 1, GL_FALSE, m.data());
            setColor(kFaceColors.at(static_cast<size_t>(f)));
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }
    }

    gl::bindVertexArray(0);
}

} // namespace rubik
