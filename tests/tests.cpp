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

int main() {
    type4_mod_chain();
    token_pipe();
    numbers();
    lexer_numbers();
    lexer();
    inflate_tests();
    retained_plan();
    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures;
}
