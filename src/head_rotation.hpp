#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace abyss {

// Signed unit quaternion in mesh space. The all-zero sample releases the visual override.
using HeadSample = std::array<std::int8_t, 4>;

inline bool valid_head(const HeadSample& sample) {
    int squared = 0;
    for (int axis : sample) {
        if (axis == -128) return false;
        squared += axis * axis;
    }
    // Rounding four channels to the nearest integer changes length by at most one.
    return !squared || (squared >= 126*126 && squared <= 128*128);
}

struct HeadRotation {
    float x{}, y{}, z{}, w{1};

    float dot(HeadRotation q) const { return x*q.x + y*q.y + z*q.z + w*q.w; }
    HeadRotation inverse() const { return {-x,-y,-z,w}; }
    HeadRotation operator*(HeadRotation q) const {
        return {w*q.x + x*q.w + y*q.z - z*q.y, w*q.y - x*q.z + y*q.w + z*q.x,
                w*q.z + x*q.y - y*q.x + z*q.w, w*q.w - x*q.x - y*q.y - z*q.z};
    }
    HeadRotation unit() const {
        const auto length = std::sqrt(dot(*this));
        if (!(length > .0001f)) return {};
        return {x/length,y/length,z/length,w/length};
    }
    HeadSample pack() const {
        if (!(std::abs(dot(*this)-1.f) < .01f)) return {};
        const auto scale = (w < 0 ? -127.f : 127.f) / std::sqrt(dot(*this));
        const auto axis = [scale](float n) { return static_cast<std::int8_t>(std::lround(n * scale)); };
        return {axis(x),axis(y),axis(z),axis(w)};
    }
    static HeadRotation unpack(HeadSample sample) {
        return HeadRotation{float(sample[0]),float(sample[1]),float(sample[2]),float(sample[3])}.unit();
    }
    HeadRotation toward(HeadRotation target, float t) const {
        const auto a = 1.f-t, b = dot(target) < 0 ? -t : t;
        return HeadRotation{x*a+target.x*b,y*a+target.y*b,z*a+target.z*b,w*a+target.w*b}.unit();
    }

    // Rotate a follower mesh around the animated head pivot, never around the player's feet.
    std::array<float,3> offset(float px, float py, float pz) const {
        const auto v = *this * HeadRotation{px,py,pz,0} * inverse();
        return {px-v.x,py-v.y,pz-v.z};
    }
};

} // namespace abyss
