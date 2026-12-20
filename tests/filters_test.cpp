// Standalone test for the CCITTFaxDecode and DCTDecode decoders (not wired into CMake).
//   g++ -std=c++23 -O2 -Isrc tests/filters_test.cpp src/filter/ccitt.cpp src/filter/dct.cpp -o filters_test
//   ./filters_test <dir>   (dir holds manifest.txt plus <name>.in / <name>.exp pairs)
// Manifest lines:
//   ccitt <name> <K> <Columns> <Rows> <BlackIs1> <EncodedByteAlign> <EndOfBlock> <EndOfLine>
//   jpeg  <name> <width> <height> <ncomp> <inverted>
// Without a directory it runs the built-in hand-made vectors and a fuzz pass only.
#include <cmath>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#include "filter/ccitt.hpp"
#include "filter/dct.hpp"

using namespace parrocha;

static int failures = 0;

static std::vector<u8> slurp(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void check(bool ok, const std::string &what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) failures++;
}

// Bit writer for hand-made CCITT vectors.
struct Bits {
    std::vector<u8> v;
    int n = 0;
    void put(const char *s) {
        for (; *s; s++) {
            if (n % 8 == 0) v.push_back(0);
            if (*s == '1') v.back() |= u8(0x80 >> (n % 8));
            n++;
        }
    }
};

static void hand_ccitt() {
    // G4, 16 columns: row 0 = white 5, black 6, white 5 (H mode), row 1 = same (V0 V0), row 2 = black
    // shifted right by one (VR1 VR1), then EOFB.
    Bits b;
    b.put("001");     // H
    b.put("1100");    // white 5
    b.put("0010");    // black 6
    b.put("1");       // V0 -> a1 = b1 (no more changes: b1 = 16)... see below
    // after H: a0 = 11, color white; b1 on the reference (all white) = 16 -> V0 ends the row
    b.put("1");       // row 1: V0 (a1 = b1 = 5)
    b.put("1");       //        V0 (a2 = 11)
    b.put("1");       //        V0 (end at 16)
    b.put("011");     // row 2: VR1 (6)
    b.put("011");     //        VR1 (12)
    b.put("1");       //        V0 (16)
    b.put("000000000001000000000001");
    CcittParams p;
    p.k = -1;
    p.columns = 16;
    auto r = ccitt_decode({b.v.data(), b.v.size()}, p, 1 << 20);
    // 1 = white: 11111 000000 11111 -> 0xF8 0x1F ; shifted: 111111 000000 1111 -> 0xFC 0x0F
    std::vector<u8> exp = {0xF8, 0x1F, 0xF8, 0x1F, 0xFC, 0x0F};
    check(r && *r == exp, "ccitt hand-made G4 (H, V0, VR1, EOFB)");
    p.black_is_1 = true;
    r = ccitt_decode({b.v.data(), b.v.size()}, p, 1 << 20);
    std::vector<u8> inv;
    for (u8 x : exp) inv.push_back(u8(~x));
    check(r && *r == inv, "ccitt hand-made G4 BlackIs1");

    // MH (K=0), 20 columns with EOLs: row = white 3, black 2, white 15; row = black 20 (white 0 first).
    Bits m;
    m.put("000000000001");
    m.put("1000");          // white 3
    m.put("11");            // black 2
    m.put("110101");        // white 15
    m.put("000000000001");
    m.put("00110101");      // white 0
    m.put("00001101000");   // black 20
    for (int i = 0; i < 6; i++) m.put("000000000001");  // RTC
    CcittParams q;
    q.k = 0;
    q.columns = 20;
    auto r2 = ccitt_decode({m.v.data(), m.v.size()}, q, 1 << 20);
    // 11100111 11111111 1111xxxx (pad white) ; 00000000 00000000 0000 1111
    std::vector<u8> e2 = {0xE7, 0xFF, 0xFF, 0x00, 0x00, 0x0F};
    check(r2 && *r2 == e2, "ccitt hand-made MH with EOL + RTC");

    // Pass mode: reference row has black [4,6); row 2 = P (skip b1..b2) then V0 to end -> all white.
    Bits pm;
    pm.put("001"); pm.put("1011"); pm.put("11"); pm.put("1");  // H(white 4, black 2), V0 (end)
    pm.put("0001"); pm.put("1");                                  // P, V0
    pm.put("000000000001000000000001");
    CcittParams g;
    g.k = -1;
    g.columns = 8;
    auto r3 = ccitt_decode({pm.v.data(), pm.v.size()}, g, 1 << 20);
    std::vector<u8> e3 = {0xF3, 0xFF};
    check(r3 && *r3 == e3, "ccitt hand-made G4 pass mode");
}

static void fuzz() {
    std::mt19937 rng(1234);
    size_t ok = 0, total = 0;
    for (int it = 0; it < 20000; it++) {
        std::vector<u8> d(size_t(rng() % 400));
        for (auto &x : d) x = u8(rng());
        CcittParams p;
        p.k = int(rng() % 3) - 1;
        p.columns = 1 + int(rng() % 300);
        p.rows = int(rng() % 4) == 0 ? int(rng() % 50) : 0;
        p.encoded_byte_align = rng() & 1;
        p.end_of_line = rng() & 1;
        p.end_of_block = rng() & 1;
        auto r = ccitt_decode({d.data(), d.size()}, p, 1 << 16);
        total++;
        if (r) ok++;
    }
    std::printf("ccitt fuzz: %zu/%zu random inputs decoded something, no crash\n", ok, total);
}

static void fuzz_jpeg(const std::vector<std::vector<u8>> &seeds) {
    std::mt19937 rng(99);
    size_t ok = 0, total = 0;
    for (const auto &s : seeds) {
        for (int it = 0; it < 400; it++) {
            std::vector<u8> d = s;
            int flips = 1 + int(rng() % 8);
            for (int f = 0; f < flips && !d.empty(); f++) d[rng() % d.size()] = u8(rng());
            if (rng() % 4 == 0 && !d.empty()) d.resize(rng() % d.size());
            int w, h, nc;
            auto r = dct_decode({d.data(), d.size()}, 1 << 24, &w, &h, &nc);
            total++;
            if (r) {
                ok++;
                if (r->size() != size_t(w) * size_t(h) * size_t(nc)) { std::printf("FAIL jpeg fuzz size\n"); failures++; }
            }
        }
    }
    std::printf("jpeg fuzz: %zu/%zu mutated inputs decoded, no crash\n", ok, total);
}

int main(int argc, char **argv) {
    hand_ccitt();
    fuzz();
    if (argc < 2) return failures ? 1 : 0;
    std::string dir = argv[1];
    std::ifstream man(dir + "/manifest.txt");
    std::string line;
    std::vector<std::vector<u8>> jpeg_seeds;
    while (std::getline(man, line)) {
        std::istringstream ls(line);
        std::string kind, name;
        ls >> kind >> name;
        if (kind.empty()) continue;
        auto in = slurp(dir + "/" + name + ".in");
        auto exp = slurp(dir + "/" + name + ".exp");
        if (kind == "ccitt") {
            CcittParams p;
            int bi, al, eob, eol;
            ls >> p.k >> p.columns >> p.rows >> bi >> al >> eob >> eol;
            p.black_is_1 = bi;
            p.encoded_byte_align = al;
            p.end_of_block = eob;
            p.end_of_line = eol;
            auto r = ccitt_decode({in.data(), in.size()}, p, 1 << 26);
            char buf[256];
            if (!r) {
                std::snprintf(buf, sizeof buf, "ccitt %s K=%d rows=%d: error %s", name.c_str(), p.k, p.rows, r.error().what);
                check(false, buf);
                continue;
            }
            size_t diff = 0;
            for (size_t i = 0; i < std::min(r->size(), exp.size()); i++) diff += size_t(__builtin_popcount((*r)[i] ^ exp[i]));
            std::snprintf(buf, sizeof buf, "ccitt %s K=%d rows=%d: %zu/%zu bytes, %zu differing bits", name.c_str(),
                          p.k, p.rows, r->size(), exp.size(), diff);
            check(r->size() == exp.size() && diff == 0, buf);
        } else if (kind == "jpeg") {
            int W, H, NC, inv;
            ls >> W >> H >> NC >> inv;
            jpeg_seeds.push_back(in);
            int w = 0, h = 0, nc = 0;
            auto r = dct_decode({in.data(), in.size()}, 1 << 26, &w, &h, &nc);
            char buf[320];
            if (!r) {
                std::snprintf(buf, sizeof buf, "jpeg %s: error %s", name.c_str(), r.error().what);
                check(false, buf);
                continue;
            }
            double sum = 0;
            int mx = 0;
            size_t n = std::min(r->size(), exp.size());
            for (size_t i = 0; i < n; i++) {
                int a = (*r)[i], e = inv ? 255 - exp[i] : exp[i];
                int dd = std::abs(a - e);
                sum += dd;
                mx = std::max(mx, dd);
            }
            double mean = n ? sum / double(n) : 0;
            bool ok = w == W && h == H && nc == NC && r->size() == exp.size() && mean < 1.5 && mx <= 8;
            std::snprintf(buf, sizeof buf, "jpeg %s: %dx%dx%d mean %.4f max %d", name.c_str(), w, h, nc, mean, mx);
            check(ok, buf);
        }
    }
    fuzz_jpeg(jpeg_seeds);
    std::printf("%s (%d failures)\n", failures ? "FAILED" : "ALL OK", failures);
    return failures ? 1 : 0;
}
