// PS5_GTALCS - guest memory and the guest heap.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/memory.h"

#include "core/log.h"

#include <map>
#include <mutex>

#include <cstring>

#include <sys/mman.h>
#if defined(__PROSPERO__)
#include <ps5platform/shm.h>
#endif

namespace lcs::mem {

u8* base = nullptr;

namespace {

constexpr u64 kWindow = u64(1) << 32;

// ---- HLE data area -------------------------------------------------------------------------
std::mutex g_data_lock;
gaddr g_data_top = layout::kDataBase;

// ---- guest heap ------------------------------------------------------------------------------
// Every block carries a 16-byte header just below the pointer the game sees:
//   u32 size  (usable bytes)   u32 cls (size class index, or kLarge)   u32 magic   u32 pad
// Small blocks come from per-class free lists carved out of 64 KiB slabs; large blocks from a
// first-fit free map that coalesces neighbours. One lock covers both: the game's own allocator
// (base::cMemoryManager) takes big arenas once, so libc malloc is not a hot path.
constexpr u32 kHeader = 16;
constexpr u32 kMagic = 0x4C435348;  // "HSCL"
constexpr u32 kLarge = 0xFFFF;
constexpr u32 kClasses[] = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048};
constexpr u32 kNumClasses = sizeof(kClasses) / sizeof(kClasses[0]);
constexpr u32 kSlab = 64 * 1024;

struct Header {
    u32 size, cls, magic, pad;
};

std::mutex g_heap_lock;
gaddr g_free_small[kNumClasses] = {};   // singly linked through the first word of the payload
std::map<gaddr, u32> g_free_large;       // block start (header) -> bytes, coalesced
gaddr g_heap_top = layout::kHeapBase;   // never-used space starts here
u64 g_in_use = 0;

u32 class_of(u32 size) {
    for (u32 i = 0; i < kNumClasses; ++i)
        if (size <= kClasses[i]) return i;
    return kLarge;
}

constexpr u32 round16(u32 v) { return (v + 15) & ~15u; }

#if defined(__PROSPERO__)
// On the console the window is reserved and only what is used is committed (direct memory, in
// 64 KiB units): the fixed regions at start, the heap in 1 MiB steps as its top grows.
constexpr u64 kCommitStep = 1u << 20;
u64 g_committed = layout::kHeapBase;   // heap committed up to here

bool commit(u64 from, u64 to) {
    if (ps5_vrange_commit(base + from, to - from, PROT_READ | PROT_WRITE) != 0) return false;
    std::memset(base + from, 0, to - from);   // the guest's fresh memory is zero, as on Android
    return true;
}
#endif

bool grow_to(u64 top) {  // make guest memory up to top usable; caller holds the heap lock
#if defined(__PROSPERO__)
    if (top <= g_committed) return true;
    u64 to = (top + kCommitStep - 1) & ~(kCommitStep - 1);
    if (to > layout::kHeapEnd) to = layout::kHeapEnd;
    if (!commit(g_committed, to)) {
        LOGE("mem: could not commit guest heap to 0x%llx", (unsigned long long)to);
        return false;
    }
    g_committed = to;
#else
    (void)top;
#endif
    return true;
}

gaddr carve(u32 bytes) {  // from the top of the heap; caller holds the lock
    if (u64(g_heap_top) + bytes > layout::kHeapEnd) return 0;
    if (!grow_to(u64(g_heap_top) + bytes)) return 0;
    gaddr r = g_heap_top;
    g_heap_top += bytes;
    return r;
}

gaddr large_take(u32 block) {  // block includes the header; caller holds the lock
    for (auto it = g_free_large.begin(); it != g_free_large.end(); ++it) {
        if (it->second < block) continue;
        gaddr at = it->first;
        u32 left = it->second - block;
        g_free_large.erase(it);
        if (left >= 64) g_free_large.emplace(at + block, left);
        else block += left;
        auto* h = ptr<Header>(at);
        h->size = block - kHeader;
        return at;
    }
    gaddr at = carve(block);
    if (at) ptr<Header>(at)->size = block - kHeader;
    return at;
}

void large_give(gaddr at, u32 block) {
    auto next = g_free_large.lower_bound(at);
    if (next != g_free_large.end() && at + block == next->first) {
        block += next->second;
        next = g_free_large.erase(next);
    }
    if (next != g_free_large.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == at) {
            prev->second += block;
            return;
        }
    }
    g_free_large.emplace(at, block);
}

}  // namespace

bool init() {
#if defined(__PROSPERO__)
    void* p = nullptr;
    if (ps5_vrange_reserve(kWindow, nullptr, kWindow, &p) != 0 &&
        ps5_vrange_reserve(kWindow, nullptr, 1u << 21, &p) != 0) {
        LOGE("mem: could not reserve the 4 GiB guest window");
        return false;
    }
    base = static_cast<u8*>(p);
    if (!commit(layout::kThunkBase, layout::kHeapBase)) {
        LOGE("mem: could not commit the guest's fixed regions");
        return false;
    }
#else
    void* p = mmap(nullptr, kWindow, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        LOGE("mem: could not reserve the 4 GiB guest window");
        return false;
    }
    base = static_cast<u8*>(p);
    // Everything above the null page is read-write; pages are only backed once touched.
    if (mprotect(base + layout::kThunkBase, layout::kHeapEnd - layout::kThunkBase,
                 PROT_READ | PROT_WRITE) != 0) {
        LOGE("mem: could not commit the guest window");
        return false;
    }
#endif
    LOGI("mem: guest window at %p", static_cast<void*>(base));
    return true;
}

void shutdown() {
#if defined(__PROSPERO__)
    if (base) ps5_vrange_release(base, kWindow);
#else
    if (base) munmap(base, kWindow);
#endif
    base = nullptr;
}

gaddr data_alloc(u32 size, u32 align) {
    std::lock_guard lk(g_data_lock);
    gaddr a = (g_data_top + align - 1) & ~(align - 1);
    if (a + size > layout::kDataBase + layout::kDataSize) {
        LOGE("mem: HLE data area exhausted");
        return 0;
    }
    g_data_top = a + size;
    std::memset(base + a, 0, size);
    return a;
}

gaddr data_strdup(const std::string& s) {
    gaddr a = data_alloc(u32(s.size() + 1), 4);
    std::memcpy(base + a, s.c_str(), s.size() + 1);
    return a;
}

gaddr heap_alloc(u32 size) {
    if (size == 0) size = 1;
    std::lock_guard lk(g_heap_lock);
    u32 cls = class_of(size);
    gaddr hdr;
    if (cls != kLarge) {
        if (!g_free_small[cls]) {
            u32 stride = kHeader + kClasses[cls];
            gaddr slab = carve(kSlab);
            if (!slab) return 0;
            for (u32 off = 0; off + stride <= kSlab; off += stride) {
                gaddr payload = slab + off + kHeader;
                write<u32>(payload, g_free_small[cls]);
                g_free_small[cls] = payload;
            }
        }
        gaddr payload = g_free_small[cls];
        g_free_small[cls] = read<u32>(payload);
        hdr = payload - kHeader;
        ptr<Header>(hdr)->size = kClasses[cls];
    } else {
        if (size > 0xF0000000u) return 0;
        hdr = large_take(round16(size) + kHeader);
        if (!hdr) {
            LOGE("mem: guest heap exhausted (asked for %u bytes, %llu in use)", size,
                 static_cast<unsigned long long>(g_in_use));
            return 0;
        }
    }
    auto* h = ptr<Header>(hdr);
    h->cls = cls;
    h->magic = kMagic;
    g_in_use += h->size;
    return hdr + kHeader;
}

gaddr heap_calloc(u32 n, u32 size) {
    u64 total = u64(n) * size;
    if (total > 0xFFFFFFFFull) return 0;
    gaddr p = heap_alloc(u32(total));
    if (p) std::memset(base + p, 0, total);
    return p;
}

u32 heap_usable(gaddr p) {
    if (!p) return 0;
    auto* h = ptr<Header>(p - kHeader);
    return h->magic == kMagic ? h->size : 0;
}

void heap_free(gaddr p) {
    if (!p) return;
    std::lock_guard lk(g_heap_lock);
    gaddr hdr = p - kHeader;
    auto* h = ptr<Header>(hdr);
    if (h->magic != kMagic) {
        LOGW("mem: free of a pointer the heap does not own: 0x%08x", p);
        return;
    }
    h->magic = 0;
    g_in_use -= h->size;
    if (h->cls != kLarge) {
        write<u32>(p, g_free_small[h->cls]);
        g_free_small[h->cls] = p;
    } else {
        large_give(hdr, h->size + kHeader);
    }
}

gaddr heap_realloc(gaddr p, u32 size) {
    if (!p) return heap_alloc(size);
    if (size == 0) {
        heap_free(p);
        return 0;
    }
    u32 have = heap_usable(p);
    if (have >= size && (have <= 2048 || have / 2 < size)) return p;
    gaddr n = heap_alloc(size);
    if (!n) return 0;
    std::memcpy(base + n, base + p, have < size ? have : size);
    heap_free(p);
    return n;
}

u64 heap_in_use() {
    std::lock_guard lk(g_heap_lock);
    return g_in_use;
}

}  // namespace lcs::mem
