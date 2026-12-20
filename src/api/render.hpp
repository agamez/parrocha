#pragma once
#include "../doc/document.hpp"

namespace parrocha {

struct Pixmap {
    int w = 0, h = 0;
    std::vector<u8> rgb;  // w*h*3, row-major, top row first
};

// Page size in device pixels with the long side at `side` (same rounding as comun.h `encajar`).
void fit(double wpt, double hpt, int side, int *w, int *h);

Result<Pixmap> render_page(Document &doc, const PageInfo &page, int side);
Result<bool> write_ppm(const Pixmap &p, const char *path);

}  // namespace parrocha
