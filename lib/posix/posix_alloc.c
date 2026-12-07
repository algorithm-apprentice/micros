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

struct pa_block {
    uint32_t magic;
    uint32_t flags;
    size_t size; /* Payload size in bytes (multiple of PA_ALIGN) */
    struct micros_posix_alloc_chunk *chunk;
    struct pa_block *prev;
    struct pa_block *next;
    uint64_t reserved;
};

struct micros_posix_alloc_chunk {
    uint32_t magic;
    uint32_t flags;
    size_t mapped_size;
    struct micros_posix_alloc_chunk *prev;
    struct micros_posix_alloc_chunk *next;
    struct pa_block *first_block;
    uint64_t reserved;
};

_Static_assert(sizeof(struct pa_block) % PA_ALIGN == 0, "block header must be 16-byte aligned");
_Static_assert(
    sizeof(struct micros_posix_alloc_chunk) % PA_ALIGN == 0,
    "chunk header must be 16-byte aligned"
);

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
    struct pa_block *blk;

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

    blk = (struct pa_block *)((uint8_t *)chunk + sizeof(*chunk));
    blk->magic = PA_MAGIC_BLOCK;
    blk->flags = is_large ? PA_FLAG_LARGE : PA_FLAG_FREE;
    blk->size = mapped_size - sizeof(*chunk) - sizeof(*blk);
    blk->chunk = chunk;
    blk->prev = NULL;
    blk->next = NULL;
    blk->reserved = 0;
    chunk->first_block = blk;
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

void *micros_posix_alloc_malloc(struct micros_posix_allocator *alloc, size_t size)
{
    size_t aligned;
    struct micros_posix_alloc_chunk *chunk;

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

        if (aligned > SIZE_MAX - sizeof(struct micros_posix_alloc_chunk) - sizeof(struct pa_block)) {
            return NULL;
        }
        total = pa_align_up(
            sizeof(struct micros_posix_alloc_chunk) + sizeof(struct pa_block) + aligned,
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
        return (uint8_t *)chunk->first_block + sizeof(struct pa_block);
    }

    for (chunk = alloc->chunks; chunk != NULL; chunk = chunk->next) {
        struct pa_block *blk;

        if ((chunk->flags & PA_FLAG_LARGE) != 0) {
            continue;
        }
        for (blk = chunk->first_block; blk != NULL; blk = blk->next) {
            if ((blk->flags & PA_FLAG_FREE) != 0 && blk->size >= aligned) {
                if (blk->size >= aligned + sizeof(struct pa_block) + PA_ALIGN) {
                    struct pa_block *split = (struct pa_block *)(
                        (uint8_t *)blk + sizeof(struct pa_block) + aligned
                    );
                    split->magic = PA_MAGIC_BLOCK;
                    split->flags = PA_FLAG_FREE;
                    split->size = blk->size - aligned - sizeof(struct pa_block);
                    split->chunk = chunk;
                    split->prev = blk;
                    split->next = blk->next;
                    split->reserved = 0;
                    if (blk->next != NULL) {
                        blk->next->prev = split;
                    }
                    blk->next = split;
                    blk->size = aligned;
                }
                blk->flags &= ~PA_FLAG_FREE;
                ++alloc->active_allocations;
                return (uint8_t *)blk + sizeof(struct pa_block);
            }
        }
    }

    chunk = pa_alloc_chunk(alloc, PA_CHUNK_SIZE, false);
    if (chunk == NULL) {
        return NULL;
    }
    return micros_posix_alloc_malloc(alloc, aligned);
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

void micros_posix_alloc_free(struct micros_posix_allocator *alloc, void *ptr)
{
    struct pa_block *blk;
    struct micros_posix_alloc_chunk *chunk;

    if (alloc == NULL || ptr == NULL) {
        return;
    }
    blk = (struct pa_block *)((uint8_t *)ptr - sizeof(struct pa_block));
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
        struct pa_block *nxt = blk->next;

        blk->size += sizeof(struct pa_block) + nxt->size;
        blk->next = nxt->next;
        if (nxt->next != NULL) {
            nxt->next->prev = blk;
        }
        nxt->magic = 0;
    }
    if (blk->prev != NULL && (blk->prev->flags & PA_FLAG_FREE) != 0) {
        struct pa_block *prv = blk->prev;

        prv->size += sizeof(struct pa_block) + blk->size;
        prv->next = blk->next;
        if (blk->next != NULL) {
            blk->next->prev = prv;
        }
        blk->magic = 0;
        blk = prv;
    }
    if (blk->prev == NULL && blk->next == NULL && (blk->flags & PA_FLAG_FREE) != 0) {
        pa_release_chunk(alloc, chunk);
    }
}

void *micros_posix_alloc_realloc(struct micros_posix_allocator *alloc, void *ptr, size_t size)
{
    struct pa_block *blk;
    size_t copy_len;
    void *fresh;

    if (ptr == NULL) {
        return micros_posix_alloc_malloc(alloc, size);
    }
    if (size == 0) {
        micros_posix_alloc_free(alloc, ptr);
        return NULL;
    }
    blk = (struct pa_block *)((uint8_t *)ptr - sizeof(struct pa_block));
    if (blk->magic != PA_MAGIC_BLOCK || (blk->flags & PA_FLAG_FREE) != 0) {
        return NULL;
    }
    if (size <= blk->size) {
        size_t aligned = pa_align_up(size, PA_ALIGN);

        if (
            (blk->flags & PA_FLAG_LARGE) == 0
            && aligned != 0
            && blk->size >= aligned + sizeof(struct pa_block) + PA_ALIGN
        ) {
            struct pa_block *split = (struct pa_block *)(
                (uint8_t *)blk + sizeof(struct pa_block) + aligned
            );
            split->magic = PA_MAGIC_BLOCK;
            split->flags = PA_FLAG_FREE;
            split->size = blk->size - aligned - sizeof(struct pa_block);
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
                struct pa_block *nxt = split->next;

                split->size += sizeof(struct pa_block) + nxt->size;
                split->next = nxt->next;
                if (nxt->next != NULL) {
                    nxt->next->prev = split;
                }
                nxt->magic = 0;
            }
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
    size_t total_mapped = 0;
    size_t total_live = 0;

    if (alloc == NULL) {
        return false;
    }
    for (chunk = alloc->chunks; chunk != NULL; chunk = chunk->next) {
        const struct pa_block *blk;
        size_t sum_bytes = sizeof(*chunk);

        if (chunk->magic != PA_MAGIC_CHUNK || chunk->mapped_size < PA_PAGE_SIZE) {
            return false;
        }
        if (chunk->next != NULL && chunk->next->prev != chunk) {
            return false;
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
            }
            sum_bytes += sizeof(*blk) + blk->size;
        }
        if (sum_bytes != chunk->mapped_size) {
            return false;
        }
    }
    return total_mapped == alloc->mapped_bytes && total_live == alloc->active_allocations;
}
