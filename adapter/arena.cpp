// pdf-arena adapter. Protocol (see pdf-arena medir/adaptadores/comun.h):
//   parrocha FILE.pdf SIDE_PX PREFIX PAGE [PAGE...]
// One JSON line per step on stdout; each page written to PREFIX_pN.ppm (not timed).
#include <cstdio>
#include <cstdlib>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <string>

#include "api/render.hpp"
#include "doc/document.hpp"

using namespace parrocha;

static void json_str(const char *s) {
    putchar('"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { putchar('\\'); putchar(c); }
        else if (c < 0x20) printf("\\u%04x", c);
        else putchar(c);
    }
    putchar('"');
}

static void ev_error(const char *step, long n, const Error &e) {
    std::string msg = std::string(err_name(e.kind)) + ": " + e.what;
    printf("{\"paso\":\"%s\"", step);
    if (n > 0) printf(",\"n\":%ld", n);
    printf(",\"error\":");
    json_str(msg.c_str());
    printf("}\n");
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s FILE SIDE_PX PREFIX PAGE [PAGE...]\n", argv[0]);
        return 2;
    }
#if defined(__GLIBC__)
    // Freed canvases, textures and masks stay in the heap for the next one: glibc would otherwise unmap every
    // block over its (dynamic) mmap threshold on free and fault its pages in again on the next allocation.
    if (!getenv("PARROCHA_MALLOC_DEFAULT")) {
        mallopt(M_MMAP_THRESHOLD, 32 << 20);
        mallopt(M_TRIM_THRESHOLD, 1 << 30);
        // Two arenas instead of one per thread (up to 8 x cores): each thread arena keeps its own freed blocks
        // resident, so peak RSS was 20-50 MB higher (cebolla 255 -> 212 MB, infinito deep page 215 -> 170 MB)
        // for no measurable speed difference.
        mallopt(M_ARENA_MAX, 2);
    }
#endif
    tune_thread();
    const char *path = argv[1], *prefix = argv[3];
    int side = atoi(argv[2]);
    printf("{\"paso\":\"motor\",\"nombre\":\"parrocha\",\"version\":\"%s\"}\n", PARROCHA_VERSION);
    fflush(stdout);

    double t = now();
    auto doc = Document::open(path);
    if (!doc) {
        ev_error("abrir", 0, doc.error());
        return 1;
    }
    Document &d = **doc;
    printf("{\"paso\":\"abrir\",\"s\":%.6f,\"paginas\":%lld}\n", now() - t, (long long)d.page_count());
    fflush(stdout);

    int failures = 0;
    for (int i = 4; i < argc; i++) {
        long n = atol(argv[i]);
        t = now();
        auto pi = d.page(n - 1);
        if (!pi) {
            ev_error("pagina", n, pi.error());
            failures++;
            continue;
        }
        auto pix = render_page(d, *pi, side);
        if (!pix) {
            ev_error("pagina", n, pix.error());
            failures++;
            continue;
        }
        printf("{\"paso\":\"pagina\",\"n\":%ld,\"s\":%.6f,\"pt\":[%.3f,%.3f],\"px\":[%d,%d]}\n", n, now() - t,
               pi->width_pt(), pi->height_pt(), pix->w, pix->h);
        fflush(stdout);
        std::string out = std::string(prefix) + "_p" + std::to_string(n) + ".ppm";
        (void)write_ppm(*pix, out.c_str());
    }
    return failures ? 1 : 0;
}
