#include "render.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "../content/interp.hpp"

namespace parrocha {

void fit(double w, double h, int side, int *wpx, int *hpx) {
    if (w >= h) {
        *wpx = side;
        *hpx = int(side * h / w + 0.5);
    } else {
        *hpx = side;
        *wpx = int(side * w / h + 0.5);
    }
    if (*wpx < 1) *wpx = 1;
    if (*hpx < 1) *hpx = 1;
}

// Default user space → device pixels (y down), honouring /Rotate (clockwise) and the box origin.
Mat page_matrix(const PageInfo &pg, int wpx, int hpx) {
    double bw = pg.box[2] - pg.box[0], bh = pg.box[3] - pg.box[1];
    bool swap = pg.rotate == 90 || pg.rotate == 270;
    double uw = swap ? hpx : wpx, uh = swap ? wpx : hpx;
    double sx = uw / bw, sy = uh / bh;
    Mat m{sx, 0, 0, -sy, -pg.box[0] * sx, pg.box[3] * sy};  // unrotated, y down
    Mat r;
    switch (pg.rotate) {
    case 90: r = {0, 1, -1, 0, uh, 0}; break;     // (u, v) → (uh − v, u)
    case 180: r = {-1, 0, 0, -1, uw, uh}; break;
    case 270: r = {0, -1, 1, 0, 0, uw}; break;    // (u, v) → (v, uw − u)
    default: return m;
    }
    return m.then(r);
}

Result<Pixmap> render_page(Document &doc, const PageInfo &page, int side) {
    if (side < 1 || side > 65536) return fail(Err::Range, "bad output size");
    Pixmap p;
    fit(page.width_pt(), page.height_pt(), side, &p.w, &p.h);
    const bool tr = getenv("PARROCHA_TRAZA") != nullptr;
    double t0 = now();
    Canvas cv(p.w, p.h);
    double t1 = now();
    auto st = draw_page(doc, page, page_matrix(page, p.w, p.h), cv);
    double t2 = now();
    if (getenv("PARROCHA_TRAZA")) {
        if (st)
            fprintf(stderr, "ops %llu fills %llu strokes %llu clips %llu forms %llu skipped %llu\n",
                    (unsigned long long)st->ops, (unsigned long long)st->fills, (unsigned long long)st->strokes,
                    (unsigned long long)st->clips, (unsigned long long)st->forms, (unsigned long long)st->skipped);
        else
            fprintf(stderr, "draw error: %s\n", st.error().what);
    }
    cv.to_rgb8(p.rgb);
    if (tr) fprintf(stderr, "render_page: canvas %.4fs, draw %.4fs, to_rgb8 %.4fs\n", t1 - t0, t2 - t1, now() - t2);
    return p;
}

Result<Pixmap> render_tile(Document &doc, const PageInfo &page, int side, int x0, int y0, int x1, int y1) {
    if (side < 1 || side > 65536) return fail(Err::Range, "bad output size");
    int W = 0, H = 0;
    fit(page.width_pt(), page.height_pt(), side, &W, &H);
    const int cx0 = std::clamp(x0, 0, W), cy0 = std::clamp(y0, 0, H);
    const int cx1 = std::clamp(x1, 0, W), cy1 = std::clamp(y1, 0, H);
    if (cx1 <= cx0 || cy1 <= cy0) return fail(Err::Range, "empty tile");
    Pixmap p;
    p.w = cx1 - cx0;
    p.h = cy1 - cy0;
    if (getenv("PARROCHA_TILES") == nullptr) {
        auto full = render_page(doc, page, side);
        if (!full) return std::unexpected(full.error());
        p.rgb.resize(size_t(p.w) * size_t(p.h) * 3);
        for (int y = 0; y < p.h; y++) {
            const u8 *src = full->rgb.data() + (size_t(cy0 + y) * size_t(W) + size_t(cx0)) * 3;
            std::copy_n(src, size_t(p.w) * 3, p.rgb.data() + size_t(y) * size_t(p.w) * 3);
        }
        return p;
    }
    const bool tr = getenv("PARROCHA_TRAZA") != nullptr;
    double t0 = now();
    Canvas cv(W, H, false, cx0, cy0, p.w, p.h);
    double t1 = now();
    auto st = draw_page_tile(doc, page, page_matrix(page, W, H), cv);
    double t2 = now();
    if (!st) {
        if (tr) fprintf(stderr, "draw_tile error: %s\n", st.error().what);
        return std::unexpected(st.error());
    }
    cv.to_rgb8(p.rgb);
    if (tr)
        fprintf(stderr, "render_tile: tile %dx%d at %d,%d of %dx%d: canvas %.4fs, draw %.4fs, to_rgb8 %.4fs\n", p.w, p.h,
                cx0, cy0, W, H, t1 - t0, t2 - t1, now() - t2);
    return p;
}

Result<bool> write_ppm(const Pixmap &p, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return fail(Err::Io, "cannot write PPM");
    fprintf(f, "P6\n%d %d\n255\n", p.w, p.h);
    fwrite(p.rgb.data(), 1, p.rgb.size(), f);
    fclose(f);
    return true;
}

}  // namespace parrocha
