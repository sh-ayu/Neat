#pragma once
#include "Projection.hpp"
#include <array>

namespace neat::android {
using Matrix = std::array<float, 16>;

// Columns of the inverse view are the camera's right, up and backward axes.
// Translation is already accounted for by the renderer's world camera position.
inline std::optional<CameraBasis> inverseBasis(Matrix const& v) {
    for (float x : v) if (!std::isfinite(x)) return {};
    Vec3 r{v[0], v[1], v[2]}, u{v[4], v[5], v[6]}, b{v[8], v[9], v[10]};
    if (std::abs(v[3])+std::abs(v[7])+std::abs(v[11])+std::abs(v[15]-1) > 0.001f ||
        std::abs(dot(r,r)-1) > 0.03f || std::abs(dot(u,u)-1) > 0.03f ||
        std::abs(dot(b,b)-1) > 0.03f || std::abs(dot(r,u)) > 0.02f ||
        std::abs(dot(r,b)) > 0.02f || std::abs(dot(u,b)) > 0.02f ||
        dot(cross(r,u),b) < 0.98f) return {};
    return CameraBasis{b * -1.0f, r, u};
}

struct RenderView {
    Matrix view, projection; // GLM column-major, origin relative to the world camera

    bool valid() const {
        for (auto const &m : {&view, &projection})
            for (float v : *m)
                if (!std::isfinite(v))
                    return false;
        auto const &p = projection;
        if (!(p[0] > 0.01f && p[0] < 100 && p[5] > 0.01f && p[5] < 100) || std::abs(p[11] + 1) > 0.001f ||
            std::abs(p[15]) > 0.001f || std::abs(p[3]) + std::abs(p[7]) > 0.001f)
            return false;
        auto const &v = view;
        Vec3 right{v[0], v[4], v[8]}, up{v[1], v[5], v[9]}, back{v[2], v[6], v[10]};
        return std::abs(dot(right, right) - 1) < 0.03f && std::abs(dot(up, up) - 1) < 0.03f &&
               std::abs(dot(back, back) - 1) < 0.03f && dot(cross(right, up), back) > 0.98f &&
               std::abs(v[3]) + std::abs(v[7]) + std::abs(v[11]) + std::abs(v[15] - 1) < 0.001f &&
               std::abs(v[12]) + std::abs(v[13]) + std::abs(v[14]) < 8;
    }

    std::optional<ScreenPoint> screen(Vec3 relative, float width, float height) const {
        auto row = [](Matrix const &m, int i, Vec3 a) {
            return m[i] * a.x + m[i + 4] * a.y + m[i + 8] * a.z + m[i + 12];
        };
        Vec3 eye{row(view, 0, relative), row(view, 1, relative), row(view, 2, relative)};
        float w = row(projection, 3, eye);
        if (!(w > 0.10f) || !std::isfinite(w))
            return {};
        float x = row(projection, 0, eye) / w, y = row(projection, 1, eye) / w;
        if (!(std::abs(x) < 1 && std::abs(y) < 1))
            return {};
        return ScreenPoint{(1 + x) * width * 0.5f, (1 - y) * height * 0.5f, w};
    }
};
} // namespace neat::android
