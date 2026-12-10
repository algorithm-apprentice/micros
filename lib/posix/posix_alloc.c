#include "lib/posix/posix_core.h"

#include "lib/runtime/memory.h"

enum {
    PA_PAGE_SIZE = 4096,
    PA_CHUNK_SIZE = 16384,
    PA_ALIGN = 16,
    PA_LARGE_THRESHOLD = 8192,
};

#define PA_MAGIC_BLOCK UINT32_C(0x4d414c43)
#define PA_MAGIC_CHUNK UINT32_C(0x43484e4b)
#define PA_FLAG_FREE UINT32_C(0x01)
#define PA_FLAG_LARGE UINT32_C(0x02)

struct micros_posix_alloc_block {
    uint32_t magic;
    uint32_t flags;
    size_t size; /* Payload size in bytes (multiple of PA_ALIGN) */
    struct micros_posix_alloc_chunk *chunk;
    struct micros_posix_alloc_block *prev;
    struct micros_posix_alloc_block *next;
    uint64_t reserved;
};

struct pa_free_links {
    struct micros_posix_alloc_block *prev_free;
    struct micros_posix_alloc_block *next_free;
};

struct micros_posix_alloc_chunk {
    uint32_t magic;
    uint32_t flags;
    size_t mapped_size;
    struct micros_posix_alloc_chunk *prev;
    struct micros_posix_alloc_chunk *next;
    struct micros_posix_alloc_block *first_block;
    uint64_t reserved;
};

_Static_assert(
    sizeof(struct micros_posix_alloc_block) % PA_ALIGN == 0,
    "block header must be 16-byte aligned"
);
_Static_assert(
    sizeof(struct micros_posix_alloc_chunk) % PA_ALIGN == 0,
    "chunk header must be 16-byte aligned"
);
_Static_assert(
    sizeof(struct pa_free_links) <= PA_ALIGN,
    "free list links must fit inside minimum aligned payload"
);

static struct pa_free_links *pa_free_links_of(struct micros_posix_alloc_block *blk)
{
    return (struct pa_free_links *)((uint8_t *)blk + sizeof(*blk));
}

static const struct pa_free_links *pa_free_links_const(
    const struct micros_posix_alloc_block *blk
)
{
    return (const struct pa_free_links *)((const uint8_t *)blk + sizeof(*blk));
}

static void pa_free_list_insert(
    struct micros_posix_allocator *alloc,
    struct micros_posix_alloc_block *blk
)
{
    struct pa_free_links *links = pa_free_links_of(blk);

    links->prev_free = NULL;
    links->next_free = alloc->free_head;
    if (alloc->free_head != NULL) {
        pa_free_links_of(alloc->free_head)->prev_free = blk;
    }
    alloc->free_head = blk;
}

static void pa_free_list_remove(
    struct micros_posix_allocator *alloc,
    struct micros_posix_alloc_block *blk
)
{
    struct pa_free_links *links = pa_free_links_of(blk);

    if (links->prev_free != NULL) {
        pa_free_links_of(links->prev_free)->next_free = links->next_free;
    } else {
        alloc->free_head = links->next_free;
    }
    if (links->next_free != NULL) {
        pa_free_links_of(links->next_free)->prev_free = links->prev_free;
    }
    links->prev_free = NULL;
    links->next_free = NULL;
}

static size_t pa_align_up(size_t value, size_t align)
{
    if (value > SIZE_MAX - (align - 1U)) {
        return 0;
    }
    return (value + (align - 1U)) & ~(align - 1U);
}

void micros_posix_alloc_init(
    struct micros_posix_allocator *alloc,
    micros_posix_page_alloc_fn page_alloc,
    micros_posix_page_free_fn page_free,
    void *context
)
{
    if (alloc == NULL) {
        return;
    }
    alloc->page_alloc = page_alloc;
    alloc->page_free = page_free;
    alloc->context = context;
    alloc->chunks = NULL;
    alloc->free_head = NULL;
    alloc->mapped_bytes = 0;
    alloc->active_allocations = 0;
}

static struct micros_posix_alloc_chunk *pa_alloc_chunk(
    struct micros_posix_allocator *alloc,
    size_t mapped_size,
    bool is_large
)
{
    struct micros_posix_alloc_chunk *chunk;
    struct micros_posix_alloc_block *blk;

    if (alloc->page_alloc == NULL || mapped_size < PA_PAGE_SIZE) {
        return NULL;
    }
    chunk = (struct micros_posix_alloc_chunk *)alloc->page_alloc(alloc->context, mapped_size);
    if (chunk == NULL) {
        return NULL;
    }
    chunk->magic = PA_MAGIC_CHUNK;
    chunk->flags = is_large ? PA_FLAG_LARGE : 0;
    chunk->mapped_size = mapped_size;
    chunk->prev = NULL;
    chunk->next = alloc->chunks;
    chunk->reserved = 0;
    if (alloc->chunks != NULL) {
        alloc->chunks->prev = chunk;
    }
    alloc->chunks = chunk;
    alloc->mapped_bytes += mapped_size;

    blk = (struct micros_posix_alloc_block *)((uint8_t *)chunk + sizeof(*chunk));
    blk->magic = PA_MAGIC_BLOCK;
    blk->flags = is_large ? PA_FLAG_LARGE : PA_FLAG_FREE;
    blk->size = mapped_size - sizeof(*chunk) - sizeof(*blk);
    blk->chunk = chunk;
    blk->prev = NULL;
    blk->next = NULL;
    blk->reserved = 0;
    chunk->first_block = blk;
    if (!is_large) {
        pa_free_list_insert(alloc, blk);
    }
    return chunk;
}

static void pa_release_chunk(
    struct micros_posix_allocator *alloc,
    struct micros_posix_alloc_chunk *chunk
)
{
    size_t mapped = chunk->mapped_size;

    if (chunk->prev != NULL) {
        chunk->prev->next = chunk->next;
    } else {
        alloc->chunks = chunk->next;
    }
    if (chunk->next != NULL) {
        chunk->next->prev = chunk->prev;
    }
    alloc->mapped_bytes -= mapped;
    chunk->magic = 0;
    if (alloc->page_free != NULL) {
        (void)alloc->page_free(alloc->context, chunk, mapped);
    }
}

static void *pa_claim_free_block(
    struct micros_posix_allocator *alloc,
    struct micros_posix_alloc_block *blk,
    size_t aligned
)
{
    pa_free_list_remove(alloc, blk);
    if (blk->size >= aligned + sizeof(struct micros_posix_alloc_block) + PA_ALIGN) {
        struct micros_posix_alloc_block *split = (struct micros_posix_alloc_block *)(
            (uint8_t *)blk + sizeof(struct micros_posix_alloc_block) + aligned
        );
        split->magic = PA_MAGIC_BLOCK;
        split->flags = PA_FLAG_FREE;
        split->size = blk->size - aligned - sizeof(struct micros_posix_alloc_block);
        split->chunk = blk->chunk;
        split->prev = blk;
        split->next = blk->next;
        split->reserved = 0;
        if (blk->next != NULL) {
            blk->next->prev = split;
        }
        blk->next = split;
        blk->size = aligned;
        pa_free_list_insert(alloc, split);
    }
    blk->flags &= ~PA_FLAG_FREE;
    ++alloc->active_allocations;
    return (uint8_t *)blk + sizeof(struct micros_posix_alloc_block);
}

void *micros_posix_alloc_malloc(struct micros_posix_allocator *alloc, size_t size)
{
    size_t aligned;
    struct micros_posix_alloc_chunk *chunk;
    struct micros_posix_alloc_block *blk;

    if (alloc == NULL) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }
    aligned = pa_align_up(size, PA_ALIGN);
    if (aligned == 0) {
        return NULL;
    }

    if (aligned > PA_LARGE_THRESHOLD) {
        size_t total;

        if (
            aligned > SIZE_MAX - sizeof(struct micros_posix_alloc_chunk)
                - sizeof(struct micros_posix_alloc_block)
        ) {
            return NULL;
        }
        total = pa_align_up(
            sizeof(struct micros_posix_alloc_chunk)
                + sizeof(struct micros_posix_alloc_block)
                + aligned,
            PA_PAGE_SIZE
        );
        if (total == 0) {
            return NULL;
        }
        chunk = pa_alloc_chunk(alloc, total, true);
        if (chunk == NULL) {
            return NULL;
        }
        ++alloc->active_allocations;
        return (uint8_t *)chunk->first_block + sizeof(struct micros_posix_alloc_block);
    }

    for (blk = alloc->free_head; blk != NULL; blk = pa_free_links_of(blk)->next_free) {
        if (blk->size >= aligned) {
            return pa_claim_free_block(alloc, blk, aligned);
        }
    }

    chunk = pa_alloc_chunk(alloc, PA_CHUNK_SIZE, false);
    if (chunk == NULL) {
        return NULL;
    }
    return pa_claim_free_block(alloc, chunk->first_block, aligned);
}

void *micros_posix_alloc_calloc(struct micros_posix_allocator *alloc, size_t nmemb, size_t size)
{
    size_t total;
    void *ptr;

    if (nmemb != 0 && size > SIZE_MAX / nmemb) {
        return NULL;
    }
    total = nmemb * size;
    ptr = micros_posix_alloc_malloc(alloc, total);
    if (ptr != NULL && total > 0) {
        (void)micros_runtime_memset(ptr, 0, total);
    }
    return ptr;
}

void *micros_posix_alloc_aligned(
    struct micros_posix_allocator *alloc,
    size_t alignment,
    size_t size
)
{
    size_t aligned_size;
    size_t overhead;
    size_t total;
    struct micros_posix_alloc_chunk *chunk;
    uintptr_t raw_start;
    uintptr_t payload;
    struct micros_posix_alloc_block *blk;

    if (alloc == NULL || alignment == 0 || (alignment & (alignment - 1U)) != 0) {
        return NULL;
    }
    if (alignment <= PA_ALIGN) {
        return micros_posix_alloc_malloc(alloc, size);
    }
    if (size == 0) {
        size = 1U;
    }
    aligned_size = pa_align_up(size, PA_ALIGN);
    if (aligned_size == 0) {
        return NULL;
    }
    if (alignment > SIZE_MAX - sizeof(*chunk) - sizeof(*blk)) {
        return NULL;
    }
    overhead = sizeof(*chunk) + sizeof(*blk) + alignment;
    if (aligned_size > SIZE_MAX - overhead) {
        return NULL;
    }
    total = pa_align_up(overhead + aligned_size, PA_PAGE_SIZE);
    if (total == 0) {
        return NULL;
    }
    chunk = pa_alloc_chunk(alloc, total, true);
    if (chunk == NULL) {
        return NULL;
    }
    raw_start = (uintptr_t)chunk + sizeof(*chunk) + sizeof(*blk);
    payload = (raw_start + (alignment - 1U)) & ~(uintptr_t)(alignment - 1U);
    blk = (struct micros_posix_alloc_block *)(payload - sizeof(*blk));
    blk->magic = PA_MAGIC_BLOCK;
    blk->flags = PA_FLAG_LARGE;
    blk->size = ((uintptr_t)chunk + total) - payload;
    blk->chunk = chunk;
    blk->prev = NULL;
    blk->next = NULL;
    blk->reserved = 0;
    chunk->first_block = blk;
    ++alloc->active_allocations;
    return (void *)payload;
}

void micros_posix_alloc_free(struct micros_posix_allocator *alloc, void *ptr)
{
    struct micros_posix_alloc_block *blk;
    struct micros_posix_alloc_chunk *chunk;

    if (alloc == NULL || ptr == NULL) {
        return;
    }
    blk = (struct micros_posix_alloc_block *)(
        (uint8_t *)ptr - sizeof(struct micros_posix_alloc_block)
    );
    if (blk->magic != PA_MAGIC_BLOCK || (blk->flags & PA_FLAG_FREE) != 0) {
        return;
    }
    chunk = blk->chunk;
    if (chunk == NULL || chunk->magic != PA_MAGIC_CHUNK) {
        return;
    }
    if (alloc->active_allocations > 0) {
        --alloc->active_allocations;
    }
    if ((blk->flags & PA_FLAG_LARGE) != 0) {
        pa_release_chunk(alloc, chunk);
        return;
    }
    blk->flags |= PA_FLAG_FREE;
    if (blk->next != NULL && (blk->next->flags & PA_FLAG_FREE) != 0) {
        struct micros_posix_alloc_block *nxt = blk->next;

        pa_free_list_remove(alloc, nxt);
        blk->size += sizeof(struct micros_posix_alloc_block) + nxt->size;
        blk->next = nxt->next;
        if (nxt->next != NULL) {
            nxt->next->prev = blk;
        }
        nxt->magic = 0;
    }
    if (blk->prev != NULL && (blk->prev->flags & PA_FLAG_FREE) != 0) {
        struct micros_posix_alloc_block *prv = blk->prev;

        pa_free_list_remove(alloc, prv);
        prv->size += sizeof(struct micros_posix_alloc_block) + blk->size;
        prv->next = blk->next;
        if (blk->next != NULL) {
            blk->next->prev = prv;
        }
        blk->magic = 0;
        blk = prv;
    }
    if (blk->prev == NULL && blk->next == NULL && (blk->flags & PA_FLAG_FREE) != 0) {
        pa_release_chunk(alloc, chunk);
    } else {
        pa_free_list_insert(alloc, blk);
    }
}

void *micros_posix_alloc_realloc(struct micros_posix_allocator *alloc, void *ptr, size_t size)
{
    struct micros_posix_alloc_block *blk;
    size_t copy_len;
    void *fresh;

    if (ptr == NULL) {
        return micros_posix_alloc_malloc(alloc, size);
    }
    if (size == 0) {
        micros_posix_alloc_free(alloc, ptr);
        return NULL;
    }
    blk = (struct micros_posix_alloc_block *)(
        (uint8_t *)ptr - sizeof(struct micros_posix_alloc_block)
    );
    if (blk->magic != PA_MAGIC_BLOCK || (blk->flags & PA_FLAG_FREE) != 0) {
        return NULL;
    }
    if (size <= blk->size) {
        size_t aligned = pa_align_up(size, PA_ALIGN);

        if (
            (blk->flags & PA_FLAG_LARGE) == 0
            && aligned != 0
            && blk->size >= aligned + sizeof(struct micros_posix_alloc_block) + PA_ALIGN
        ) {
            struct micros_posix_alloc_block *split = (struct micros_posix_alloc_block *)(
                (uint8_t *)blk + sizeof(struct micros_posix_alloc_block) + aligned
            );
            split->magic = PA_MAGIC_BLOCK;
            split->flags = PA_FLAG_FREE;
            split->size = blk->size - aligned - sizeof(struct micros_posix_alloc_block);
            split->chunk = blk->chunk;
            split->prev = blk;
            split->next = blk->next;
            split->reserved = 0;
            if (blk->next != NULL) {
                blk->next->prev = split;
            }
            blk->next = split;
            blk->size = aligned;
            if (split->next != NULL && (split->next->flags & PA_FLAG_FREE) != 0) {
                struct micros_posix_alloc_block *nxt = split->next;

                pa_free_list_remove(alloc, nxt);
                split->size += sizeof(struct micros_posix_alloc_block) + nxt->size;
                split->next = nxt->next;
                if (nxt->next != NULL) {
                    nxt->next->prev = split;
                }
                nxt->magic = 0;
            }
            pa_free_list_insert(alloc, split);
        }
        return ptr;
    }
    fresh = micros_posix_alloc_malloc(alloc, size);
    if (fresh == NULL) {
        return NULL;
    }
    copy_len = blk->size < size ? blk->size : size;
    (void)micros_runtime_memcpy(fresh, ptr, copy_len);
    micros_posix_alloc_free(alloc, ptr);
    return fresh;
}

bool micros_posix_alloc_validate(const struct micros_posix_allocator *alloc)
{
    const struct micros_posix_alloc_chunk *chunk;
    const struct micros_posix_alloc_block *free_cur;
    const struct micros_posix_alloc_block *free_prev = NULL;
    size_t total_mapped = 0;
    size_t total_live = 0;
    size_t total_free = 0;
    size_t free_list_count = 0;

    if (alloc == NULL) {
        return false;
    }
    for (chunk = alloc->chunks; chunk != NULL; chunk = chunk->next) {
        const struct micros_posix_alloc_block *blk;
        size_t sum_bytes = sizeof(*chunk);

        if (chunk->magic != PA_MAGIC_CHUNK || chunk->mapped_size < PA_PAGE_SIZE) {
            return false;
        }
        if (chunk->next != NULL && chunk->next->prev != chunk) {
            return false;
        }
        if ((chunk->flags & PA_FLAG_LARGE) != 0) {
            if (
                chunk->first_block == NULL
                || (const uint8_t *)chunk->first_block < (const uint8_t *)chunk + sizeof(*chunk)
                || (const uint8_t *)chunk->first_block
                    > (const uint8_t *)chunk + chunk->mapped_size - sizeof(*blk)
            ) {
                return false;
            }
            sum_bytes = (size_t)((const uint8_t *)chunk->first_block - (const uint8_t *)chunk);
        }
        total_mapped += chunk->mapped_size;
        for (blk = chunk->first_block; blk != NULL; blk = blk->next) {
            if (blk->magic != PA_MAGIC_BLOCK || blk->chunk != chunk) {
                return false;
            }
            if (blk->next != NULL) {
                if (blk->next->prev != blk) {
                    return false;
                }
                if ((blk->flags & PA_FLAG_FREE) != 0 && (blk->next->flags & PA_FLAG_FREE) != 0) {
                    return false;
                }
            }
            if ((blk->flags & PA_FLAG_FREE) == 0) {
                ++total_live;
            } else {
                ++total_free;
            }
            sum_bytes += sizeof(*blk) + blk->size;
        }
        if (sum_bytes != chunk->mapped_size) {
            return false;
        }
    }
    for (
        free_cur = alloc->free_head;
        free_cur != NULL;
        free_cur = pa_free_links_const(free_cur)->next_free
    ) {
        const struct pa_free_links *links = pa_free_links_const(free_cur);

        ++free_list_count;
        if (
            free_list_count > total_free
            || free_cur->magic != PA_MAGIC_BLOCK
            || (free_cur->flags & PA_FLAG_FREE) == 0
            || (free_cur->flags & PA_FLAG_LARGE) != 0
            || links->prev_free != free_prev
        ) {
            return false;
        }
        free_prev = free_cur;
    }
    return total_mapped == alloc->mapped_bytes
        && total_live == alloc->active_allocations
        && free_list_count == total_free;
}
