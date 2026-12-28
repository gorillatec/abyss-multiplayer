#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace abyss::festive {

// Host's local date. US Thanksgiving is the fourth Thursday of November.
constexpr bool in_season(int y, unsigned m, unsigned d) {
    using namespace std::chrono;
    const year_month_day date{year{y}, month{m}, day{d}};
    return date.ok() && (m == 12 || (m == 1 && d == 1) ||
        (m == 11 && date >= year_month_day{year{y}/November/Thursday[4]}));
}

struct Vec {
    float x{}, y{}, z{};
    Vec operator+(Vec v) const { return {x+v.x, y+v.y, z+v.z}; }
    Vec operator-(Vec v) const { return {x-v.x, y-v.y, z-v.z}; }
    Vec operator*(float k) const { return {x*k, y*k, z*k}; }
    float dot(Vec v) const { return x*v.x + y*v.y + z*v.z; }
    Vec cross(Vec v) const { return {y*v.z-z*v.y, z*v.x-x*v.z, x*v.y-y*v.x}; }
    Vec unit() const { return *this * (1.f/std::sqrt(std::max(0.0001f, dot(*this)))); }
    Vec limited(float radius) const {
        return dot(*this) > radius*radius ? unit()*radius : *this;
    }
};

// Scale around the brim. Scaling around the neck would bury the hat in the hair.
inline Vec fit(Vec point, bool npc) {
    constexpr Vec seat{20.4f,0,0};
    return npc ? seat + (point-seat)*.8f : point;
}

// The first two players lean to opposite sides, then fill in the rear arc.
// Every viewer uses the same ordering of player IDs, independent of draw order.
constexpr float Pi = 3.14159265f;
constexpr float lean(unsigned slot) {
    constexpr std::array angles{67,-67,0,102,-102,34,-34,84,-84,17,-17,50,-50,118,-118,8};
    return angles[slot % angles.size()] * (Pi/180.f);
}

struct Fold {
    Vec bend, tip;
    float change(const Fold& old) const {
        const Vec b=bend-old.bend, t=tip-old.tip;
        return b.dot(b)+t.dot(t);
    }
};

// Two inextensible links in world axes, relative to the moving crown. The
// starting angle only seeds a new hat. No torque pulls it back to that angle.
struct Drape {
    Vec bend{}, tip{}, bendSpeed{}, tipSpeed{}, anchor{}, previousForward{};
    std::uint64_t last{};

    Fold step(Vec position, Vec up, Vec forward, Vec right, unsigned slot, std::uint64_t now) {
        const Vec root=position+up*32;
        const Vec travel=root-anchor;
        const auto ms=now-last;
        const auto horizontal=[&](Vec v){ return v-up*v.dot(up); };
        if (!last || ms>150 || travel.dot(travel)>6400.f) {
            const auto angle=lean(slot);
            Vec side=horizontal(bend);
            if (side.dot(side)<.01f) side=forward*std::cos(angle)+right*std::sin(angle);
            side=side.unit();
            bend=up*5+side*11;
            tip=bend-up*10+side*10;
            bendSpeed=tipSpeed={};
        } else if (ms) {
            const int steps=static_cast<int>((ms+7)/8);
            const float dt=ms*.001f/steps;
            const Vec speed=travel*(1000.f/ms);
            const float yawRate=std::clamp(previousForward.cross(forward).dot(up)*(1000.f/ms),-12.f,12.f);
            constexpr Vec gravity{0,0,-980};
            for (int i=0;i<steps;++i) {
                // Drag relative to the moving brim. Gravity, head turns and
                // acceleration are free to roll the fold around the whole rim.
                auto predict=[&](Vec point,Vec velocity,float drag) {
                    const auto friction=(speed+up.cross(point)*yawRate-velocity)*drag;
                    return point+(velocity-speed+(friction+gravity)*dt)*dt;
                };
                const auto free=predict(bend,bendSpeed,10.f);
                Vec side=horizontal(free);
                if (side.dot(side)<.01f) side=horizontal(bend);
                if (side.dot(side)<.01f) side=forward;
                side=side.unit();
                // The padded crown supports the upper fold as the pom drops.
                const float height=std::clamp(free.dot(up),3.f+float(slot%3),10.f);
                const auto next=up*height+side*std::sqrt(144.f-height*height);
                const auto loose=predict(tip,tipSpeed,5.f)-next;
                const auto tangent=up.cross(side);
                const float sideways=std::clamp(loose.dot(tangent),-9.f,9.f);
                const float rise=std::clamp(loose.dot(up),-13.f,3.f);
                const Vec offset=(side*std::max(7.f,loose.dot(side))+tangent*sideways+up*rise).unit()*15.f;
                Vec end=next+offset;
                // Rounded brim contact includes the pom radius. Project the
                // actual mass, so the next frame starts at the point of contact.
                const float gap=std::clamp((end.dot(up)+11.6f)/8.8f,0.f,1.f);
                const float minimum=16.1f+7.7f*std::sqrt(1-gap*gap);
                const Vec radial=horizontal(end);
                if (radial.dot(radial)<minimum*minimum) end=end+radial.unit()*minimum-radial;
                bendSpeed=speed+((next-bend)*(1.f/dt)).limited(440.f);
                tipSpeed=speed+((end-tip)*(1.f/dt)).limited(620.f);
                bend=next;
                tip=end;
            }
        }
        last=now;
        anchor=root;
        previousForward=forward;
        const auto local=[&](Vec v) { return Vec{32+v.dot(up),v.dot(forward),v.dot(right)}; };
        return {local(bend),local(tip)};
    }
};

constexpr int Sides = 28;
struct Ring {
    float c, s, pleat;
};
inline const auto Circle = [] {
    std::array<Ring, Sides> table{};
    for (int i=0; i<Sides; ++i) {
        const float a = 2*Pi*i/Sides;
        table[i] = {std::cos(a), std::sin(a), std::cos(7*a)};
    }
    return table;
}();

// Fixed topology lets the render thread update only positions and normals.
template<class Add>
void surface(int section, Fold fold, Add add) {
    const int rows = section == 0 ? 14 : 10;
    for (int j=0; j<=rows; ++j) {
        const float t = float(j)/rows, u = 1-t;
        if (section == 0) {
            const Vec a{20,0,0}, b{42,0,0}, d=fold.tip;
            const Vec c=fold.bend+Vec{4,0,0}+(d-Vec{d.x,0,0})*.32f;
            const Vec center=a*(u*u*u)+b*(3*u*u*t)+c*(3*u*t*t)+d*(t*t*t);
            const auto tangent=((b-a)*(u*u)+(c-b)*(2*u*t)+(d-c)*(t*t)).unit();
            const auto cross=Vec{0,-d.z,d.y}.unit();
            const auto side=cross.cross(tangent).unit();
            const auto back=tangent.cross(side);
            for (auto [cosine,sine,pleat] : Circle) {
                const Vec normal=side*cosine+back*sine;
                add(center+normal*(1.2f+15.3f*u*u+.38f*pleat*u*t*4),
                    (normal+tangent*(.12f+.37f*u)).unit());
            }
        } else {
            const bool brim=section==1;
            const float angle=brim ? 2*Pi*t : Pi*(t-.5f);
            const float h=std::sin(angle), r=std::cos(angle);
            for (auto [cosine,sine,pleat] : Circle) {
                const Vec radial{0,cosine,sine};
                const Vec normal{h,r*cosine,r*sine};
                if (brim) add(radial*(16.1f+r*(2.9f+.16f*pleat))+Vec{20.4f+4*h,0,0},
                              Vec{.73f*h,r*cosine,r*sine}.unit());
                else add(fold.tip+normal*(4.8f+.25f*pleat*r),normal);
            }
        }
    }
}
} // namespace abyss::festive
