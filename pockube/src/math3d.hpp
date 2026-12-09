#pragma once

#include <array>
#include <cmath>

namespace rubik::math {

constexpr float kPi = 3.14159265358979323846f;

inline constexpr float radians(float deg) {
    return deg * (kPi / 180.0f);
}

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float px, float py, float pz) : x(px), y(py), z(pz) {}
};

inline constexpr Vec3 operator+(const Vec3& a, const Vec3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline constexpr Vec3 operator-(const Vec3& a, const Vec3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline constexpr Vec3 operator-(const Vec3& v) {
    return {-v.x, -v.y, -v.z};
}

inline constexpr Vec3 operator*(const Vec3& v, float s) {
    return {v.x * s, v.y * s, v.z * s};
}

inline constexpr Vec3 operator*(float s, const Vec3& v) {
    return {v.x * s, v.y * s, v.z * s};
}

inline constexpr float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline constexpr Vec3 cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline Vec3 normalize(const Vec3& v) {
    const float len = std::sqrt(dot(v, v));
    if (len <= 1e-8f) return {0.0f, 0.0f, 0.0f};
    const float inv = 1.0f / len;
    return v * inv;
}

// Column-major 4x4 matrix matching OpenGL memory layout
struct Mat4 {
    std::array<float, 16> m{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };

    const float* data() const { return m.data(); }

    float& at(size_t col, size_t row) { return m.at(col * 4 + row); }
    float at(size_t col, size_t row) const { return m.at(col * 4 + row); }

    Vec3 translation() const { return {m.at(12), m.at(13), m.at(14)}; }
    void setTranslation(const Vec3& t) {
        m.at(12) = t.x;
        m.at(13) = t.y;
        m.at(14) = t.z;
    }
};

inline Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (size_t col = 0; col < 4; ++col) {
        for (size_t row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (size_t k = 0; k < 4; ++k) {
                sum += a.at(k, row) * b.at(col, k);
            }
            r.at(col, row) = sum;
        }
    }
    return r;
}

inline Mat4 translate(const Vec3& t) {
    Mat4 r{};
    r.setTranslation(t);
    return r;
}

inline Mat4 rotate(float angleRad, const Vec3& axis) {
    const Vec3 a = normalize(axis);
    const float c = std::cos(angleRad);
    const float s = std::sin(angleRad);
    const float omc = 1.0f - c;

    Mat4 r{};
    r.at(0, 0) = c + a.x * a.x * omc;
    r.at(0, 1) = a.y * a.x * omc + a.z * s;
    r.at(0, 2) = a.z * a.x * omc - a.y * s;

    r.at(1, 0) = a.x * a.y * omc - a.z * s;
    r.at(1, 1) = c + a.y * a.y * omc;
    r.at(1, 2) = a.z * a.y * omc + a.x * s;

    r.at(2, 0) = a.x * a.z * omc + a.y * s;
    r.at(2, 1) = a.y * a.z * omc - a.x * s;
    r.at(2, 2) = c + a.z * a.z * omc;
    return r;
}

inline Mat4 perspective(float fovyRad, float aspect, float zNear, float zFar) {
    const float tanHalf = std::tan(fovyRad * 0.5f);
    Mat4 r{};
    r.m.fill(0.0f);
    r.at(0, 0) = 1.0f / (aspect * tanHalf);
    r.at(1, 1) = 1.0f / tanHalf;
    r.at(2, 2) = -(zFar + zNear) / (zFar - zNear);
    r.at(2, 3) = -1.0f;
    r.at(3, 2) = -(2.0f * zFar * zNear) / (zFar - zNear);
    return r;
}

inline Mat4 lookAt(const Vec3& eye, const Vec3& center, const Vec3& up) {
    const Vec3 f = normalize(center - eye);
    const Vec3 s = normalize(cross(f, up));
    const Vec3 u = cross(s, f);

    Mat4 r{};
    r.at(0, 0) = s.x;  r.at(1, 0) = s.y;  r.at(2, 0) = s.z;
    r.at(0, 1) = u.x;  r.at(1, 1) = u.y;  r.at(2, 1) = u.z;
    r.at(0, 2) = -f.x; r.at(1, 2) = -f.y; r.at(2, 2) = -f.z;
    r.at(3, 0) = -dot(s, eye);
    r.at(3, 1) = -dot(u, eye);
    r.at(3, 2) = dot(f, eye);
    return r;
}

} // namespace rubik::math
