// base: the small vocabulary every layer uses. Rattle-portable subset: no exceptions, no RTTI,
// explicit results, explicit budgets, checked arithmetic.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <sys/mman.h>

#if defined(MAP_NORESERVE)
#define PARROCHA_MAP_NORESERVE MAP_NORESERVE
#else
#define PARROCHA_MAP_NORESERVE 0
#endif

namespace parrocha {

// std::fmin / std::fmax (a NaN argument yields the other one) without the libm call GCC emits for them.
template <class T> inline T fmin_i(T a, T b) { return a < b ? a : (b == b ? b : a); }
template <class T> inline T fmax_i(T a, T b) { return a > b ? a : (b == b ? b : a); }


// ---- Platform helpers (Linux and macOS, x86-64 and ARM64) ----
// The VM page size (4 KB on x86-64, 16 KB on Apple Silicon): every madvise range is aligned to it.
size_t page_size();
// Gives back [p, p + n) (page aligned, private anonymous memory) and makes it read as zero again.
// Linux guarantees that for MADV_DONTNEED; elsewhere fresh zero pages are mapped over the range.
void discard_zero(void *p, size_t n);
// Drops [p, p + n) from the resident set when convenient; the contents may survive or not, so callers must not
// read the range again (or it is a read-only file mapping, refaulted from the file).
void discard(void *p, size_t n);
// Worker threads worth using for one split of the work. On Apple Silicon only the performance cores: an even
// split that lands chunks on the slower efficiency cores finishes when they do. Elsewhere hardware_concurrency().
unsigned cpu_count();
// Called by every thread that renders (main and workers): on macOS asks for the user-interactive QoS class so
// the scheduler keeps the thread on performance cores. A no-op elsewhere.
void tune_thread();
// Timestamp for profiling traces: TSC cycles on x86-64, nanoseconds elsewhere.
uint64_t cycles();

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i32 = int32_t;
using i64 = int64_t;

// ---------------------------------------------------------------- errors

enum class Err : u8 {
    Syntax,      // malformed PDF syntax
    Range,       // a number or index out of the allowed range
    Missing,     // a required object or key is absent
    Budget,      // a resource budget (depth, ops, bytes, time) ran out
    Unsupported, // valid PDF we do not implement yet
    Io,          // file system
    Corrupt,     // compressed data is broken
};

struct Error {
    Err kind;
    const char *what;  // static string: never owns memory
};

template <class T>
using Result = std::expected<T, Error>;

inline std::unexpected<Error> fail(Err k, const char *what) { return std::unexpected(Error{k, what}); }

const char *err_name(Err k);

// Propagate an error from an expression returning Result<T>.
#define TRY(var, expr)                                  \
    auto var##_r = (expr);                              \
    if (!var##_r) return std::unexpected(var##_r.error()); \
    auto &&var = *var##_r

#define TRYV(expr)                                      \
    do {                                                \
        auto _r = (expr);                               \
        if (!_r) return std::unexpected(_r.error());    \
    } while (0)

// ---------------------------------------------------------------- checked arithmetic

inline bool add_ok(u64 a, u64 b, u64 *out) { return !__builtin_add_overflow(a, b, out); }
inline bool mul_ok(u64 a, u64 b, u64 *out) { return !__builtin_mul_overflow(a, b, out); }

// ---------------------------------------------------------------- bytes

struct Bytes {
    const u8 *p = nullptr;
    size_t n = 0;

    u8 operator[](size_t i) const { return p[i]; }
    Bytes sub(size_t off, size_t len) const {
        if (off > n) return {p + n, 0};
        if (len > n - off) len = n - off;
        return {p + off, len};
    }
    std::string_view sv() const { return {reinterpret_cast<const char *>(p), n}; }
    bool empty() const { return n == 0; }
};

// Read-only memory map of a whole file.
class MappedFile {
public:
    MappedFile() = default;
    MappedFile(const MappedFile &) = delete;
    MappedFile &operator=(const MappedFile &) = delete;
    ~MappedFile();
    Result<bool> open(const char *path);
    Bytes bytes() const { return {data_, size_}; }
    // Drops the resident pages wholly inside [off, off + n) (they refault from the file if read again).
    // outward: also the partial pages at both ends (fine for this read-only mapping: they refault).
    void release(u64 off, u64 n, bool outward = false) const;
    // Copies up to n bytes at off with pread (the pages are not mapped into this process). Returns the count.
    size_t read_at(u64 off, u8 *buf, size_t n) const;

private:
    const u8 *data_ = nullptr;
    size_t size_ = 0;
    int fd_ = -1;
};

void *lazy_table_map(size_t bytes, bool huge = false);
void lazy_table_unmap(void *p, size_t bytes);
void lazy_table_zero(void *p, size_t bytes);

// Per-object table of trivially copyable T whose all-zero bytes are the default value: one virtual
// reservation (MAP_NORESERVE), so the pages nobody writes stay unbacked. A 4 M-object file whose renderer
// touches a few thousand objects pays for those pages, not for 4 M slots.
template <class T>
class LazyTable {
public:
    LazyTable() = default;
    LazyTable(const LazyTable &) = delete;
    LazyTable &operator=(const LazyTable &) = delete;
    ~LazyTable() { unmap(); }
    size_t size() const { return n_; }
    T &operator[](size_t i) { return p_[i]; }
    const T &operator[](size_t i) const { return p_[i]; }
    void reserve(size_t) {}
    // Grows (new slots read as zero) or shrinks (dropped slots are zeroed).
    bool resize(size_t n) {
        if (n > cap_ && !grow(n)) return false;
        if (n < n_) zero(n, n_);
        n_ = n;
        return true;
    }
    void clear() { resize(0); }
    void assign_zero(size_t n) { clear(); resize(n); }
    // Dense tables read at random (xref, tree index): transparent huge pages from the next growth on, so a
    // random access does not also miss the TLB. Not for sparse tables (each touched 2 MB page is resident).
    void set_huge(bool h) { huge_ = h; }

private:
    T *p_ = nullptr;
    size_t n_ = 0, cap_ = 0;
    bool huge_ = false;
    bool grow(size_t n);
    void zero(size_t lo, size_t hi);
    void unmap();
};

template <class T>
bool LazyTable<T>::grow(size_t n) {
    // Reserve generously once (virtual only): 1.5x and at least 64 K slots, so repeated set_entry growth
    // copies rarely.
    size_t cap = std::max<size_t>({n, cap_ + cap_ / 2, size_t(1) << 16});
    T *q = static_cast<T *>(lazy_table_map(cap * sizeof(T), huge_));
    if (!q) return false;
    if (n_) std::memcpy(static_cast<void *>(q), static_cast<const void *>(p_), n_ * sizeof(T));
    unmap();
    p_ = q;
    cap_ = cap;
    return true;
}
template <class T>
void LazyTable<T>::zero(size_t lo, size_t hi) { lazy_table_zero(p_ + lo, (hi - lo) * sizeof(T)); }
template <class T>
void LazyTable<T>::unmap() { lazy_table_unmap(p_, cap_ * sizeof(T)); p_ = nullptr; cap_ = 0; }

// ---------------------------------------------------------------- budgets

// Every loop or recursion whose count comes from the input checks a budget.
struct Budget {
    u64 max_bytes = u64(16) << 30;  // decoded bytes we are willing to hold for one stream
    u32 max_depth = 256;            // nesting of forms, patterns, groups
    u64 max_objects = u64(1) << 27; // xref size cap (134 M objects)
    u64 max_tree_nodes = u64(1) << 26;
    double deadline = 0;            // absolute now() seconds; 0 = none
};

double now();  // monotonic seconds

// ---------------------------------------------------------------- misc

// Character classes (ISO 32000 7.2.3) from one table: 1 white, 2 delimiter, 0 regular.
struct CharClass {
    u8 t[256] = {};
    constexpr CharClass() {
        for (int c : {0, 9, 10, 12, 13, 32}) t[c] = 1;
        for (int c : {'(', ')', '<', '>', '[', ']', '{', '}', '/', '%'}) t[c] = 2;
    }
};
inline constexpr CharClass kCharClass{};
inline bool is_white(u8 c) { return kCharClass.t[c] == 1; }
inline bool is_delim(u8 c) { return kCharClass.t[c] == 2; }
inline bool is_regular(u8 c) { return kCharClass.t[c] == 0; }

}  // namespace parrocha
