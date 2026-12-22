#pragma once
#include "../doc/document.hpp"
#include "../render/raster.hpp"

namespace parrocha {

struct Pixmap {
    int w = 0, h = 0;
    std::vector<u8, Canvas::NoInit<u8>> rgb;  // w*h*3, row-major, top row first (no zero fill: to_rgb8 writes every byte)
};

// Page size in device pixels with the long side at `side` (same rounding as comun.h `encajar`).
void fit(double wpt, double hpt, int side, int *w, int *h);

Result<Pixmap> render_page(Document &doc, const PageInfo &page, int side);
// Renders the pixel-aligned sub-rectangle [x0,x1) x [y0,y1) of the full-page raster at `side` (coordinates in
// full-page device pixels; clipped to the page). With PARROCHA_TILES=1 the tile path allocates only a tile-sized
// canvas and replays only the plan ops that can reach the tile; without the flag it renders the full page and
// crops (untouched default path). The result equals the crop of render_page at the same `side`.
Result<Pixmap> render_tile(Document &doc, const PageInfo &page, int side, int x0, int y0, int x1, int y1);
Result<bool> write_ppm(const Pixmap &p, const char *path);

}  // namespace parrocha
