/*
 * TermmiK
 * Copyright (C) 2026 SfymmiK
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * TermmiK's allocator: mmap'd chunks carved into 16-byte aligned blocks.
 *
 * Small blocks live in exact-fit size classes, larger ones on a LIFO list;
 * physical neighbour links make coalescing O(1) without ever crossing a chunk
 * boundary, and only whole free chunks are unmapped. Magic-checked headers and
 * registry validation turn a wild or repeated free into a diagnostic.
 * TERMMIK_LIBC_MALLOC builds against libc instead (ASan/valgrind).
 */

#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "alloc.h"

#ifdef TERMMIK_LIBC_MALLOC

#include <stdlib.h>

void *my_malloc(size_t size) { return malloc(size); }
void *my_calloc(size_t nmemb, size_t size) { return calloc(nmemb, size); }
void *my_realloc(void *ptr, size_t size) { return realloc(ptr, size); }
void my_free(void *ptr) { free(ptr); }

void my_print(const char *str) {
    if (!str) return;
    size_t len = 0;
    while (str[len]) len++;
    if (len) (void)!write(STDERR_FILENO, str, len);
}

#else // TERMMIK_LIBC_MALLOC

#define BLOCK_MAGIC 0x544D4B42u // "TMBK"
#define DEAD_MAGIC  0x544D4B44u // "TMBD" — written over a merged-away header
#define CHUNK_MAGIC 0x544D4B43u // "TMBC"

#define ALIGN16(x)     (((x) + 15u) & ~(size_t)15)
#define SMALL_MAX      ((size_t)512)
#define NUM_BINS       (SMALL_MAX / 16)
#define MIN_PAYLOAD    ((size_t)16)
// Payload a leftover must be able to carry to be worth splitting off.
#define MIN_SPLIT      (sizeof(Block) + MIN_PAYLOAD)
#define MIN_CHUNK      ((size_t)64 * 1024)
#define PAGE_SIZE_     ((size_t)4096)

#define FLAG_FREE      (1u << 0)
#define FLAG_ZEROED    (1u << 1)

typedef struct Block {
    uint32_t magic;  // BLOCK_MAGIC while this header describes a block
    uint16_t flags;  // FLAG_FREE / FLAG_ZEROED
    uint16_t bin;    // size-class index while free (0xFFFF = large or in use)
    size_t size;     // payload bytes, multiple of 16

    struct Block *phys_next;  // physical neighbours inside the chunk
    struct Block *phys_prev;
} Block;

// Free-list links live in the payload of a free block (it has at least
// MIN_PAYLOAD bytes, which is exactly two pointers), so every allocation only
// pays for the 32-byte header above.
typedef struct FreeLinks {
    struct Block *next;
    struct Block *prev;
} FreeLinks;

typedef struct Chunk {
    uint32_t magic;
    uint32_t pad;
    size_t map_len;   // bytes returned by mmap
    Block *first;     // first block, right after this header
    uint64_t pad2;    // keeps the header a multiple of 16 bytes
} Chunk;

// Payload alignment depends on both headers being a multiple of 16 bytes.
_Static_assert(sizeof(Block) % 16 == 0, "Block header must keep payloads 16-byte aligned");
_Static_assert(sizeof(Chunk) % 16 == 0, "Chunk header must keep payloads 16-byte aligned");

// Chunk registry, kept sorted by address so a lookup is a binary search with
// good locality. It has to run on every free()/realloc(), so a linked list
// would cost more the longer the session goes on.
#define CHUNK_MAX 4096
static Chunk *chunk_tab[CHUNK_MAX];
static int chunk_count = 0;

static Block *bins[NUM_BINS];    // exact-fit small free blocks
static Block *large_free = NULL; // LIFO, size > SMALL_MAX

static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;

static void allocator_lock(void)   { pthread_mutex_lock(&alloc_lock); }
static void allocator_unlock(void) { pthread_mutex_unlock(&alloc_lock); }

void my_print(const char *str) {
    if (!str) return;
    size_t len = 0;
    while (str[len]) len++;
    if (len) (void)!write(STDERR_FILENO, str, len);
}

// A bad free() must never take the process down, but it is worth saying out
// loud: it is a bug in the caller, not in the heap.
static void warn(const char *what) {
    my_print("TermmiK: allocator: ");
    my_print(what);
    my_print("\n");
}

// ---------------------------------------------------------------------------
// Free lists (caller holds the lock)
// ---------------------------------------------------------------------------

static FreeLinks *links_of(Block *block) {
    return (FreeLinks *)((char *)block + sizeof(Block));
}

static int bin_for(size_t size) {
    if (size < MIN_PAYLOAD || size > SMALL_MAX) return -1;
    return (int)(size / 16) - 1;
}

static void free_list_insert(Block *block) {
    FreeLinks *l = links_of(block);
    int b = bin_for(block->size);
    block->flags |= FLAG_FREE;
    l->prev = NULL;
    if (b >= 0) {
        // Exact-fit class: push at the head, pop at the head.
        block->bin = (uint16_t)b;
        l->next = bins[b];
        if (bins[b]) links_of(bins[b])->prev = block;
        bins[b] = block;
    } else {
        // Newest first: coalescing uses the physical links, so a head insert
        // keeps both directions O(1).
        block->bin = 0xFFFF;
        l->next = large_free;
        if (large_free) links_of(large_free)->prev = block;
        large_free = block;
    }
}

static void free_list_remove(Block *block) {
    if (!(block->flags & FLAG_FREE)) return;
    FreeLinks *l = links_of(block);
    if (l->prev) links_of(l->prev)->next = l->next;
    else if (block->bin < NUM_BINS) bins[block->bin] = l->next;
    else large_free = l->next;
    if (l->next) links_of(l->next)->prev = l->prev;
    l->next = l->prev = NULL;
    block->flags &= ~FLAG_FREE;
    block->bin = 0xFFFF;
}

// ---------------------------------------------------------------------------
// Chunks
// ---------------------------------------------------------------------------

static int in_chunk(const Chunk *chunk, const Block *block) {
    const char *lo = (const char *)chunk + sizeof(Chunk);
    const char *hi = (const char *)chunk + chunk->map_len;
    return (const char *)block >= lo && (const char *)block < hi;
}

// Index of the first chunk whose base address is above `addr`.
static int chunk_lower_bound(const void *addr) {
    int lo = 0, hi = chunk_count;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if ((const char *)chunk_tab[mid] < (const char *)addr) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// The chunk containing `block`, or NULL when the pointer is not from this heap.
// The last answer is cached first; the sorted table only answers on a miss.
static Chunk *last_chunk = NULL;

static Chunk *chunk_of(const Block *block) {
    Chunk *c = last_chunk;
    if (c && c->magic == CHUNK_MAGIC && in_chunk(c, block)) return c;
    int i = chunk_lower_bound(block) - 1;
    if (i < 0) return NULL;
    c = chunk_tab[i];
    if (c->magic != CHUNK_MAGIC || !in_chunk(c, block)) return NULL;
    last_chunk = c;
    return c;
}

static int chunk_register(Chunk *chunk) {
    if (chunk_count >= CHUNK_MAX) return 0;
    int at = chunk_lower_bound(chunk);
    memmove(&chunk_tab[at + 1], &chunk_tab[at], sizeof(chunk_tab[0]) * (size_t)(chunk_count - at));
    chunk_tab[at] = chunk;
    chunk_count++;
    chunk->magic = CHUNK_MAGIC;
    return 1;
}

static void chunk_unregister(Chunk *chunk) {
    int at = chunk_lower_bound(chunk);
    if (at < chunk_count && chunk_tab[at] == chunk) {
        memmove(&chunk_tab[at], &chunk_tab[at + 1], sizeof(chunk_tab[0]) * (size_t)(chunk_count - at - 1));
        chunk_count--;
    }
    if (last_chunk == chunk) last_chunk = NULL;
    chunk->magic = 0;
}

// Fresh memory: one block covering the whole chunk payload.
static Block *chunk_first_block(Chunk *chunk) {
    Block *block = (Block *)((char *)chunk + sizeof(Chunk));
    size_t payload = chunk->map_len - sizeof(Chunk) - sizeof(Block);
    payload = ALIGN16(payload);
    block->magic = BLOCK_MAGIC;
    block->flags = 0;
    block->bin = 0xFFFF;
    block->size = payload;
    block->phys_next = NULL;
    block->phys_prev = NULL;
    chunk->first = block;
    return block;
}

static Chunk *chunk_new(size_t need) {
    size_t map_len = sizeof(Chunk) + sizeof(Block) + ALIGN16(need);
    map_len = (map_len + (PAGE_SIZE_ - 1)) & ~(PAGE_SIZE_ - 1);
    if (map_len < MIN_CHUNK) map_len = MIN_CHUNK;

    void *mem = mmap(NULL, map_len, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;

    Chunk *chunk = (Chunk *)mem;
    chunk->pad = 0;
    chunk->map_len = map_len;
    chunk->first = NULL;
    chunk->pad2 = 0;
    if (!chunk_register(chunk)) {
        munmap(chunk, map_len); // registry full: fail the allocation, not the heap
        return NULL;
    }
    return chunk;
}

// ---------------------------------------------------------------------------
// Validation: prove a pointer came from here before trusting its header.
// ---------------------------------------------------------------------------

static Block *checked_block(void *ptr, Chunk **out_chunk, const char *who) {
    if (!ptr) return NULL;
    if (((uintptr_t)ptr & 15u) != 0) { warn(who); return NULL; }
    Block *block = (Block *)((char *)ptr - sizeof(Block));
    Chunk *chunk = chunk_of(block);
    if (!chunk) { warn(who); return NULL; }
    if (out_chunk) *out_chunk = chunk;
    if (block->magic != BLOCK_MAGIC) { warn(who); return NULL; }
    if (block->size < MIN_PAYLOAD || (block->size & 15u) != 0) { warn(who); return NULL; }
    const char *end = (const char *)block + sizeof(Block) + block->size;
    if (end > (const char *)chunk + chunk->map_len) { warn(who); return NULL; }
    return block;
}

// ---------------------------------------------------------------------------
// Splitting and merging (caller holds the lock)
// ---------------------------------------------------------------------------

// Cut `block` down to `size` payload bytes; the remainder is filed as free.
static void split_block(Block *block, size_t size) {
    Block *rest = (Block *)((char *)block + sizeof(Block) + size);
    rest->magic = BLOCK_MAGIC;
    rest->flags = block->flags & FLAG_ZEROED;
    rest->bin = 0xFFFF;
    rest->size = block->size - size - sizeof(Block);
    rest->phys_next = block->phys_next;
    rest->phys_prev = block;
    if (block->phys_next) block->phys_next->phys_prev = rest;
    block->phys_next = rest;
    block->size = size;
    free_list_insert(rest);
}

// Merge the free successor of `block` into it. The caller owns `block`
// (allocated, or about to be filed) and files it afterwards.
static void absorb_next(Block *block, Chunk *chunk) {
    Block *next = block->phys_next;
    if (!next || !in_chunk(chunk, next)) return;
    if (next->magic != BLOCK_MAGIC || !(next->flags & FLAG_FREE)) return;
    if ((char *)block + sizeof(Block) + block->size != (char *)next) return;

    int zeroed = (block->flags & FLAG_ZEROED) && (next->flags & FLAG_ZEROED);
    free_list_remove(next);
    block->size += sizeof(Block) + next->size;
    block->phys_next = next->phys_next;
    if (next->phys_next) next->phys_next->phys_prev = block;
    next->magic = DEAD_MAGIC;
    if (zeroed) block->flags |= FLAG_ZEROED;
    else block->flags &= ~FLAG_ZEROED;
}

// Merge the free successor into a *free* block and refile it, so the size class
// it sits in always matches the size it ended up with.
static void refile_after_merge(Block *block, Chunk *chunk) {
    free_list_remove(block);
    absorb_next(block, chunk);
    free_list_insert(block);
}

// ---------------------------------------------------------------------------
// Allocation
// ---------------------------------------------------------------------------

// Takes a free block, trims it to `size`, hands it out, and reports whether
// the payload is still known to be all zeroes.
static void *take_block(Block *block, size_t size, int *was_zeroed) {
    int zeroed = (block->flags & FLAG_ZEROED) != 0;
    free_list_remove(block);
    if (block->size >= size + MIN_SPLIT) split_block(block, size);
    block->flags &= ~FLAG_ZEROED; // ownership passes to the caller
    if (was_zeroed) *was_zeroed = zeroed;
    return (char *)block + sizeof(Block);
}

static void *alloc_locked(size_t size, int *was_zeroed) {
    // 1. Exact-fit class first: the common case costs one list pop.
    int b = bin_for(size);
    if (b >= 0 && bins[b]) return take_block(bins[b], size, was_zeroed);

    // 2. Any larger class block (leftover of an earlier split). Only classes
    //    above the request qualify: a bin never holds a block below its class.
    for (int probe = (b >= 0) ? b + 1 : (int)NUM_BINS; probe < (int)NUM_BINS; probe++) {
        if (bins[probe]) return take_block(bins[probe], size, was_zeroed);
    }

    // 3. The large free list (newest first), first fit.
    for (Block *block = large_free; block; block = links_of(block)->next) {
        if (block->size < size) continue;
        return take_block(block, size, was_zeroed);
    }

    // 4. Nothing reusable: map a new chunk and split the requested block off.
    Chunk *chunk = chunk_new(size);
    if (!chunk) return NULL;
    Block *block = chunk_first_block(chunk);
    return take_block(block, size, was_zeroed);
}

static void *alloc_internal(size_t size, int *was_zeroed) {
    // Zero-byte requests still get a unique, freeable block (like libc), so
    // callers that forget to check for NULL cannot dereference NULL.
    if (size == 0) size = 1;
    if (size > SIZE_MAX - 15 - sizeof(Block) - sizeof(Chunk)) return NULL;
    size = ALIGN16(size);
    if (size < MIN_PAYLOAD) size = MIN_PAYLOAD;

    allocator_lock();
    void *ptr = alloc_locked(size, was_zeroed);
    allocator_unlock();
    return ptr;
}

void *my_malloc(size_t size) {
    return alloc_internal(size, NULL);
}

void *my_calloc(size_t nmemb, size_t size) {
    if (nmemb != 0 && size > SIZE_MAX / nmemb) return NULL;
    size_t total = nmemb * size;

    int zeroed = 0;
    void *ptr = alloc_internal(total, &zeroed);
    // Fresh mmap memory is already zero — skipping the memset keeps those
    // pages uncommitted until they are actually used.
    if (ptr && !zeroed) memset(ptr, 0, total ? total : 1);
    return ptr;
}

// ---------------------------------------------------------------------------
// Free
// ---------------------------------------------------------------------------

void my_free(void *ptr) {
    if (!ptr) return;
    allocator_lock();

    Chunk *chunk = NULL;
    Block *block = checked_block(ptr, &chunk, "free() ignored: pointer is not from this heap");
    if (block && (block->flags & FLAG_FREE)) {
        // A freed block keeps its magic until it is merged away, so the common
        // immediate double free is caught here.
        warn("free() ignored: block is already free");
        block = NULL;
    }
    if (!block) { allocator_unlock(); return; }

    // FLAG_FREE is only set once the block is actually in a free list; the
    // zero state is dropped here because the caller may have written anything.
    block->flags &= ~FLAG_ZEROED;

    // Coalesce in place: the successor is already filed and gets unlinked,
    // then the predecessor is absorbed. The survivor is filed exactly once
    // below, so its size class always matches its final size.
    absorb_next(block, chunk);

    Block *prev = block->phys_prev;
    if (prev && in_chunk(chunk, prev) && prev->magic == BLOCK_MAGIC &&
        (prev->flags & FLAG_FREE) &&
        (char *)prev + sizeof(Block) + prev->size == (char *)block) {
        int zeroed = (prev->flags & FLAG_ZEROED) && (block->flags & FLAG_ZEROED);
        free_list_remove(prev);
        prev->size += sizeof(Block) + block->size;
        prev->phys_next = block->phys_next;
        if (block->phys_next) block->phys_next->phys_prev = prev;
        block->magic = DEAD_MAGIC;
        if (zeroed) prev->flags |= FLAG_ZEROED;
        else prev->flags &= ~FLAG_ZEROED;
        block = prev;
    }

    block->flags = (block->flags & FLAG_ZEROED) | FLAG_FREE;
    block->bin = 0xFFFF;

    if (block == chunk->first &&
        block->size + sizeof(Block) == chunk->map_len - sizeof(Chunk)) {
        // Whole chunk free again: hand it back to the OS. Only ever whole
        // chunks, so damaged bookkeeping cannot unmap unrelated memory.
        chunk_unregister(chunk);
        munmap(chunk, chunk->map_len);
    } else {
        free_list_insert(block);
    }

    allocator_unlock();
}

// ---------------------------------------------------------------------------
// Realloc
// ---------------------------------------------------------------------------

void *my_realloc(void *ptr, size_t size) {
    if (!ptr) return my_malloc(size);
    if (size == 0) { my_free(ptr); return NULL; }
    if (size > SIZE_MAX - 15 - sizeof(Block) - sizeof(Chunk)) return NULL;
    size = ALIGN16(size);
    if (size < MIN_PAYLOAD) size = MIN_PAYLOAD;

    allocator_lock();
    Chunk *chunk = NULL;
    Block *block = checked_block(ptr, &chunk, "realloc() ignored: pointer is not from this heap");
    if (block && (block->flags & FLAG_FREE)) {
        warn("realloc() ignored: block is already free");
        block = NULL;
    }
    if (!block) { allocator_unlock(); return NULL; }

    if (block->size >= size) {
        // Shrinking: give the tail back so it can be reused (important for
        // growable arrays that double their capacity and then release it).
        if (block->size >= size + MIN_SPLIT) {
            split_block(block, size);
            // The tail may now touch a free block; merging keeps the chunk
            // from fragmenting every time a buffer shrinks.
            refile_after_merge(block->phys_next, chunk);
        }
        block->flags &= ~FLAG_ZEROED;
        allocator_unlock();
        return ptr;
    }

    // Growing in place: absorb the free successor when it makes room, so a
    // doubling buffer (parser OSC / image chunk buffers) never copies.
    Block *next = block->phys_next;
    if (next && in_chunk(chunk, next) && next->magic == BLOCK_MAGIC &&
        (next->flags & FLAG_FREE) &&
        (char *)block + sizeof(Block) + block->size == (char *)next &&
        block->size + sizeof(Block) + next->size >= size) {
        absorb_next(block, chunk);
        if (block->size >= size + MIN_SPLIT) split_block(block, size);
        block->flags &= ~FLAG_ZEROED;
        allocator_unlock();
        return ptr;
    }

    size_t old_size = block->size;
    allocator_unlock();

    void *new_ptr = my_malloc(size);
    if (new_ptr) {
        memcpy(new_ptr, ptr, old_size);
        my_free(ptr);
    }
    return new_ptr;
}

#endif // TERMMIK_LIBC_MALLOC
