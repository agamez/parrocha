#pragma once
// Minimal AArch64 code emission for the type 4 kernel compiler: an instruction buffer, the handful of
// encodings it needs (Advanced SIMD on 2 doubles, loads/stores, a counted loop), and executable memory that is
// never writable and executable at the same time (W^X).
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__aarch64__) && (defined(__APPLE__) || defined(__linux__))
#define PARROCHA_A64_JIT 1
#endif

namespace parrocha::a64 {

// Executable copy of a code buffer. Write once (at construction), then read + execute only.
class ExecMem {
public:
    explicit ExecMem(const std::vector<uint32_t> &code);
    ~ExecMem();
    ExecMem(const ExecMem &) = delete;
    ExecMem &operator=(const ExecMem &) = delete;
    bool ok() const { return p_ != nullptr; }
    const void *entry() const { return p_; }

private:
    void *p_ = nullptr;
    [[maybe_unused]] size_t n_ = 0;
};

// Encoders. V registers 0..31, X registers 0..30. All vector arithmetic is on .2D (two doubles) or .16B.
struct Asm {
    std::vector<uint32_t> w;
    void ldr_q(int t, int n, uint32_t off) { w.push_back(0x3DC00000u | (off / 16) << 10 | uint32_t(n) << 5 | uint32_t(t)); }
    void str_q(int t, int n, uint32_t off) { w.push_back(0x3D800000u | (off / 16) << 10 | uint32_t(n) << 5 | uint32_t(t)); }
    void v3(uint32_t base, int d, int n, int m) { w.push_back(base | uint32_t(m) << 16 | uint32_t(n) << 5 | uint32_t(d)); }
    void v2(uint32_t base, int d, int n) { w.push_back(base | uint32_t(n) << 5 | uint32_t(d)); }
    void fadd(int d, int n, int m) { v3(0x4E60D400u, d, n, m); }
    void fsub(int d, int n, int m) { v3(0x4EE0D400u, d, n, m); }
    void fmul(int d, int n, int m) { v3(0x6E60DC00u, d, n, m); }
    void fdiv(int d, int n, int m) { v3(0x6E60FC00u, d, n, m); }
    void fcmeq(int d, int n, int m) { v3(0x4E60E400u, d, n, m); }
    void fcmge(int d, int n, int m) { v3(0x6E60E400u, d, n, m); }
    void fcmgt(int d, int n, int m) { v3(0x6EE0E400u, d, n, m); }
    void fcmeq0(int d, int n) { v2(0x4EE0D800u, d, n); }
    void and_(int d, int n, int m) { v3(0x4E201C00u, d, n, m); }
    void orr(int d, int n, int m) { v3(0x4EA01C00u, d, n, m); }
    void bsl(int d, int n, int m) { v3(0x6E601C00u, d, n, m); }  // d = d ? n : m, bitwise
    void mvn(int d, int n) { v2(0x6E205800u, d, n); }
    void mov(int d, int n) { orr(d, n, n); }
    void fneg(int d, int n) { v2(0x6EE0F800u, d, n); }
    void fabs(int d, int n) { v2(0x4EE0F800u, d, n); }
    void fsqrt(int d, int n) { v2(0x6EE1F800u, d, n); }
    void frintm(int d, int n) { v2(0x4E619800u, d, n); }
    void frintz(int d, int n) { v2(0x4EE19800u, d, n); }
    void dup_x(int d, int x) { v2(0x4E080C00u, d, x); }
    void movz(int d, uint32_t imm16, int sh) { w.push_back(0xD2800000u | uint32_t(sh / 16) << 21 | imm16 << 5 | uint32_t(d)); }
    void movk(int d, uint32_t imm16, int sh) { w.push_back(0xF2800000u | uint32_t(sh / 16) << 21 | imm16 << 5 | uint32_t(d)); }
    void mov_imm64(int d, uint64_t v) {
        movz(d, uint32_t(v & 0xFFFF), 0);
        for (int sh = 16; sh < 64; sh += 16)
            if ((v >> sh) & 0xFFFF) movk(d, uint32_t((v >> sh) & 0xFFFF), sh);
    }
    void add_imm(int d, int n, uint32_t imm12) { w.push_back(0x91000000u | imm12 << 10 | uint32_t(n) << 5 | uint32_t(d)); }
    void subs_imm(int d, int n, uint32_t imm12) { w.push_back(0xF1000000u | imm12 << 10 | uint32_t(n) << 5 | uint32_t(d)); }
    // b.ne to the instruction at index `target` (a backward branch within 1 MiB).
    void bne_to(size_t target) {
        const int32_t off = int32_t(target) - int32_t(w.size());
        w.push_back(0x54000001u | (uint32_t(off) & 0x7FFFFu) << 5);
    }
    void ret() { w.push_back(0xD65F03C0u); }
};

}  // namespace parrocha::a64
