// win_mem.cpp -- a 32-bit Windows program's address space: the 4 GB window
// at RECOMP_GUEST_BASE, VirtualAlloc's reservations and commits in it, and
// the heaps (HeapAlloc, LocalAlloc, GlobalAlloc) on top.
//
// The window is reserved inaccessible; committing a range makes it
// read-write (the lifted code never executes guest bytes). The first and
// last 64 KB are never handed out, so a null pointer faults as it would.

#include "win.h"

#include <errno.h>
#include <sys/mman.h>

namespace {

constexpr uint32_t kPage = 0x1000, kGranule = 0x10000;
constexpr uint32_t kLow = 0x10000, kHigh = 0xFFFF0000u;

enum : uint32_t {
    MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000,
    MEM_FREE = 0x10000, MEM_PRIVATE = 0x20000, MEM_IMAGE = 0x1000000, MEM_TOP_DOWN = 0x100000,
    MEM_RESET = 0x80000, PAGE_NOACCESS = 0x01, PAGE_READWRITE = 0x04,
};

struct Region {
    uint32_t base, size, protect;
    std::vector<uint8_t> committed;   // per page
    bool image;
};

std::mutex g_vlock;
std::map<uint32_t, Region> g_regions;   // by base

Region* region_at(uint32_t a) {
    auto it = g_regions.upper_bound(a);
    if (it == g_regions.begin()) return nullptr;
    --it;
    return a - it->second.base < it->second.size ? &it->second : nullptr;
}

bool host_protect(uint32_t a, uint32_t size, int prot) {
    return mprotect(G2H(a), size, prot) == 0;
}

uint32_t find_free(uint32_t size, bool top_down) {
    size = (size + kGranule - 1) & ~(kGranule - 1);
    if (!top_down) {
        uint32_t at = kLow;
        for (auto& [b, r] : g_regions) {
            uint32_t end = r.base + r.size;
            if (b >= at && b - at >= size) return at;
            uint32_t next = (end + kGranule - 1) & ~(kGranule - 1);
            if (next > at) at = next;
        }
        return kHigh - at >= size ? at : 0;
    }
    uint32_t at = kHigh;
    for (auto it = g_regions.rbegin(); it != g_regions.rend(); ++it) {
        const Region& r = it->second;
        uint32_t end = (r.base + r.size + kGranule - 1) & ~(kGranule - 1);
        if (end <= at && at - end >= size) return (at - size) & ~(kGranule - 1);
        if (r.base < at) at = r.base & ~(kGranule - 1);
    }
    return at - kLow >= size ? (at - size) & ~(kGranule - 1) : 0;
}

bool overlaps(uint32_t a, uint32_t size) {
    auto it = g_regions.lower_bound(a);
    if (it != g_regions.end() && it->second.base < a + size) return true;
    if (it != g_regions.begin()) {
        --it;
        if (it->second.base + it->second.size > a) return true;
    }
    return false;
}

} // namespace

bool win_mem_init() {
    void* want = (void*)(uintptr_t)RECOMP_GUEST_BASE;
    void* got = mmap(want, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (got != want) {
        rt_log("windows: cannot reserve the program's 4 GB at 0x%llx (%s)", (unsigned long long)RECOMP_GUEST_BASE,
               got == MAP_FAILED ? strerror(errno) : "the address is taken");
        if (got != MAP_FAILED) munmap(got, 1ull << 32);
        return false;
    }
    return true;
}

uint32_t win_vreserve(uint32_t addr, uint32_t size, bool top_down) {
    std::lock_guard<std::mutex> l(g_vlock);
    size = (size + kPage - 1) & ~(kPage - 1);
    if (size == 0) return 0;
    if (addr) {
        addr &= ~(kGranule - 1);
        if (addr < kLow || (uint64_t)addr + size > kHigh || overlaps(addr, size)) return 0;
    } else {
        addr = find_free(size, top_down);
        if (!addr) return 0;
    }
    Region r{addr, size, PAGE_READWRITE, std::vector<uint8_t>(size / kPage, 0), false};
    g_regions.emplace(addr, std::move(r));
    return addr;
}

bool win_vcommit(uint32_t addr, uint32_t size) {
    std::lock_guard<std::mutex> l(g_vlock);
    uint32_t lo = addr & ~(kPage - 1), hi = (uint32_t)(((uint64_t)addr + size + kPage - 1) & ~(uint64_t)(kPage - 1));
    Region* r = region_at(lo);
    if (!r || hi > r->base + r->size) return false;
    if (!host_protect(lo, hi - lo, PROT_READ | PROT_WRITE)) return false;
    for (uint32_t p = lo; p < hi; p += kPage) r->committed[(p - r->base) / kPage] = 1;
    return true;
}

bool win_vdecommit(uint32_t addr, uint32_t size) {
    std::lock_guard<std::mutex> l(g_vlock);
    uint32_t lo = addr & ~(kPage - 1), hi = (uint32_t)(((uint64_t)addr + size + kPage - 1) & ~(uint64_t)(kPage - 1));
    Region* r = region_at(lo);
    if (!r || hi > r->base + r->size) return false;
    madvise(G2H(lo), hi - lo, MADV_DONTNEED);
    host_protect(lo, hi - lo, PROT_NONE);
    for (uint32_t p = lo; p < hi; p += kPage) r->committed[(p - r->base) / kPage] = 0;
    return true;
}

bool win_vrelease(uint32_t base) {
    std::lock_guard<std::mutex> l(g_vlock);
    auto it = g_regions.find(base);
    if (it == g_regions.end()) return false;
    madvise(G2H(base), it->second.size, MADV_DONTNEED);
    host_protect(base, it->second.size, PROT_NONE);
    g_regions.erase(it);
    return true;
}

uint32_t win_valloc(uint32_t size) {
    uint32_t a = win_vreserve(0, size);
    if (a && !win_vcommit(a, size)) { win_vrelease(a); return 0; }
    return a;
}

/* Marks a region as a module's image, for VirtualQuery. */
void win_mark_image(uint32_t base) {
    std::lock_guard<std::mutex> l(g_vlock);
    if (Region* r = region_at(base)) r->image = true;
}

/* ── VirtualAlloc and friends ────────────────────────────────────────────── */

WINAPI_(kernel32, VirtualAlloc, 4) {
    uint32_t addr = a[0], size = a[1], type = a[2];
    if (type & MEM_RESET) return addr;
    uint32_t base = addr;
    if (type & MEM_RESERVE) {
        base = win_vreserve(addr, size, (type & MEM_TOP_DOWN) != 0);
        if (!base) { win_set_last_error(c, ERROR_NOT_ENOUGH_MEMORY); return 0; }
        if (!(type & MEM_COMMIT)) return base;
        if (!win_vcommit(base, size)) { win_vrelease(base); win_set_last_error(c, ERROR_NOT_ENOUGH_MEMORY); return 0; }
        return base;
    }
    if (type & MEM_COMMIT) {
        // With no address, MEM_COMMIT alone reserves the range as well.
        if (!addr) {
            base = win_vreserve(0, size, (type & MEM_TOP_DOWN) != 0);
            if (!base || !win_vcommit(base, size)) {
                if (base) win_vrelease(base);
                win_set_last_error(c, ERROR_NOT_ENOUGH_MEMORY);
                return 0;
            }
            return base;
        }
        // Committing pages that are already committed leaves their contents alone.
        if (!win_vcommit(addr, size)) { win_set_last_error(c, ERROR_INVALID_ADDRESS); return 0; }
        return addr & ~(kPage - 1);
    }
    win_set_last_error(c, ERROR_INVALID_PARAMETER);
    return 0;
}

WINAPI_(kernel32, VirtualFree, 3) {
    uint32_t addr = a[0], size = a[1], type = a[2];
    bool ok = type & MEM_RELEASE ? win_vrelease(addr) : type & MEM_DECOMMIT ? win_vdecommit(addr, size) : false;
    if (!ok) win_set_last_error(c, ERROR_INVALID_ADDRESS);
    return ok;
}

WINAPI_(kernel32, VirtualProtect, 4) {
    // Protection is recorded, not enforced: every committed page stays read-write.
    if (a[3]) ST32(a[3], PAGE_READWRITE);
    std::lock_guard<std::mutex> l(g_vlock);
    if (Region* r = region_at(a[0])) r->protect = a[2];
    return 1;
}

WINAPI_(kernel32, VirtualQuery, 3) {
    uint32_t addr = a[0] & ~(kPage - 1), out = a[1];
    if (a[2] < 28) return 0;
    std::lock_guard<std::mutex> l(g_vlock);
    Region* r = region_at(addr);
    uint32_t base = addr, alloc = 0, aprot = 0, size, state, prot = 0, type = 0;
    if (r) {
        alloc = r->base;
        aprot = r->protect;
        uint32_t k = (addr - r->base) / kPage;
        uint8_t st = r->committed[k];
        uint32_t n = 0;
        while (k + n < r->committed.size() && r->committed[k + n] == st) n++;
        size = n * kPage;
        state = st ? MEM_COMMIT : MEM_RESERVE;
        prot = st ? r->protect : 0;
        type = r->image ? MEM_IMAGE : MEM_PRIVATE;
    } else {
        auto it = g_regions.upper_bound(addr);
        uint32_t end = it == g_regions.end() ? kHigh : it->second.base;
        size = end > addr ? end - addr : kPage;
        state = MEM_FREE;
        prot = PAGE_NOACCESS;
    }
    ST32(out + 0, base); ST32(out + 4, alloc); ST32(out + 8, aprot); ST32(out + 12, size);
    ST32(out + 16, state); ST32(out + 20, prot); ST32(out + 24, type);
    return 28;
}

/* ── heaps ───────────────────────────────────────────────────────────────
 * A block has an 8-byte header: its size class (or kLarge) and its size.
 * Small blocks come from per-class free lists over 256 KB slabs; a large
 * one is its own committed region. Blocks are 8-byte aligned, as the
 * Windows heap's are on x86. */

namespace {

constexpr uint32_t kHeader = 8, kLarge = 0xFFFF, kMaxSmall = 32768, kSlab = 256 * 1024;
constexpr uint32_t HEAP_ZERO_MEMORY = 0x08, HEAP_REALLOC_IN_PLACE_ONLY = 0x10;

std::vector<uint32_t> g_class_size;
uint8_t g_class_of[kMaxSmall / 8 + 1];

void init_classes() {
    if (!g_class_size.empty()) return;
    for (uint32_t s = 8; s <= kMaxSmall;) {
        g_class_size.push_back(s);
        s += s < 128 ? 8 : s < 512 ? 32 : s < 2048 ? 128 : s < 8192 ? 512 : 2048;
    }
    size_t k = 0;
    for (uint32_t u = 0; u <= kMaxSmall / 8; u++) {
        while (g_class_size[k] < u * 8) k++;
        g_class_of[u] = (uint8_t)k;
    }
}

struct Heap {
    std::mutex lock;
    uint32_t handle;
    std::vector<uint32_t> free_head;   // per class, a singly linked list through the block's payload
    uint32_t bump = 0, bump_end = 0;
    std::vector<uint32_t> slabs;
};

std::mutex g_heaps_lock;
std::map<uint32_t, Heap*> g_heaps;
uint32_t g_process_heap;

Heap* heap_of(uint32_t h) {
    std::lock_guard<std::mutex> l(g_heaps_lock);
    auto it = g_heaps.find(h);
    return it == g_heaps.end() ? nullptr : it->second;
}

uint32_t heap_create() {
    init_classes();
    uint32_t h = win_valloc(kPage);   // the handle names a page of the program's own, as a real heap's does
    if (!h) return 0;
    Heap* heap = new Heap();
    heap->handle = h;
    heap->free_head.assign(g_class_size.size(), 0);
    std::lock_guard<std::mutex> l(g_heaps_lock);
    g_heaps[h] = heap;
    return h;
}

uint32_t heap_alloc(Heap* h, uint32_t size, uint32_t flags) {
    if (size > kMaxSmall) {
        uint32_t total = size + kHeader;
        uint32_t base = win_valloc(total);
        if (!base) return 0;
        ST32(base, kLarge);
        ST32(base + 4, size);
        return base + kHeader;   // fresh pages are zero
    }
    uint32_t cls = g_class_of[(size + 7) / 8];
    uint32_t p;
    {
        std::lock_guard<std::mutex> l(h->lock);
        p = h->free_head[cls];
        if (p) {
            h->free_head[cls] = LD32(p + kHeader);
        } else {
            uint32_t need = g_class_size[cls] + kHeader;
            if (h->bump + need > h->bump_end || !h->bump) {
                uint32_t slab = win_valloc(kSlab);
                if (!slab) return 0;
                h->slabs.push_back(slab);
                h->bump = slab;
                h->bump_end = slab + kSlab;
            }
            p = h->bump;
            h->bump += need;
        }
    }
    ST32(p, cls);
    ST32(p + 4, size);
    if (flags & HEAP_ZERO_MEMORY) memset(G2H(p + kHeader), 0, g_class_size[cls]);
    return p + kHeader;
}

bool heap_free(Heap* h, uint32_t p) {
    if (!p) return true;
    uint32_t hdr = p - kHeader;
    uint32_t cls = LD32(hdr);
    if (cls == kLarge) return win_vrelease(hdr);
    if (cls >= g_class_size.size()) {
        rt_log("windows: HeapFree of 0x%x, which is no heap block", p);
        return false;
    }
    std::lock_guard<std::mutex> l(h->lock);
    ST32(p, h->free_head[cls]);
    h->free_head[cls] = hdr;
    return true;
}

uint32_t block_size(uint32_t p) { return LD32(p - kHeader + 4); }
uint32_t block_capacity(uint32_t p) {
    uint32_t cls = LD32(p - kHeader);
    return cls == kLarge ? block_size(p) : g_class_size[cls];
}

uint32_t heap_realloc(Heap* h, uint32_t p, uint32_t size, uint32_t flags) {
    if (!p) return heap_alloc(h, size, flags);
    uint32_t old = block_size(p), cap = block_capacity(p);
    if (size <= cap && (LD32(p - kHeader) != kLarge || size <= old)) {
        if ((flags & HEAP_ZERO_MEMORY) && size > old) memset(G2H(p + old), 0, size - old);
        ST32(p - kHeader + 4, size);
        return p;
    }
    if (flags & HEAP_REALLOC_IN_PLACE_ONLY) return 0;
    uint32_t q = heap_alloc(h, size, flags);
    if (!q) return 0;
    memcpy(G2H(q), G2H(p), old < size ? old : size);
    heap_free(h, p);
    return q;
}

} // namespace

uint32_t win_process_heap() {
    if (!g_process_heap) g_process_heap = heap_create();
    return g_process_heap;
}

uint32_t win_alloc(uint32_t size) { return heap_alloc(heap_of(win_process_heap()), size, HEAP_ZERO_MEMORY); }
void win_free(uint32_t p) { heap_free(heap_of(win_process_heap()), p); }

WINAPI_(kernel32, GetProcessHeap, 0) { return win_process_heap(); }
WINAPI_(kernel32, HeapCreate, 3) { return heap_create(); }
WINAPI_(kernel32, HeapDestroy, 1) {
    Heap* h = heap_of(a[0]);
    if (!h || a[0] == g_process_heap) return 0;
    {
        std::lock_guard<std::mutex> l(g_heaps_lock);
        g_heaps.erase(a[0]);
    }
    for (uint32_t s : h->slabs) win_vrelease(s);
    win_vrelease(a[0]);
    delete h;
    return 1;
}
WINAPI_(kernel32, HeapAlloc, 3) {
    Heap* h = heap_of(a[0]);
    if (!h) { rt_log("windows: HeapAlloc on 0x%x, which is no heap", a[0]); return 0; }
    uint32_t p = heap_alloc(h, a[2], a[1]);
    if (!p) win_set_last_error(c, ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
WINAPI_(kernel32, HeapFree, 3) {
    Heap* h = heap_of(a[0]);
    return h && heap_free(h, a[2]);
}
WINAPI_(kernel32, HeapReAlloc, 4) {
    Heap* h = heap_of(a[0]);
    if (!h) return 0;
    uint32_t p = heap_realloc(h, a[2], a[3], a[1]);
    if (!p) win_set_last_error(c, ERROR_NOT_ENOUGH_MEMORY);
    return p;
}
WINAPI_(kernel32, HeapSize, 3) { return a[2] ? block_size(a[2]) : 0xFFFFFFFFu; }
WINAPI_(kernel32, HeapValidate, 3) { return 1; }
WINAPI_(kernel32, HeapCompact, 2) { return 0x10000; }
WINAPI_(kernel32, HeapWalk, 2) { win_set_last_error(c, ERROR_NO_MORE_ITEMS); return 0; }
WINAPI_(kernel32, HeapSetInformation, 4) { return 1; }
WINAPI_(kernel32, HeapLock, 1) { return 1; }
WINAPI_(kernel32, HeapUnlock, 1) { return 1; }

/* Local and Global memory: fixed blocks of the process heap; a moveable
 * block's handle is its address, and locking it returns that. */
WINAPI_(kernel32, LocalAlloc, 2) { return heap_alloc(heap_of(win_process_heap()), a[1], (a[0] & 0x40) ? HEAP_ZERO_MEMORY : 0); }
WINAPI_(kernel32, LocalFree, 1) { heap_free(heap_of(win_process_heap()), a[0]); return 0; }
WINAPI_(kernel32, LocalLock, 1) { return a[0]; }
WINAPI_(kernel32, LocalUnlock, 1) { return 0; }
WINAPI_(kernel32, LocalSize, 1) { return a[0] ? block_size(a[0]) : 0; }
WINAPI_(kernel32, LocalReAlloc, 3) { return heap_realloc(heap_of(win_process_heap()), a[0], a[1], (a[2] & 0x40) ? HEAP_ZERO_MEMORY : 0); }
WINAPI_(kernel32, GlobalAlloc, 2) { return heap_alloc(heap_of(win_process_heap()), a[1], (a[0] & 0x40) ? HEAP_ZERO_MEMORY : 0); }
WINAPI_(kernel32, GlobalFree, 1) { heap_free(heap_of(win_process_heap()), a[0]); return 0; }
WINAPI_(kernel32, GlobalLock, 1) { return a[0]; }
WINAPI_(kernel32, GlobalUnlock, 1) { return 1; }
WINAPI_(kernel32, GlobalSize, 1) { return a[0] ? block_size(a[0]) : 0; }
WINAPI_(kernel32, GlobalReAlloc, 3) { return heap_realloc(heap_of(win_process_heap()), a[0], a[1], (a[2] & 0x40) ? HEAP_ZERO_MEMORY : 0); }
