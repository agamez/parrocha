// Unit tests (no framework). Exit code = number of failures.
#include <cmath>
#include <cstdio>

#include "../src/filter/inflate.hpp"
#include "../src/syntax/lexer.hpp"
#include "../src/content/tokpipe.hpp"
#include "../src/func/type4.hpp"
#include "../src/api/render.hpp"
#include "../src/content/interp.hpp"
#include <cstdlib>
#include <random>
#include <string>
#include <vector>
#include <unistd.h>

using namespace parrocha;

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static Bytes B(const char *s) { return {reinterpret_cast<const u8 *>(s), strlen(s)}; }

static std::vector<u8> hex(const char *h) {
    std::vector<u8> v;
    for (size_t i = 0; h[i] && h[i + 1]; i += 2) {
        auto d = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        v.push_back(u8(d(h[i]) * 16 + d(h[i + 1])));
    }
    return v;
}

static void numbers() {
    bool is_int;
    i64 iv;
    double rv;
    CHECK(parse_number(B("+.850"), &is_int, &iv, &rv) && !is_int && rv == 0.85);
    CHECK(parse_number(B("-.0"), &is_int, &iv, &rv) && !is_int && rv == 0.0 && std::signbit(rv));
    CHECK(parse_number(B("4."), &is_int, &iv, &rv) && !is_int && rv == 4.0);
    CHECK(parse_number(B("00012"), &is_int, &iv, &rv) && is_int && iv == 12);
    CHECK(parse_number(B("-17"), &is_int, &iv, &rv) && is_int && iv == -17);
    CHECK(parse_number(B("0.1"), &is_int, &iv, &rv) && rv == 0.1);
    CHECK(parse_number(B("123.456"), &is_int, &iv, &rv) && rv == 123.456);
    CHECK(parse_number(B("18446744073709551615"), &is_int, &iv, &rv) && !is_int && rv == 18446744073709551615.0);
    CHECK(!parse_number(B("+"), &is_int, &iv, &rv));
    CHECK(!parse_number(B("."), &is_int, &iv, &rv));
    CHECK(!parse_number(B("1.2.3"), &is_int, &iv, &rv));
    CHECK(!parse_number(B("1e5"), &is_int, &iv, &rv));  // not PDF syntax
}

// The lexer's fast number path (8 digits at a time) against parse_number, bit for bit, at every length and cut.
static void lexer_numbers() {
    std::mt19937 rng(99);
    const char *ends[] = {" ", "\n", "/", "[", "(", "", "%", "]"};
    for (int it = 0; it < 200000; it++) {
        std::string n;
        if (rng() % 4 == 0) n += "-+"[rng() % 2];
        int a = int(rng() % 22), b = rng() % 3 ? int(rng() % 12) : -1;
        for (int k = 0; k < a; k++) n += char('0' + rng() % 10);
        if (b >= 0) {
            n += '.';
            for (int k = 0; k < b; k++) n += char('0' + rng() % 10);
        }
        std::string src = n + ends[rng() % 8];
        Lexer lx(Bytes{reinterpret_cast<const u8 *>(src.data()), src.size()});
        Token t = lx.next();
        bool is_int = false;
        i64 iv = 0;
        double rv = 0;
        const bool ok = parse_number(Bytes{reinterpret_cast<const u8 *>(n.data()), n.size()}, &is_int, &iv, &rv);
        if (!ok) continue;  // "+", ".", "-." and the like: not numbers either way
        bool same = std::string(t.text.sv()) == n && (is_int ? t.t == Tok::Int && t.i == iv
                                                             : t.t == Tok::Real && std::memcmp(&t.r, &rv, 8) == 0);
        CHECK(same);
        if (!same) { printf("  number %s\n", n.c_str()); return; }
    }
}

static void lexer() {
    Store st;
    const char *src = "<< /Type /Page /Kids [1 0 R 2 0 R] /N#20x (a\\(b\\)c) /H <414> /R 3.5 >>";
    Lexer lx(B(src));
    Parser ps(st, lx);
    auto o = ps.object();
    CHECK(o && o->is(Kind::Dict));
    if (!o) return;
    Obj kids = st.get(*o, n_Kids);
    CHECK(kids.is(Kind::Array) && kids.a == 2 && st.array(kids)[1].is(Kind::Ref) && st.array(kids)[1].i == 2);
    Obj sp = st.get(*o, st.intern("N x"));
    CHECK(sp.is(Kind::String) && st.str(sp) == "a(b)c");
    Obj r = st.get(*o, st.intern("R"));
    CHECK(r.is(Kind::Real) && r.r == 3.5);
    // Deep nesting is refused, not a stack overflow.
    std::string deep(100000, '[');
    Lexer l2(B(deep.c_str()));
    Parser p2(st, l2);
    CHECK(!p2.object());
}

static void inflate_tests() {
    auto a = hex("78dacb48cdc9c957c8402701680308b1");
    auto r = inflate(Bytes{a.data(), a.size()}, 1 << 20);
    CHECK(r.complete && std::string(r.out.begin(), r.out.end()) == "hello hello hello hello");
    auto c = inflate(Bytes{a.data(), a.size()}, 5);  // cap
    CHECK(c.capped && c.out.size() <= 5);
    std::vector<u8> junk(1000, 0xff);
    auto j = inflate(Bytes{junk.data(), junk.size()}, 1 << 20);  // must terminate, no crash
    CHECK(!j.complete || j.out.size() < (1 << 20));
}

// TokenPipe must give exactly the sequential token stream, whatever crosses its chunk cuts. Numbers compare by
// value (the interpreter's view): the pipe may hand a run of them with the keyword after them as one OpNums token.
static std::pair<int, std::string> tok_key(const Token &t) {
    if (t.t == Tok::Int || t.t == Tok::Real) {
        char v[64];
        snprintf(v, sizeof v, "%.17g", t.t == Tok::Int ? double(t.i) : t.r);
        return {-1, v};
    }
    return {int(t.t), std::string(t.text.sv())};
}
static void token_pipe() {
    std::mt19937 rng(12345);
    const char *pieces[] = {"1 0 0 1 10.5 -3 cm\n", "/F1 12 Tf\n", "(a long\nstring (with) parens\n and more) Tj\n",
                            "% a comment\n", "<48656c6c6f> Tj\n", "[(x) -20 (y)] TJ\n", "0.25 g 1 2 3 4 re f\n",
                            "<< /K 1 >> BDC EMC\n", "q Q ", "12345678901234567890 ", "\n\n\n", "1 2 [3 4 Tj 5] 6 m\n",
                            "-.5 7 [8 ] 9 l ", "1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 c\n", "3.0 -0 +4 TL\n"};
    std::string many;  // a run of numbers too long to fuse
    for (int i = 0; i < 300; i++) many += std::to_string(i) + (i % 7 ? " " : ".5\n");
    many += "re\n";
    for (int round = 0; round < 40; round++) {
        std::string c;
        if (round % 4 == 3) c += many;
        int n = 50 + int(rng() % 400);
        for (int i = 0; i < n; i++) c += pieces[rng() % (sizeof(pieces) / sizeof(*pieces))];
        Bytes b{reinterpret_cast<const u8 *>(c.data()), c.size()};
        std::vector<std::pair<int, std::string>> seq, got;
        Lexer lx(b);
        for (Token t; (t = lx.next()).t != Tok::End;) seq.push_back(tok_key(t));
        size_t chunk = 16 + rng() % 200;
        unsigned th = 1 + rng() % 4;
        // Half the rounds reveal the bytes gradually (as the streaming inflater does).
        bool gradual = round % 2;
        std::atomic<u64> shown{gradual ? 0 : c.size()};
        std::thread feeder;
        if (gradual)
            feeder = std::thread([&] {
                for (u64 v = 0; v < c.size(); v += 37) { shown = v; std::this_thread::yield(); }
                shown = c.size();
            });
        TokenPipe::Avail av = [&](u64 upto) -> u64 {
            for (;;) {
                u64 v = shown.load();
                if (v >= upto || v == c.size()) return v;
                std::this_thread::yield();
            }
        };
        {
            TokenPipe tp(b, av, th, chunk);
            for (Token t; (t = tp.next()).t != Tok::End;) {
                if (t.t == Tok::OpNums) {
                    const double *v = tp.nums(t);
                    for (u32 k = 0; k < TokenPipe::nums_count(t); k++) {
                        Token n;
                        n.t = Tok::Real;
                        n.r = v[k];
                        got.push_back(tok_key(n));
                    }
                    t.t = Tok::Keyword;
                }
                got.push_back(tok_key(t));
            }
        }
        if (feeder.joinable()) feeder.join();
        CHECK(got == seq);
        if (got != seq) { printf("  round %d chunk %zu threads %u: %zu vs %zu tokens\n", round, chunk, th, got.size(), seq.size()); break; }
    }
}

// Type 4 runs of (b·b + K + a) mod p (the int16 Montgomery chains) against a direct evaluation.
static void type4_mod_chain() {
    std::mt19937 rng(7);
    for (int p : {4093, 16381, 101, 7919, 3}) {
        std::vector<int> K(40);
        std::string code = "{ cvi exch cvi exch\n";
        for (int &k : K) {
            k = int(rng() % 100000);
            code += "dup dup mul " + std::to_string(k) + " add 3 2 roll add " + std::to_string(p) + " mod\n";
        }
        code += std::to_string(p) + " div exch " + std::to_string(p) + " div exch }";
        const double dom[4] = {0, 2000, 0, 2000};
        auto f = compile_type4(Bytes{reinterpret_cast<const u8 *>(code.data()), code.size()}, 2, 2, dom);
        CHECK(f.has_value());
        if (!f) continue;
        Type4 &t = **f;
        for (int i = 0; i < 4; i++) t.range[i] = i & 1 ? 1 : 0;
        const int n = 1000;
        std::vector<double> in(size_t(2) * Type4::LANES), out(size_t(2) * Type4::LANES);
        for (int i = 0; i < n; i++) {
            in[size_t(i)] = double(rng() % 200000) / 100.0;
            in[size_t(Type4::LANES) + size_t(i)] = double(rng() % 200000) / 100.0;
        }
        auto s = t.make_scratch();
        t.eval(in.data(), out.data(), n, *s);
        int bad = 0;
        for (int i = 0; i < n; i++) {
            i64 a = i64(in[size_t(i)]), b = i64(in[size_t(Type4::LANES) + size_t(i)]);
            for (int k : K) {
                i64 c = (b * b + k + a) % p;
                a = b;
                b = c;
            }
            if (out[size_t(i)] != double(a) / p || out[size_t(Type4::LANES) + size_t(i)] != double(b) / p) bad++;
        }
        CHECK(bad == 0);
        if (bad) printf("  mod chain p %d: %d of %d lanes differ\n", p, bad, n);
    }
}

// A tiny two-page vector PDF (uncompressed content streams) written to a temp file.
static std::string tiny_pdf() {
    std::string c1 = "1 0 0 rg 10 10 60 60 re f\n"
                     "0 0.4 0.8 rg 100 100 80 60 re f\n"
                     "0.2 0.8 0.2 rg 30 120 m 120 180 l 170 140 l f\n";
    for (int i = 0; i < 120; i++) {
        int x = 5 + (i * 13) % 170, y = 5 + (i * 29) % 170;
        c1 += std::to_string(x) + " " + std::to_string(y) + " 7 5 re f\n";
    }
    c1 += "0 0 0 RG 2 w 5 5 m 180 170 l 180 20 l S\n";
    std::string c2 = "0.8 0 0 rg 20 20 150 150 re f\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 5 0 R /Resources << >> >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 6 0 R /Resources << >> >>");
    objs.push_back("<< /Length " + std::to_string(c1.size()) + " >>\nstream\n" + c1 + "endstream");
    objs.push_back("<< /Length " + std::to_string(c2.size()) + " >>\nstream\n" + c2 + "endstream");
    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offs;
    for (size_t i = 0; i < objs.size(); i++) {
        offs.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n";
    out += "0000000000 65535 f \n";
    for (size_t o : offs) {
        char b[32];
        snprintf(b, sizeof b, "%010zu 00000 n \n", o);
        out += b;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

static void retained_plan() {
    const std::string pdf = tiny_pdf();
    char path[] = "/tmp/parrocha_plan_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);

    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_INFLATECACHE");
    auto doc0 = Document::open(path);
    CHECK(doc0 && (*doc0)->page_count() == 2);
    if (!doc0) { unlink(path); return; }
    auto p0 = (*doc0)->page(0);
    CHECK(p0.has_value());
    if (!p0) { unlink(path); return; }
    auto off = render_page(**doc0, *p0, 64);
    CHECK(off.has_value());
    if (!off) { unlink(path); return; }
    auto off96 = render_page(**doc0, *p0, 96);
    CHECK(off96.has_value());
    if (!off96) { unlink(path); return; }

    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    auto page = (*doc)->page(0);
    CHECK(page.has_value());
    if (!page) { unlink(path); return; }
    const u64 i0 = plan_interpret_count(), r0 = plan_replay_count();
    auto first = render_page(**doc, *page, 64);
    CHECK(first.has_value());
    if (!first) { unlink(path); return; }
    CHECK(first->w == off->w && first->h == off->h && first->rgb.size() == off->rgb.size());
    CHECK(first->rgb == off->rgb);  // flags ON first render matches flags OFF
    const u64 i1 = plan_interpret_count(), r1 = plan_replay_count();
    CHECK(i1 == i0 + 1 && r1 == r0);  // first draw interpreted, no plan replay yet
    auto second = render_page(**doc, *page, 64);
    CHECK(second.has_value());
    if (!second) { unlink(path); return; }
    CHECK(second->rgb == first->rgb);  // same-scale re-render is byte-identical
    const u64 i2 = plan_interpret_count(), r2 = plan_replay_count();
    CHECK(i2 == i1 && r2 == r1 + 1);  // second draw replayed the retained plan without re-interpreting

    // Cross-scale replay: a different canvas size reuses the same scale-independent plan and produces bytes
    // identical to a fresh render at the target size (LOD, flattening and clips re-evaluated at the new scale).
    auto third = render_page(**doc, *page, 96);
    CHECK(third.has_value());
    if (!third) { unlink(path); return; }
    CHECK(third->w == off96->w && third->h == off96->h && third->rgb == off96->rgb);
    const u64 i3 = plan_interpret_count(), r3 = plan_replay_count();
    CHECK(i3 == i2 && r3 == r2 + 1);  // cross-scale draw replayed, no re-interpretation
    // Replaying back at the original size still matches the original bytes.
    auto fourth = render_page(**doc, *page, 64);
    CHECK(fourth.has_value());
    if (!fourth) { unlink(path); return; }
    CHECK(fourth->rgb == first->rgb);
    const u64 i4 = plan_interpret_count(), r4 = plan_replay_count();
    CHECK(i4 == i3 && r4 == r3 + 1);
    unlink(path);
}

// Assembles a PDF from numbered object bodies (no compression) and returns its bytes.
static std::string assemble_pdf(const std::vector<std::string> &objs) {
    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offs;
    for (size_t i = 0; i < objs.size(); i++) {
        offs.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n";
    out += "0000000000 65535 f \n";
    for (size_t o : offs) {
        char b[32];
        snprintf(b, sizeof b, "%010zu 00000 n \n", o);
        out += b;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

static std::string stream_obj(const std::string &extra, const std::string &data) {
    return "<< " + extra + " /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "endstream";
}

// Two pages sharing one Form XObject that paints fills and text.
static std::string form_pdf() {
    const std::string c1 = "q 1 0 0 1 5 5 cm /Fm1 Do Q 0 0 1 rg 120 10 60 50 re f\n";
    const std::string c2 = "0 0.6 0 rg 20 120 70 40 re f q 1 0 0 1 10 20 cm /Fm1 Do Q\n";
    const std::string fm = "q 0.8 0.2 0.1 rg 10 10 70 30 re f 0.1 0.4 0.7 rg 20 50 60 30 re f "
                           "BT /F1 12 Tf 10 82 Td (Form text) Tj ET Q\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 5 0 R "
                   "/Resources << /XObject << /Fm1 7 0 R >> >> >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 6 0 R "
                   "/Resources << /XObject << /Fm1 7 0 R >> >> >>");
    objs.push_back(stream_obj("", c1));
    objs.push_back(stream_obj("", c2));
    objs.push_back(stream_obj("/Type /XObject /Subtype /Form /BBox [0 0 100 100] "
                              "/Resources << /Font << /F1 8 0 R >> >>",
                              fm));
    objs.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    return assemble_pdf(objs);
}

// Two pages filling paths with nested tiling patterns.
static std::string pattern_pdf() {
    const std::string p1 = "/Pattern cs /P2 scn 0 0 20 20 re f 0 0.2 0.8 rg 0 0 10 10 re f\n";
    const std::string p2 = "0.9 0.1 0.2 rg 0 0 5 5 re f\n";
    const std::string c1 = "/Pattern cs /P1 scn 0 0 100 100 re f 0 0 0 rg 120 20 20 20 re f\n";
    const std::string c2 = "/Pattern cs /P1 scn 30 30 140 140 re f 1 0 0 rg 10 10 10 10 re f\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 5 0 R "
                   "/Resources << /Pattern << /P1 7 0 R >> >> >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 6 0 R "
                   "/Resources << /Pattern << /P1 7 0 R >> >> >>");
    objs.push_back(stream_obj("", c1));
    objs.push_back(stream_obj("", c2));
    objs.push_back(stream_obj("/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 2 "
                              "/BBox [0 0 20 20] /XStep 20 /YStep 20 /Matrix [1 0 0 1 0 0] "
                              "/Resources << /Pattern << /P2 8 0 R >> >>",
                              p1));
    objs.push_back(stream_obj("/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 2 "
                              "/BBox [0 0 5 5] /XStep 5 /YStep 5 /Matrix [1 0 0 1 0 0] /Resources << >>",
                              p2));
    return assemble_pdf(objs);
}

// Two pages drawing a shared 2×2 RGB image XObject.
static std::string image_pdf() {
    std::string img;
    for (int v : {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0}) img.push_back(char(v));
    const std::string c1 = "q 100 0 0 100 20 20 cm /Im1 Do Q 0 1 0 rg 0 0 20 20 re f\n";
    const std::string c2 = "q 120 0 0 80 30 40 cm /Im1 Do Q 0 0 1 rg 150 150 30 30 re f\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 5 0 R "
                   "/Resources << /XObject << /Im1 7 0 R >> >> >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 6 0 R "
                   "/Resources << /XObject << /Im1 7 0 R >> >> >>");
    objs.push_back(stream_obj("", c1));
    objs.push_back(stream_obj("", c2));
    objs.push_back(stream_obj("/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                              "/ColorSpace /DeviceRGB /BitsPerComponent 8",
                              img));
    return assemble_pdf(objs);
}

// Shared helper for the form/pattern/image retention tests: flags OFF reference at 64 and 96, then flags ON
// interprets once per page and replays each page byte-identically at the same scale and across scales.
static void retained_op_roundtrip(const std::string &pdf, const char *tag) {
    char path[] = "/tmp/parrocha_op_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    auto doc0 = Document::open(path);
    CHECK(doc0 && (*doc0)->page_count() == 2);
    if (!doc0) { unlink(path); return; }
    auto r0 = [&](int pg, int side, Pixmap *out) {
        auto pi = (*doc0)->page(pg);
        CHECK(pi.has_value());
        if (!pi) return;
        auto px = render_page(**doc0, *pi, side);
        CHECK(px.has_value());
        if (px) *out = std::move(*px);
    };
    Pixmap off0_64, off0_96, off1_64;
    r0(0, 64, &off0_64);
    r0(0, 96, &off0_96);
    r0(1, 64, &off1_64);

    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    auto p0 = (*doc)->page(0);
    auto p1 = (*doc)->page(1);
    CHECK(p0.has_value() && p1.has_value());
    if (!p0 || !p1) { unlink(path); return; }
    const u64 i0 = plan_interpret_count(), rp0 = plan_replay_count();
    auto first0 = render_page(**doc, *p0, 64);
    CHECK(first0.has_value());
    if (!first0) { unlink(path); return; }
    CHECK(first0->rgb == off0_64.rgb);
    CHECK(plan_interpret_count() == i0 + 1 && plan_replay_count() == rp0);
    auto second0 = render_page(**doc, *p0, 64);
    CHECK(second0.has_value());
    if (!second0) { unlink(path); return; }
    CHECK(second0->rgb == off0_64.rgb);
    CHECK(plan_interpret_count() == i0 + 1 && plan_replay_count() == rp0 + 1);
    auto first1 = render_page(**doc, *p1, 64);
    CHECK(first1.has_value());
    if (!first1) { unlink(path); return; }
    CHECK(first1->rgb == off1_64.rgb);
    CHECK(plan_interpret_count() == i0 + 2 && plan_replay_count() == rp0 + 1);
    auto second1 = render_page(**doc, *p1, 64);
    CHECK(second1.has_value());
    if (!second1) { unlink(path); return; }
    CHECK(second1->rgb == off1_64.rgb);
    CHECK(plan_interpret_count() == i0 + 2 && plan_replay_count() == rp0 + 2);
    auto cross0 = render_page(**doc, *p0, 96);
    CHECK(cross0.has_value());
    if (!cross0) { unlink(path); return; }
    CHECK(cross0->rgb == off0_96.rgb);
    CHECK(plan_interpret_count() == i0 + 2 && plan_replay_count() == rp0 + 3);
    (void)tag;
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_INFLATECACHE");
    unlink(path);
}

// A page with small text at the record scale (dust glyphs, no trailing PL_Flush recorded) replayed at a
// larger scale must flush the outline text batch before stopping the painter.
static void retained_dust_tail() {
    const std::string c = "BT /F1 4 Tf 10 100 Td (Hello) Tj ET\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R "
                   "/Resources << /Font << /F1 5 0 R >> >> >>");
    objs.push_back(stream_obj("", c));
    objs.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    const std::string pdf = assemble_pdf(objs);
    char path[] = "/tmp/parrocha_dust_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    auto doe = Document::open(path);
    CHECK(doe.has_value());
    if (!doe) { unlink(path); return; }
    auto pe = (*doe)->page(0);
    CHECK(pe.has_value());
    if (!pe) { unlink(path); return; }
    auto off16 = render_page(**doe, *pe, 16);
    auto off256 = render_page(**doe, *pe, 256);
    CHECK(off16.has_value() && off256.has_value());
    if (!off16 || !off256) { unlink(path); return; }
    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    auto page = (*doc)->page(0);
    CHECK(page.has_value());
    if (!page) { unlink(path); return; }
    const u64 i0 = plan_interpret_count(), r0 = plan_replay_count();
    auto first = render_page(**doc, *page, 16);
    CHECK(first.has_value());
    if (first) CHECK(first->rgb == off16->rgb);
    CHECK(plan_interpret_count() == i0 + 1 && plan_replay_count() == r0);
    auto cross = render_page(**doc, *page, 256);
    CHECK(cross.has_value());
    if (cross) CHECK(cross->rgb == off256->rgb);
    CHECK(plan_interpret_count() == i0 + 1 && plan_replay_count() == r0 + 1);
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_INFLATECACHE");
    unlink(path);
}

static void retained_form() { retained_op_roundtrip(form_pdf(), "form"); }
static void retained_pattern() { retained_op_roundtrip(pattern_pdf(), "pattern"); }
static void retained_image() { retained_op_roundtrip(image_pdf(), "image"); }

// Larger multi-page vector PDF for the cross-page plan LRU test: each page has `fills` small rects with
// distinct colours so the recorded plan has many distinct states.
static std::string multi_pdf(int npages, int fills) {
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    std::string kids = "[";
    for (int p = 0; p < npages; p++) kids += std::to_string(3 + p * 2) + " 0 R ";
    kids += "]";
    objs.push_back("<< /Type /Pages /Kids " + kids + " /Count " + std::to_string(npages) + " >>");
    for (int p = 0; p < npages; p++) {
        int cont_obj = 4 + p * 2;
        objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents " + std::to_string(cont_obj) +
                       " 0 R /Resources << >> >>");
        std::string c;
        for (int i = 0; i < fills; i++) {
            double r = double((i * 37) % 101) / 100.0, g = double((i * 53) % 103) / 102.0, b = double((i * 71) % 107) / 106.0;
            int x = 2 + (i * 13) % 190, y = 2 + (i * 29) % 190;
            char buf[160];
            snprintf(buf, sizeof buf, "%.6f %.6f %.6f rg %d %d 4 4 re f\n", r, g, b, x, y);
            c += buf;
        }
        objs.push_back("<< /Length " + std::to_string(c.size()) + " >>\nstream\n" + c + "endstream");
    }
    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offs;
    for (size_t i = 0; i < objs.size(); i++) {
        offs.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n";
    out += "0000000000 65535 f \n";
    for (size_t o : offs) {
        char b[32];
        snprintf(b, sizeof b, "%010zu 00000 n \n", o);
        out += b;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";
    return out;
}

static void tile_render() {
    const std::string pdf = tiny_pdf();
    char path[] = "/tmp/parrocha_tile_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    auto crop_eq = [](const Pixmap &full, const Pixmap &tile, int x0, int y0) {
        if (tile.w<=0 || tile.h<=0) return false;
        for (int y = 0; y < tile.h; y++)
            for (int x = 0; x < tile.w; x++)
                for (int k = 0; k < 3; k++)
                    if (tile.rgb[(size_t(y) * tile.w + x) * 3 + k] != full.rgb[(size_t(y0 + y) * full.w + (x0 + x)) * 3 + k])
                        return false;
        return true;
    };
    // Flags OFF reference.
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    auto doe = Document::open(path);
    CHECK(doe && doe->get() != nullptr);
    if (!doe) { unlink(path); return; }
    auto pe = (*doe)->page(0);
    CHECK(pe.has_value());
    if (!pe) { unlink(path); return; }
    auto off = render_page(**doe, *pe, 64);
    CHECK(off.has_value());
    if (!off) { unlink(path); return; }

    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    setenv("PARROCHA_TILES", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    auto page = (*doc)->page(0);
    CHECK(page.has_value());
    if (!page) { unlink(path); return; }
    auto full = render_page(**doc, *page, 64);
    CHECK(full.has_value());
    if (!full) { unlink(path); return; }
    CHECK(full->rgb == off->rgb);
    auto tile = render_tile(**doc, *page, 64, 17, 23, 57, 51);
    CHECK(tile.has_value());
    if (!tile) { unlink(path); return; }
    CHECK(tile->w == 40 && tile->h == 28);
    CHECK(crop_eq(*full, *tile, 17, 23));
    // Tile-addressable replay: a 4x4 grid of tiles reassembles byte-identically to the full render.
    {
        std::vector<u8> asmp(size_t(full->w) * size_t(full->h) * 3, 0);
        int count = 0;
        for (int ty = 0; ty < 4; ty++)
            for (int tx = 0; tx < 4; tx++) {
                int x0 = tx * full->w / 4, x1 = (tx + 1) * full->w / 4;
                int y0 = ty * full->h / 4, y1 = (ty + 1) * full->h / 4;
                if (x1 <= x0 || y1 <= y0) continue;
                auto t = render_tile(**doc, *page, 64, x0, y0, x1, y1);
                CHECK(t.has_value());
                if (!t) continue;
                CHECK(crop_eq(*full, *t, x0, y0));
                for (int y = 0; y < t->h; y++)
                    for (int x = 0; x < t->w; x++)
                        for (int k = 0; k < 3; k++)
                            asmp[(size_t(y0 + y) * full->w + (x0 + x)) * 3 + k] =
                                t->rgb[(size_t(y) * t->w + x) * 3 + k];
                count++;
            }
        CHECK(count >= 4);
        CHECK(asmp == std::vector<u8>(full->rgb.begin(), full->rgb.end()));
    }
    // TILES off: render_tile falls back to full-page crop and matches too.
    unsetenv("PARROCHA_TILES");
    auto tile_off = render_tile(**doc, *page, 64, 17, 23, 57, 51);
    CHECK(tile_off.has_value());
    if (tile_off) CHECK(crop_eq(*full, *tile_off, 17, 23));
    setenv("PARROCHA_TILES", "1", 1);

    // Fresh document: tile-first records the plan once, and a subsequent full render agrees.
    auto doc2 = Document::open(path);
    CHECK(doc2.has_value());
    if (doc2) {
        auto page2 = (*doc2)->page(0);
        CHECK(page2.has_value());
        if (page2) {
            auto t2 = render_tile(**doc2, *page2, 64, 17, 23, 57, 51);
            CHECK(t2.has_value());
            if (t2) {
                auto f2 = render_page(**doc2, *page2, 64);
                CHECK(f2.has_value());
                if (f2) {
                    CHECK(crop_eq(*f2, *t2, 17, 23));
                    CHECK(f2->rgb == off->rgb);
                }
            }
        }
    }
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_PLAN_MB");
    unlink(path);
}

// Tall overlapping triangles across a tile boundary: a culled middle fill of another colour (page 0) and a
// culled middle fill of the same colour (page 1) must not change the Canvas colour-run boundaries.
static std::string tri_run_pdf() {
    auto tri = [](double x0, double x1) {
        char b[160];
        snprintf(b, sizeof b, "%.3f 0 m %.3f 0 l %.3f 100 l h f\n", x0, x1, (x0 + x1) * 0.5);
        return std::string(b);
    };
    const std::string c1 = "1 0 0 rg\n" + tri(30, 90) + "0 0 1 rg\n" + tri(5, 40) + "1 0 0 rg\n" + tri(45, 100);
    const std::string c2 = "1 0 0 rg\n" + tri(30, 90) + tri(5, 40) + tri(45, 100);
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 5 0 R /Resources << >> >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 6 0 R /Resources << >> >>");
    objs.push_back(stream_obj("", c1));
    objs.push_back(stream_obj("", c2));
    return assemble_pdf(objs);
}

// A page whose stream is a nested-clip candidate (large content, >= 8 clips, no Q/BT/Do/sh/gs early). The
// nested renderer (4x4 sampling) draws it differently from the normal area-coverage interpreter.
static std::string nested_pdf() {
    std::string c;
    char b[256];
    for (int i = 0; i < 10; i++) {
        double x = 5 + i * 0.7, y = 4 + i * 0.9;
        snprintf(b, sizeof b, "%.3f %.3f m %.3f %.3f l %.3f %.3f l %.3f %.3f l h W n\n", x, y, 95 - i * 0.5,
                 10.0 + i, 90 - i * 0.3, 96 - i * 0.7, 12 + i * 0.4, 88 - i * 0.6);
        c += b;
    }
    c += "0 0 1 rg 0 0 100 100 re f\n0.5 0 0.5 rg 0 0 100 100 re f\n%";
    c.append(61000, 'x');
    c += "\n";
    std::vector<std::string> objs;
    objs.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objs.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objs.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R /Resources << >> >>");
    objs.push_back(stream_obj("", c));
    return assemble_pdf(objs);
}

static void tile_run_bands() {
    const std::string pdf = tri_run_pdf();
    char path[] = "/tmp/parrocha_runband_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    auto crop_eq = [](const Pixmap &full, const Pixmap &tile, int x0, int y0) {
        for (int y = 0; y < tile.h; y++)
            for (int x = 0; x < tile.w; x++)
                for (int k = 0; k < 3; k++)
                    if (tile.rgb[(size_t(y) * tile.w + x) * 3 + k] != full.rgb[(size_t(y0 + y) * full.w + (x0 + x)) * 3 + k])
                        return false;
        return true;
    };
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    setenv("PARROCHA_TILES", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    for (int pg = 0; pg < 2; pg++) {
        auto pi = (*doc)->page(pg);
        CHECK(pi.has_value());
        if (!pi) continue;
        auto full = render_page(**doc, *pi, 64);
        CHECK(full.has_value());
        if (!full) continue;
        for (int ty = 0; ty < 2; ty++)
            for (int tx = 0; tx < 2; tx++) {
                int x0 = tx * full->w / 2, x1 = (tx + 1) * full->w / 2;
                int y0 = ty * full->h / 2, y1 = (ty + 1) * full->h / 2;
                auto t = render_tile(**doc, *pi, 64, x0, y0, x1, y1);
                CHECK(t.has_value());
                if (t) CHECK(crop_eq(*full, *t, x0, y0));
            }
    }
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_INFLATECACHE");
    unlink(path);
}

static void tile_nested() {
    const std::string pdf = nested_pdf();
    char path[] = "/tmp/parrocha_nested_tile_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    auto doe = Document::open(path);
    CHECK(doe.has_value());
    if (!doe) { unlink(path); return; }
    auto pe = (*doe)->page(0);
    CHECK(pe.has_value());
    if (!pe) { unlink(path); return; }
    auto ref = render_page(**doe, *pe, 64);
    CHECK(ref.has_value());
    if (!ref) { unlink(path); return; }
    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    setenv("PARROCHA_TILES", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    auto page = (*doc)->page(0);
    CHECK(page.has_value());
    if (!page) { unlink(path); return; }
    // Tile-first must not record a plan for a nested-clip page (the full path would replay it instead of
    // running the nested renderer) and tiles must equal the nested full-page crop byte for byte.
    auto tile = render_tile(**doc, *page, 64, 17, 23, 57, 51);
    CHECK(tile.has_value());
    if (!tile) { unlink(path); return; }
    CHECK((*doc)->plan_page_count() == 0);
    for (int y = 0; y < tile->h; y++)
        for (int x = 0; x < tile->w; x++)
            for (int k = 0; k < 3; k++)
                CHECK(tile->rgb[(size_t(y) * tile->w + x) * 3 + k] ==
                      ref->rgb[(size_t(23 + y) * ref->w + (17 + x)) * 3 + k]);
    auto full = render_page(**doc, *page, 64);
    CHECK(full.has_value());
    if (full) CHECK(full->rgb == ref->rgb);
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_INFLATECACHE");
    unlink(path);
}

static void plan_lru() {
    const int npages = 4, fills = 1200;  // ~284 KB plan/page: 3 fit in 1 MiB, 4th forces eviction
    const std::string pdf = multi_pdf(npages, fills);
    char path[] = "/tmp/parrocha_lru_test_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(write(fd, pdf.data(), pdf.size()) == ssize_t(pdf.size()));
    close(fd);
    unsetenv("PARROCHA_RETAIN");
    unsetenv("PARROCHA_TILES");
    unsetenv("PARROCHA_INFLATECACHE");
    unsetenv("PARROCHA_PLAN_MB");
    auto doe = Document::open(path);
    CHECK(doe && doe->get() != nullptr);
    if (!doe) { unlink(path); return; }
    std::vector<Pixmap> refs(npages);
    for (int i = 0; i < npages; i++) {
        auto pi = (*doe)->page(i);
        CHECK(pi.has_value());
        if (!pi) { unlink(path); return; }
        auto px = render_page(**doe, *pi, 64);
        CHECK(px.has_value());
        if (!px) { unlink(path); return; }
        refs[size_t(i)] = std::move(*px);
    }
    setenv("PARROCHA_RETAIN", "1", 1);
    setenv("PARROCHA_INFLATECACHE", "1", 1);
    setenv("PARROCHA_PLAN_MB", "1", 1);
    auto doc = Document::open(path);
    CHECK(doc.has_value());
    if (!doc) { unlink(path); return; }
    const size_t budget = size_t(1) << 20;
    auto render_p = [&](int pg, const Pixmap &ref) -> bool {
        auto pi = (*doc)->page(pg);
        CHECK(pi.has_value());
        if (!pi) return false;
        auto px = render_page(**doc, *pi, 64);
        CHECK(px.has_value());
        if (!px) return false;
        CHECK(px->rgb == ref.rgb);
        CHECK((*doc)->plan_cache_bytes() <= budget);
        return true;
    };
    // Pages 0..2 fit (3 * ~284 KB < 1 MiB): no eviction yet.
    for (int i = 0; i < 3; i++)
        if (!render_p(i, refs[size_t(i)])) { unlink(path); return; }
    CHECK((*doc)->plan_eviction_count() == 0);
    CHECK((*doc)->plan_page_count() == 3);
    // Replaying page 0 touches it (MRU) and reuses its retained plan.
    const u64 r0 = plan_replay_count(), i0 = plan_interpret_count();
    if (!render_p(0, refs[0])) { unlink(path); return; }
    CHECK(plan_replay_count() == r0 + 1 && plan_interpret_count() == i0);
    // Page 3 forces eviction of the LRU page (page 1), keeping touched page 0.
    if (!render_p(3, refs[3])) { unlink(path); return; }
    CHECK((*doc)->plan_eviction_count() == 1);
    CHECK((*doc)->plan_page_count() == 3);
    const u64 r1 = plan_replay_count(), i1 = plan_interpret_count();
    if (!render_p(0, refs[0])) { unlink(path); return; }
    CHECK(plan_replay_count() == r1 + 1 && plan_interpret_count() == i1);  // page 0 survived (touched)
    // Evicted page 1 is re-recorded on demand and remains byte-identical.
    const u64 r2 = plan_replay_count(), i2 = plan_interpret_count();
    if (!render_p(1, refs[1])) { unlink(path); return; }
    CHECK(plan_interpret_count() == i2 + 1);
    CHECK((*doc)->plan_eviction_count() == 2);
    (void)r2;
    unsetenv("PARROCHA_PLAN_MB");
    unsetenv("PARROCHA_TILES");
    unlink(path);
}

int main() {
    type4_mod_chain();
    token_pipe();
    numbers();
    lexer_numbers();
    lexer();
    inflate_tests();
    retained_plan();
    retained_dust_tail();
    retained_form();
    retained_pattern();
    retained_image();
    tile_render();
    tile_run_bands();
    tile_nested();
    plan_lru();
    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures;
}
