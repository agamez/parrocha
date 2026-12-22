// Dev-only driver for the retained-plan / decoded-content cache: renders page 1 at two sizes in one process.
//   scale_driver FILE.pdf [SIDE1 [SIDE2 [PREFIX]]]
// Run with PARROCHA_RETAIN=1 PARROCHA_INFLATECACHE=1 to exercise the warm path.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "api/render.hpp"
#include "doc/document.hpp"

using namespace parrocha;

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s FILE.pdf [SIDE1 [SIDE2 [PREFIX]]]\n", argv[0]);
        return 2;
    }
    const char *path = argv[1];
    const int sides[2] = {argc > 2 ? atoi(argv[2]) : 1000, argc > 3 ? atoi(argv[3]) : 4000};
    const char *prefix = argc > 4 ? argv[4] : nullptr;
    double t = now();
    auto doc = Document::open(path);
    if (!doc) {
        fprintf(stderr, "open error: %s\n", doc.error().what);
        return 1;
    }
    printf("abrir %.6fs paginas=%lld\n", now() - t, (long long)(*doc)->page_count());
    for (int k = 0; k < 2; k++) {
        t = now();
        auto pi = (*doc)->page(0);
        if (!pi) {
            fprintf(stderr, "page error: %s\n", pi.error().what);
            return 1;
        }
        auto pix = render_page(**doc, *pi, sides[k]);
        if (!pix) {
            fprintf(stderr, "render error: %s\n", pix.error().what);
            return 1;
        }
        printf("pagina side=%d %.6fs px=%dx%d\n", sides[k], now() - t, pix->w, pix->h);
        if (prefix) {
            std::string out = std::string(prefix) + "_s" + std::to_string(sides[k]) + ".ppm";
            (void)write_ppm(*pix, out.c_str());
        }
    }
    return 0;
}
