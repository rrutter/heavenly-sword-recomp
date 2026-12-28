/*
 * guest_arena.h -- the POSIX guest arena for the project template.
 *
 * Every guest address maps to vm_base + address, and a good deal of the HLE
 * runs that the other way: handed a host pointer, it recovers the guest
 * address by truncating the pointer to 32 bits (GUEST_EA in
 * libs/guest_struct.h). That only works while the low 32 bits of vm_base are
 * zero, which is why the toolkit's own vm_init() (runtime/memory/vm.h) maps
 * its arena on a 4 GB boundary. A plain mmap of the arena is page aligned but
 * lands on a 4 GB boundary only by luck, and when the luck runs out nothing
 * crashes: the truncated pointer is a plausible guest address that moves with
 * every run, so writes land somewhere else in guest memory.
 *
 * guest_arena_map() therefore over-maps, keeps the 4 GB aligned window inside
 * the mapping and gives the head and tail back, as vm_init() does. The `size`
 * bytes it returns are read/write and lazily backed: only the pages a title
 * touches cost memory. mmap can release part of a mapping, so this needs no
 * retry and cannot race another allocation.
 */
#ifndef PS3RECOMP_TEMPLATE_GUEST_ARENA_H
#define PS3RECOMP_TEMPLATE_GUEST_ARENA_H

#if !defined(_WIN32)
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0   /* Linux's overcommit hint; FreeBSD (the PS5) has none */
#endif

#define GUEST_ARENA_ALIGN 0x100000000ull   /* the 32-bit guest window */

#if defined(__PROSPERO__)
/* The PS5 (measured by the summer RPCS3 port, PS5_RPCS3 util/vm_native_ps5.cpp):
 * a title's plain anonymous mappings -- PROT_NONE ones too -- are charged to
 * its small flexible budget (4 GB: ENOMEM), and libc's mprotect refuses ranges
 * the platform reserved. Guest memory is a platform virtual range instead
 * (exactly at a 4 GB boundary from 0x10_0000_0000 up), backed by direct memory
 * in 64 KiB units as it is committed (ps5platform/shm.h). */
#include <ps5platform/shm.h>
#include <ps5platform/kernel.h>
static inline int guest_arena_commit(void* addr, size_t bytes)
{
    return ps5_vrange_commit(addr, bytes, PS5_SHM_READ | PS5_SHM_WRITE) == 0 ? 0 : -1;
}
/* The first `bytes` of the arena (a multiple of 2 MiB) as ONE direct-memory
 * allocation, 2 MiB aligned, mapped in one call with 2 MiB alignment over the
 * reservation -- what large pages need -- instead of ps5_vrange_commit's
 * separately allocated 64 KiB units. Zeroed, read/write. The commit paths then
 * leave that range alone (vm.h: g_vm_premap_end). 0 on success. */
static inline int guest_arena_premap_as(uint8_t* base, size_t bytes, int protection)
{
    int64_t start = -1;
    int r = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), bytes, 0x200000,
                                          PS5_KERNEL_DIRECT_TYPE_CPU, &start);
    if (r != 0) return r;
    void* at = base;
    r = sceKernelMapDirectMemory(&at, bytes, protection,
                                 PS5_KERNEL_MAP_FIXED, start, 0x200000);
    if (r != 0 || at != (void*)base) {
        if (r == 0) sceKernelMunmap(at, bytes);
        sceKernelReleaseDirectMemory(start, bytes);
        return r ? r : -1;
    }
    memset(base, 0, bytes);   /* direct memory keeps what it held */
    return 0;
}
static inline int guest_arena_premap(uint8_t* base, size_t bytes)
{
    return guest_arena_premap_as(base, bytes, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE);
}
/* The same for memory the GPU reads as well, as the probe does it (rsx_geo_probe.c, step 1): the RSX's local memory. */
static inline int guest_arena_premap_gpu(uint8_t* base, size_t bytes)
{
    return guest_arena_premap_as(base, bytes, PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE);
}
#else
static inline int guest_arena_commit(void* addr, size_t bytes)
{
    return mprotect(addr, bytes, PROT_READ | PROT_WRITE);
}
#endif

/* Map `size` bytes of zeroed read/write memory whose base is 4 GB aligned.
 * Returns NULL on failure. Release with guest_arena_unmap(base, size). */
static inline uint8_t* guest_arena_map(uint64_t size)
{
    if (size == 0 || size > SIZE_MAX - GUEST_ARENA_ALIGN) return NULL;
    const size_t span = (size_t)(size + GUEST_ARENA_ALIGN);
    uint8_t* raw = (uint8_t*)mmap(NULL, span, PROT_NONE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (raw == MAP_FAILED) {
        fprintf(stderr, "[vm] mmap(%llu PROT_NONE) failed: errno %d (%s)\n",
                (unsigned long long)span, errno, strerror(errno));
        return NULL;
    }
    uint8_t* base = (uint8_t*)(((uintptr_t)raw + (uintptr_t)(GUEST_ARENA_ALIGN - 1u))
                               & ~(uintptr_t)(GUEST_ARENA_ALIGN - 1u));
    if (base > raw)
        munmap(raw, (size_t)(base - raw));
    if (raw + span > base + size)
        munmap(base + size, (size_t)((raw + span) - (base + size)));
    if (mprotect(base, (size_t)size, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[vm] mprotect(%llu bytes RW) failed: errno %d (%s)\n",
                (unsigned long long)size, errno, strerror(errno));
        munmap(base, (size_t)size);
        return NULL;
    }
    return base;
}

/* Reserve `size` bytes, 4 GB aligned, with NO access (nothing committed):
 * pages become read/write when first touched (main.cpp's demand commit) or
 * allocated (vm_commit). For hosts that charge a writable mapping up front --
 * a PS5 title lives inside a memory budget. FreeBSD aligns the mapping itself
 * (MAP_ALIGNED(32)); elsewhere over-reserve and trim. Failures say why. */
static inline uint8_t* guest_arena_reserve(uint64_t size)
{
    if (size == 0 || size > SIZE_MAX - GUEST_ARENA_ALIGN) return NULL;
#if defined(__PROSPERO__)
    {
        const size_t bytes = (size_t)((size + 0xFFFFu) & ~(uint64_t)0xFFFFu);   /* whole 64 KiB units */
        int last = 0;
        for (uint64_t at = 0x1000000000ull; at < 0x8000000000ull; at += GUEST_ARENA_ALIGN) {
            last = ps5_vrange_reserve_at((void*)(uintptr_t)at, bytes);
            if (last == 0) {
                fprintf(stderr, "[vm] PS5 virtual range at 0x%llx (%zu bytes)\n", (unsigned long long)at, bytes);
                return (uint8_t*)(uintptr_t)at;
            }
        }
        fprintf(stderr, "[vm] ps5_vrange_reserve_at: no 4 GB-aligned place for %zu bytes (last 0x%x)\n",
                bytes, (unsigned)last);
        return NULL;
    }
#endif
#if defined(MAP_ALIGNED)
    {
        void* p = mmap(NULL, (size_t)size, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_ALIGNED(32), -1, 0);
        if (p != MAP_FAILED) return (uint8_t*)p;
        fprintf(stderr, "[vm] mmap(%llu, MAP_ALIGNED(32)) failed: errno %d (%s); over-mapping\n",
                (unsigned long long)size, errno, strerror(errno));
    }
#endif
    const size_t span = (size_t)(size + GUEST_ARENA_ALIGN);
    uint8_t* raw = (uint8_t*)mmap(NULL, span, PROT_NONE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (raw == MAP_FAILED) {
        fprintf(stderr, "[vm] mmap(%llu PROT_NONE) failed: errno %d (%s)\n",
                (unsigned long long)span, errno, strerror(errno));
        return NULL;
    }
    uint8_t* base = (uint8_t*)(((uintptr_t)raw + (uintptr_t)(GUEST_ARENA_ALIGN - 1u))
                               & ~(uintptr_t)(GUEST_ARENA_ALIGN - 1u));
    if (base > raw)
        munmap(raw, (size_t)(base - raw));
    if (raw + span > base + size)
        munmap(base + size, (size_t)((raw + span) - (base + size)));
    return base;
}

static inline void guest_arena_unmap(uint8_t* base, uint64_t size)
{
    if (base) munmap(base, (size_t)size);
}
#endif /* !_WIN32 */

#endif /* PS3RECOMP_TEMPLATE_GUEST_ARENA_H */
