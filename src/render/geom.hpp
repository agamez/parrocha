#pragma once
#include <cmath>

#include "../base/base.hpp"

namespace parrocha {

struct Pt {
    double x = 0, y = 0;
};

// PDF matrix [a b c d e f]: (x, y) -> (a x + c y + e, b x + d y + f).
struct Mat {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Pt apply(Pt p) const { return {a * p.x + c * p.y + e, b * p.x + d * p.y + f}; }
    Pt apply_vec(Pt p) const { return {a * p.x + c * p.y, b * p.x + d * p.y}; }
    // this, then m:  (this * m) in PDF order (cm concatenates as  CTM' = M × CTM).
    [[gnu::always_inline]] Mat then(const Mat &m) const {
        return {a * m.a + b * m.c, a * m.b + b * m.d, c * m.a + d * m.c, c * m.b + d * m.d,
                e * m.a + f * m.c + m.e, e * m.b + f * m.d + m.f};
    }
    double det() const { return a * d - b * c; }
    double expansion() const { return std::sqrt(std::fabs(det())); }  // mean linear scale
    bool finite() const {
        return std::isfinite(a) && std::isfinite(b) && std::isfinite(c) && std::isfinite(d) && std::isfinite(e) &&
               std::isfinite(f);
    }
    bool invert(Mat *out) const {
        double dt = det();
        if (!(std::fabs(dt) > 1e-300) || !std::isfinite(dt)) return false;
        double id = 1.0 / dt;
        *out = {d * id, -b * id, -c * id, a * id, (c * f - d * e) * id, (b * e - a * f) * id};
        return out->finite();
    }
};

struct Rect {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return !(x1 > x0 && y1 > y0); }
    Rect intersect(const Rect &o) const {
        return {fmax_i(x0, o.x0), fmax_i(y0, o.y0), fmin_i(x1, o.x1), fmin_i(y1, o.y1)};
    }
    // As fmin/fmax (a NaN coordinate is ignored), written as comparisons so it inlines: the bounds never hold
    // NaN themselves, and a comparison with NaN is false.
    void add(Pt p) {
        x0 = p.x < x0 ? p.x : x0;
        y0 = p.y < y0 ? p.y : y0;
        x1 = p.x > x1 ? p.x : x1;
        y1 = p.y > y1 ? p.y : y1;
    }
    static Rect none() { return {1e300, 1e300, -1e300, -1e300}; }
};

// A flattened path in device space: polylines (closed implicitly when filled).
struct Polys {
    std::vector<Pt> pts;
    std::vector<u32> starts;  // index of each subpath's first point
    Rect bbox = Rect::none();

    void move(Pt p) {
        starts.push_back(u32(pts.size()));
        pts.push_back(p);
        bbox.add(p);
    }
    void line(Pt p) {
        if (starts.empty()) starts.push_back(0);
        pts.push_back(p);
        bbox.add(p);
    }
    size_t subpaths() const { return starts.size(); }
    std::span<const Pt> sub(size_t i) const {
        size_t s = starts[i], e = i + 1 < starts.size() ? starts[i + 1] : pts.size();
        return {pts.data() + s, e - s};
    }
    void clear() {
        pts.clear();
        starts.clear();
        bbox = Rect::none();
    }
};

}  // namespace parrocha
