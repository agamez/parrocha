#include "base.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <thread>
#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#include <sys/sysctl.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#endif

namespace parrocha {

size_t page_size() {
    static const size_t pg = [] { long v = sysconf(_SC_PAGESIZE); return v > 0 ? size_t(v) : size_t(4096); }();
    return pg;
}

void discard_zero(void *p, size_t n) {
    if (!n) return;
#if defined(__linux__)
    madvise(p, n, MADV_DONTNEED);
#else
    void *m = mmap(p, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (m == MAP_FAILED) std::memset(p, 0, n);
#endif
}

void discard(void *p, size_t n) {
    if (!n) return;
#if defined(__linux__)
    madvise(p, n, MADV_DONTNEED);
#elif defined(MADV_FREE)
    madvise(p, n, MADV_FREE);
#else
    madvise(p, n, MADV_DONTNEED);
#endif
}

unsigned cpu_count() {
    static const unsigned n = [] {
        unsigned hc = std::max(1u, std::thread::hardware_concurrency());
        if (const char *e = getenv("PARROCHA_THREADS"); e && atoi(e) > 0) return unsigned(atoi(e));
#if defined(__APPLE__)
        // All cores by default; PARROCHA_PCORES=1 keeps to the performance cores.
        int p = 0;
        size_t len = sizeof p;
        if (getenv("PARROCHA_PCORES") && sysctlbyname("hw.perflevel0.logicalcpu", &p, &len, nullptr, 0) == 0 && p > 0)
            return std::min(hc, unsigned(p));
#endif
        return hc;
    }();
    return n;
}

void tune_thread() {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

uint64_t cycles() {
#if defined(__x86_64__) || defined(_M_X64)
    return __rdtsc();
#else
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

const char *err_name(Err k) {
    switch (k) {
    case Err::Syntax: return "syntax";
    case Err::Range: return "range";
    case Err::Missing: return "missing";
    case Err::Budget: return "budget";
    case Err::Unsupported: return "unsupported";
    case Err::Io: return "io";
    case Err::Corrupt: return "corrupt";
    }
    return "?";
}

double now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return double(t.tv_sec) + double(t.tv_nsec) * 1e-9;
}

MappedFile::~MappedFile() {
    if (data_ && size_) munmap(const_cast<u8 *>(data_), size_);
    if (fd_ >= 0) ::close(fd_);
}

size_t MappedFile::read_at(u64 off, u8 *buf, size_t n) const {
    if (fd_ < 0 || off >= size_) return 0;
    n = size_t(std::min<u64>(n, size_ - off));
    ssize_t r = ::pread(fd_, buf, n, off_t(off));
    return r > 0 ? size_t(r) : 0;
}

void MappedFile::release(u64 off, u64 n, bool outward) const {
    if (!data_ || off >= size_) return;
    n = std::min<u64>(n, size_ - off);
    const uintptr_t pg = page_size();
    const uintptr_t lo = reinterpret_cast<uintptr_t>(data_), hi = lo + ((size_ + pg - 1) & ~(pg - 1));
    uintptr_t p0 = (reinterpret_cast<uintptr_t>(data_ + off) + (outward ? 0 : pg - 1)) & ~(pg - 1);
    uintptr_t p1 = (reinterpret_cast<uintptr_t>(data_ + off + n) + (outward ? pg - 1 : 0)) & ~(pg - 1);
    p0 = std::max(p0, lo);
    p1 = std::min(p1, hi);
    if (p1 > p0) discard(reinterpret_cast<void *>(p0), p1 - p0);
}

Result<bool> MappedFile::open(const char *path) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(Err::Io, "cannot open file");
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        ::close(fd);
        return fail(Err::Io, "cannot stat file or file is empty");
    }
    void *m = mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (m == MAP_FAILED) { ::close(fd); return fail(Err::Io, "mmap failed"); }
    fd_ = fd;  // kept for read_at
    data_ = static_cast<const u8 *>(m);
    size_ = size_t(st.st_size);
    return true;
}

void lazy_table_unmap(void *p, size_t bytes) { if (p) munmap(p, bytes); }
void *lazy_table_map(size_t bytes, bool huge) {
    void *m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | PARROCHA_MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return nullptr;
#ifdef MADV_HUGEPAGE
    static const bool nohuge = getenv("PARROCHA_NOHUGETABLE") != nullptr;
    if (huge && !nohuge && bytes >= (size_t(8) << 20)) madvise(m, bytes, MADV_HUGEPAGE);
#else
    (void)huge;
#endif
    return m;
}
void lazy_table_zero(void *p, size_t bytes) {
    // Whole pages go back to the kernel (they read as zero again); the partial edges are cleared by hand.
    const uintptr_t pg = page_size();
    uintptr_t a = reinterpret_cast<uintptr_t>(p), b = a + bytes;
    uintptr_t p0 = (a + pg - 1) & ~(pg - 1), p1 = b & ~(pg - 1);
    if (p1 > p0) {
        std::memset(p, 0, p0 - a);
        discard_zero(reinterpret_cast<void *>(p0), p1 - p0);
        std::memset(reinterpret_cast<void *>(p1), 0, b - p1);
    } else {
        std::memset(p, 0, bytes);
    }
}

}  // namespace parrocha
