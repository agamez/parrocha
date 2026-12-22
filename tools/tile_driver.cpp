// Dev-only driver for the tile-addressable render API (PARROCHA_TILES=1).
//   tile_driver FILE.pdf SIDE PREFIX [GRID] [NEIGHBOR_TX NEIGHBOR_TY]
// Renders the page full at SIDE, then as GRID x GRID tiles covering the full extent, reassembles them,
// writes PREFIX_full.ppm / PREFIX_tiles.ppm and reports byte identity, per-tile and total timings, and RSS.
// With NEIGHBOR_TX/TY (grid coordinates), renders that tile and its right neighbour afterward to measure the
// warm tile-pan replay times. Run with PARROCHA_INFLATECACHE=1 PARROCHA_RETAIN=1 PARROCHA_TILES=1.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/resource.h>
#include <vector>

#include "api/render.hpp"
#include "doc/document.hpp"

using namespace parrocha;

static double rss_mb() {
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return double(ru.ru_maxrss) / 1024.0;  // Linux ru_maxrss is KiB
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s FILE.pdf SIDE PREFIX [GRID [NEIGHBOR_TX NEIGHBOR_TY]]\n", argv[0]);
        return 2;
    }
    const char *path = argv[1];
    const int side = atoi(argv[2]);
    const std::string prefix = argv[3];
    const int grid = argc > 4 ? std::max(1, atoi(argv[4])) : 4;
    const int ntx = argc > 6 ? atoi(argv[5]) : -1;
    const int nty = argc > 6 ? atoi(argv[6]) : -1;
    if (getenv("PARROCHA_TILES") == nullptr) {
        fprintf(stderr, "warning: PARROCHA_TILES is not set; render_tile will use the full-render crop fallback\n");
    }
    double t0 = now();
    auto doc = Document::open(path);
    if (!doc) {
        fprintf(stderr, "open error: %s\n", doc.error().what);
        return 1;
    }
    auto page = (*doc)->page(0);
    if (!page) {
        fprintf(stderr, "page error: %s\n", page.error().what);
        return 1;
    }
    printf("open %.6fs pages=%lld\n", now() - t0, (long long)(*doc)->page_count());

    t0 = now();
    auto full = render_page(**doc, *page, side);
    const double t_full = now() - t0;
    if (!full) {
        fprintf(stderr, "full render error: %s\n", full.error().what);
        return 1;
    }
    printf("full side=%d time=%.6fs px=%dx%d\n", side, t_full, full->w, full->h);
    (void)write_ppm(*full, (prefix + "_full.ppm").c_str());

    // Full replay (warm plan) for comparison with the 16-tile assembly.
    t0 = now();
    auto full_warm = render_page(**doc, *page, side);
    const double t_full_warm = now() - t0;
    if (!full_warm) {
        fprintf(stderr, "full warm error: %s\n", full_warm.error().what);
        return 1;
    }
    printf("full_warm side=%d time=%.6fs identical=%s\n", side, t_full_warm,
           full_warm->rgb == full->rgb ? "yes" : "no");

    // Tiles covering the full extent at the same effective scale.
    std::vector<u8> reassembled(full->rgb.size(), 0);
    double t_tiles = 0;
    struct TileOut { int x0, y0, x1, y1; double t; };
    std::vector<TileOut> outs;
    for (int ty = 0; ty < grid; ty++)
        for (int tx = 0; tx < grid; tx++) {
            int x0 = tx * full->w / grid, x1 = (tx + 1) * full->w / grid;
            int y0 = ty * full->h / grid, y1 = (ty + 1) * full->h / grid;
            if (x1 <= x0 || y1 <= y0) continue;
            double tt = now();
            auto tile = render_tile(**doc, *page, side, x0, y0, x1, y1);
            double dt = now() - tt;
            if (!tile) {
                fprintf(stderr, "tile %d,%d error: %s\n", x0, y0, tile.error().what);
                return 1;
            }
            t_tiles += dt;
            outs.push_back({x0, y0, x1, y1, dt});
            printf("tile %d,%d %dx%d %.6fs\n", x0, y0, tile->w, tile->h, dt);
            for (int y = 0; y < tile->h; y++) {
                const u8 *src = tile->rgb.data() + size_t(y) * size_t(tile->w) * 3;
                u8 *dst = reassembled.data() + (size_t(y0 + y) * size_t(full->w) + size_t(x0)) * 3;
                std::copy_n(src, size_t(tile->w) * 3, dst);
            }
        }
    Pixmap asmp;
    asmp.w = full->w;
    asmp.h = full->h;
    asmp.rgb.resize(reassembled.size());
    std::copy(reassembled.begin(), reassembled.end(), asmp.rgb.begin());
    (void)write_ppm(asmp, (prefix + "_tiles.ppm").c_str());
    long diff = 0;
    int maxd = 0;
    for (size_t i = 0; i < reassembled.size(); i++) {
        int d = abs(int(reassembled[i]) - int(full->rgb[i]));
        if (d) { diff++; maxd = std::max(maxd, d); }
    }
    printf("tiles grid=%d count=%zu sum=%.6fs full=%.6fs full_warm=%.6fs bytes_diff=%ld max_diff=%d identity=%s rss_mb=%.1f\n",
           grid, outs.size(), t_tiles, t_full, t_full_warm, diff, maxd,
           diff == 0 ? "exact_byte_identity" : "differs", rss_mb());

    if (ntx >= 0 && nty >= 0) {
        for (int k = 0; k < 2; k++) {
            int x0 = (ntx + k) * full->w / grid, x1 = (ntx + k + 1) * full->w / grid;
            int y0 = nty * full->h / grid, y1 = (nty + 1) * full->h / grid;
            if (x1 <= x0 || y1 <= y0) continue;
            double tt = now();
            auto tile = render_tile(**doc, *page, side, x0, y0, x1, y1);
            double dt = now() - tt;
            if (!tile) {
                fprintf(stderr, "neighbor tile %d,%d error: %s\n", x0, y0, tile.error().what);
                return 1;
            }
            printf("pan tile%d %d,%d %dx%d %.6fs\n", k, x0, y0, tile->w, tile->h, dt);
        }
    }
    printf("peak_rss_mb=%.1f\n", rss_mb());
    return 0;
}
