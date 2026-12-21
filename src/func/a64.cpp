#include "a64.hpp"

#include <cstring>
#if PARROCHA_A64_JIT
#include <sys/mman.h>
#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif
#endif

namespace parrocha::a64 {

ExecMem::ExecMem(const std::vector<uint32_t> &code) {
#if PARROCHA_A64_JIT
    const size_t bytes = code.size() * sizeof(uint32_t);
    if (bytes == 0) return;
    n_ = (bytes + 16383) & ~size_t(16383);
#if defined(__APPLE__)
    // MAP_JIT memory is either writable or executable for the current thread, never both: write it with
    // protection off, then switch back before anything runs it.
    void *p = mmap(nullptr, n_, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (p == MAP_FAILED) return;
    pthread_jit_write_protect_np(0);
    std::memcpy(p, code.data(), bytes);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(p, bytes);
#else
    void *p = mmap(nullptr, n_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return;
    std::memcpy(p, code.data(), bytes);
    if (mprotect(p, n_, PROT_READ | PROT_EXEC) != 0) { munmap(p, n_); return; }
    __builtin___clear_cache(static_cast<char *>(p), static_cast<char *>(p) + bytes);
#endif
    p_ = p;
#else
    (void)code;
#endif
}

ExecMem::~ExecMem() {
#if PARROCHA_A64_JIT
    if (p_) munmap(p_, n_);
#endif
}

}  // namespace parrocha::a64
