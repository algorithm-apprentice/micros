#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

_Static_assert(MICROS_MFS_INODE_CAPACITY <= UINT16_MAX, "volume walk inode index");

static bool mark_block(struct micros_mfs_state *state, uint32_t block)
{
    if (!mfs_data_block_valid(state, block) || mfs_bitmap_get(state->recover_zmap, block)) {
        return false;
    }
    mfs_bitmap_set(state->recover_zmap, block);
    return true;
}

static bool inode_shape_valid(const struct micros_mfs_disk_inode *inode, uint16_t type)
{
    if (inode->generation == 0 || type == MICROS_MFS_DTYPE_UNKNOWN || inode->flags != 0
        || (inode->mode & ~(MICROS_MFS_MODE_TYPE_MASK | MICROS_MFS_MODE_PERMISSIONS)) != 0
        || inode->size > MICROS_MFS_FILE_SIZE_MAX || !mfs_bytes_are_zero(inode->reserved, sizeof(inode->reserved))) {
        return false;
    }
    if (type != MICROS_MFS_DTYPE_REG && inode->dindirect != 0) {
        return false;
    }
    if (type == MICROS_MFS_DTYPE_DIR) {
        return inode->size != 0 && inode->size % MICROS_MFS_BLOCK_SIZE == 0
            && inode->size / MICROS_MFS_BLOCK_SIZE <= MICROS_MFS_DIRECTORY_BLOCKS_MAX;
    }
    if (type == MICROS_MFS_DTYPE_SYMLINK) {
        return inode->size != 0 && inode->size <= MICROS_MFS_SYMLINK_MAX;
    }
    if (type == MICROS_MFS_DTYPE_FIFO || type == MICROS_MFS_DTYPE_SOCK) {
        return inode->size == 0;
    }
    return true;
}

static bool check_pointers(
    struct micros_mfs_state *state, const uint32_t *pointers, size_t capacity,
    size_t extent, bool sparse
)
{
    for (size_t i = 0; i < capacity; ++i) {
        uint32_t physical = pointers[i];

        if (physical != 0 ? i >= extent || !mark_block(state, physical) : i < extent && !sparse) {
            return false;
        }
    }
    return true;
}

static bool record_entry(
    struct mfs_request *request, struct micros_mfs_volume_walk *walk, uint32_t dir, uint32_t position,
    const struct micros_mfs_dirent *entry
)
{
    uint32_t ino = entry->inode;

    if (!mfs_dirent_shape_valid(request, entry)) {
        return false;
    }
    if (ino == 0) {
        return position >= 2;
    }
    if (position == 0) {
        if (!mfs_dirent_is_dot(entry) || ino != dir) {
            return false;
        }
    } else if (position == 1) {
        if (!mfs_dirent_is_dotdot(entry) || ino != walk->parent[dir]) {
            return false;
        }
    } else {
        if (mfs_dirent_is_dot(entry) || mfs_dirent_is_dotdot(entry)) {
            return false;
        }
        if (entry->file_type == MICROS_MFS_DTYPE_DIR) {
            if (walk->parent[ino] != 0) {
                return false; /* Directories have one parent and cannot form a cycle. */
            }
            walk->parent[ino] = (uint16_t)dir;
            walk->queue[walk->count++] = (uint16_t)ino;
        }
    }
    ++walk->links[ino];
    return true;
}

static int compare_names(const char left[MICROS_MFS_NAME_MAX], const char right[MICROS_MFS_NAME_MAX])
{
    for (size_t i = 0; i < MICROS_MFS_NAME_MAX; ++i) {
        int difference = (unsigned char)left[i] - (unsigned char)right[i];

        if (difference != 0) {
            return difference;
        }
    }
    return 0;
}

static void sift_name_down(char names[][MICROS_MFS_NAME_MAX], size_t root, size_t count)
{
    char name[MICROS_MFS_NAME_MAX];
    size_t child = 2 * root + 1;

    micros_runtime_memcpy(name, names[root], sizeof(name));
    while (child < count) {
        if (child + 1 < count && compare_names(names[child], names[child + 1]) < 0) {
            ++child;
        }
        if (compare_names(name, names[child]) >= 0) {
            break;
        }
        micros_runtime_memcpy(names[root], names[child], sizeof(name));
        root = child;
        child = 2 * root + 1;
    }
    micros_runtime_memcpy(names[root], name, sizeof(name));
}

/* Only mount needs this sort. Use an iterative heap for a deterministic
   O(n log n) bound, including on a volume with adversarially ordered names. */
static bool directory_names_unique(char names[][MICROS_MFS_NAME_MAX], size_t count)
{
    char maximum[MICROS_MFS_NAME_MAX];

    for (size_t i = count / 2; i != 0; --i) {
        sift_name_down(names, i - 1, count);
    }
    for (size_t end = count; end > 1; --end) {
        micros_runtime_memcpy(maximum, names[0], sizeof(maximum));
        micros_runtime_memcpy(names[0], names[end - 1], sizeof(maximum));
        sift_name_down(names, 0, end - 1);
        if (compare_names(maximum, names[0]) == 0) {
            return false;
        }
    }
    return true;
}

static enum micros_mfs_result check_inode(
    struct mfs_request *request, struct micros_mfs_volume_walk *walk, uint32_t ino,
    bool walk_entries
)
{
    struct micros_mfs_state *state = request->state;
    const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);
    const union micros_mfs_block *indirect = NULL;
    uint16_t type = mfs_dirent_type(inode->mode);
    size_t extent;
    size_t name_count = 0;
    bool sparse = type == MICROS_MFS_DTYPE_REG;

    if (!inode_shape_valid(inode, type)) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    extent = (size_t)((inode->size + MICROS_MFS_BLOCK_SIZE - 1) / MICROS_MFS_BLOCK_SIZE);
    if (!check_pointers(state, inode->direct, MICROS_MFS_DIRECT_BLOCKS, extent, sparse)) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    if (inode->indirect != 0) {
        size_t single_ext = extent > MICROS_MFS_DIRECT_BLOCKS ? extent - MICROS_MFS_DIRECT_BLOCKS : 0;

        if (single_ext > MICROS_MFS_INDIRECT_ENTRIES) {
            single_ext = MICROS_MFS_INDIRECT_ENTRIES;
        }
        if (single_ext == 0 || !mark_block(state, inode->indirect)) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        indirect = mfs_read_block(request, inode->indirect, &state->indirect_scratch);
        if (indirect == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        if (!check_pointers(state, indirect->indirect, MICROS_MFS_INDIRECT_ENTRIES,
                            single_ext, sparse)) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
    } else if (extent > MICROS_MFS_DIRECT_BLOCKS && !sparse) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    if (inode->dindirect != 0) {
        size_t dind_ext = extent > MICROS_MFS_SINGLE_INDIRECT_END
            ? extent - MICROS_MFS_SINGLE_INDIRECT_END : 0;
        const union micros_mfs_block *dind;

        if (dind_ext == 0 || !mark_block(state, inode->dindirect)) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        dind = mfs_read_block(request, inode->dindirect, &state->dindirect_scratch);
        if (dind == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        for (size_t l1 = 0; l1 < MICROS_MFS_INDIRECT_ENTRIES; ++l1) {
            uint32_t l2_blk = dind->indirect[l1];
            size_t base = l1 * MICROS_MFS_INDIRECT_ENTRIES;
            size_t l2_ext = base < dind_ext ? dind_ext - base : 0;

            if (l2_ext > MICROS_MFS_INDIRECT_ENTRIES) {
                l2_ext = MICROS_MFS_INDIRECT_ENTRIES;
            }
            if (l2_blk != 0) {
                const union micros_mfs_block *l2;

                if (l2_ext == 0 || !mark_block(state, l2_blk)) {
                    return MICROS_MFS_RESULT_CORRUPT;
                }
                l2 = mfs_read_block(request, l2_blk, &state->indirect_scratch);
                if (l2 == NULL) {
                    return MICROS_MFS_RESULT_IO;
                }
                if (!check_pointers(state, l2->indirect, MICROS_MFS_INDIRECT_ENTRIES,
                                    l2_ext, sparse)) {
                    return MICROS_MFS_RESULT_CORRUPT;
                }
            } else if (l2_ext != 0 && !sparse) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
        }
    } else if (extent > MICROS_MFS_SINGLE_INDIRECT_END && !sparse) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    if (type != MICROS_MFS_DTYPE_DIR || !walk_entries) {
        return MICROS_MFS_RESULT_OK;
    }
    for (size_t i = 0; i < extent; ++i) {
        uint32_t physical = i < MICROS_MFS_DIRECT_BLOCKS
            ? inode->direct[i] : indirect->indirect[i - MICROS_MFS_DIRECT_BLOCKS];
        const union micros_mfs_block *block = mfs_read_block(request, physical, &state->scratch);

        if (block == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        for (size_t slot = 0; slot < MICROS_MFS_DIRENTS_PER_BLOCK; ++slot) {
            uint32_t position = (uint32_t)(i * MICROS_MFS_DIRENTS_PER_BLOCK + slot);
            const struct micros_mfs_dirent *entry = &block->dirents[slot];

            if (!record_entry(request, walk, ino, position, entry)) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
            if (entry->inode != 0 && position >= 2) {
                micros_runtime_memcpy(state->recover_names[name_count++], entry->name, sizeof(entry->name));
            }
        }
    }
    return directory_names_unique(state->recover_names, name_count)
        ? MICROS_MFS_RESULT_OK : MICROS_MFS_RESULT_CORRUPT;
}

static bool maps_equal(const uint8_t *a, const uint8_t *b, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static bool free_inode_is_canonical(const struct micros_mfs_disk_inode *inode)
{
    return inode->mode == 0
        && mfs_bytes_are_zero(&inode->uid, sizeof(*inode) - offsetof(struct micros_mfs_disk_inode, uid));
}

static enum micros_mfs_result reconcile(
    struct mfs_request *request, const struct micros_mfs_volume_walk *walk,
    bool repair, bool preserve_orphans
)
{
    struct micros_mfs_state *state = request->state;
    const uint8_t *old_imap = state->metadata[MICROS_MFS_IMAP_BLOCK - 1].bytes;
    const uint8_t *old_zmap = state->metadata[MICROS_MFS_ZMAP_BLOCK - 1].bytes;
    uint8_t new_imap[MICROS_MFS_INODE_CAPACITY / 8];
    union micros_mfs_block *edit;

    micros_runtime_memset(new_imap, 0, sizeof(new_imap));
    new_imap[0] = 1U;

    for (uint32_t ino = 0; ino < MICROS_MFS_INODE_CAPACITY; ++ino) {
        const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);
        uint32_t links = walk->links[ino];
        bool allocated = mfs_bitmap_get(old_imap, ino);

        if (links != 0) {
            mfs_bitmap_set(new_imap, ino);
            if (links != inode->nlink) {
                if (!repair) {
                    return MICROS_MFS_RESULT_CORRUPT;
                }
                if (state->edit_count >= MICROS_MFS_JOURNAL_SLOTS - 2) {
                    enum micros_mfs_result flush_rc = mfs_commit(request);

                    if (flush_rc != MICROS_MFS_RESULT_OK) {
                        return flush_rc;
                    }
                }
                struct micros_mfs_disk_inode *changed = mfs_edit_inode(request, ino);

                if (changed == NULL) {
                    return MICROS_MFS_RESULT_IO;
                }
                changed->nlink = links;
            }
        } else if (
            preserve_orphans
            && allocated
            && ino > MICROS_MFS_ROOT_INODE
            && inode->mode != 0U
            && inode->nlink == 0U
        ) {
            mfs_bitmap_set(new_imap, ino);
        } else if (!free_inode_is_canonical(inode) || (allocated && ino != 0)) {
            if (!repair) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
            if (state->edit_count >= MICROS_MFS_JOURNAL_SLOTS - 2) {
                enum micros_mfs_result flush_rc = mfs_commit(request);

                if (flush_rc != MICROS_MFS_RESULT_OK) {
                    return flush_rc;
                }
            }
            struct micros_mfs_disk_inode *orphan = mfs_edit_inode(request, ino);

            if (orphan == NULL) {
                return MICROS_MFS_RESULT_IO;
            }
            uint32_t gen = orphan->generation;

            micros_runtime_memset(orphan, 0, sizeof(*orphan));
            orphan->generation = gen;
            request->reply.value[0] += ino != 0;
        }
    }
    if (!maps_equal(old_imap, new_imap, sizeof(new_imap))
        || !mfs_bytes_are_zero(old_imap + sizeof(new_imap), MICROS_MFS_BLOCK_SIZE - sizeof(new_imap))) {
        if (!repair) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        edit = mfs_zero_block(request, MICROS_MFS_IMAP_BLOCK);
        if (edit == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        micros_runtime_memcpy(edit->bytes, new_imap, sizeof(new_imap));
    }
    if (!maps_equal(old_zmap, state->recover_zmap, MICROS_MFS_BLOCK_SIZE)) {
        if (!repair) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        for (uint32_t block = MICROS_MFS_FIRST_DATA_BLOCK; block < mfs_data_end(state); ++block) {
            request->reply.value[1] += mfs_bitmap_get(old_zmap, block)
                && !mfs_bitmap_get(state->recover_zmap, block);
        }
        edit = mfs_edit_block(request, MICROS_MFS_ZMAP_BLOCK);
        if (edit == NULL) {
            return MICROS_MFS_RESULT_IO;
        }
        micros_runtime_memcpy(edit->bytes, state->recover_zmap, MICROS_MFS_BLOCK_SIZE);
    }
    return mfs_commit(request);
}

enum micros_mfs_result mfs_check_volume(
    struct mfs_request *request, bool repair, bool preserve_orphans
)
{
    struct micros_mfs_state *state = request->state;
    struct micros_mfs_volume_walk *walk = &state->recover_walk;
    const uint8_t *old_imap = state->metadata[MICROS_MFS_IMAP_BLOCK - 1].bytes;
    enum micros_mfs_result result;

    micros_runtime_memset(walk, 0, sizeof(*walk));
    walk->queue[0] = MICROS_MFS_ROOT_INODE;
    walk->count = 1;
    micros_runtime_memset(state->recover_zmap, 0, sizeof(state->recover_zmap));
    for (uint32_t block = 0; block < MICROS_MFS_FIRST_DATA_BLOCK; ++block) {
        mfs_bitmap_set(state->recover_zmap, block);
    }
    for (uint32_t block = mfs_data_end(state); block < state->sb.total_blocks; ++block) {
        mfs_bitmap_set(state->recover_zmap, block);
    }
    if (mfs_dirent_type(mfs_inode(request, MICROS_MFS_ROOT_INODE)->mode) != MICROS_MFS_DTYPE_DIR) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    walk->parent[MICROS_MFS_ROOT_INODE] = MICROS_MFS_ROOT_INODE;
    for (size_t i = 0; i < walk->count; ++i) {
        result = check_inode(request, walk, walk->queue[i], true);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    for (uint32_t ino = MICROS_MFS_ROOT_INODE + 1; ino < MICROS_MFS_INODE_CAPACITY; ++ino) {
        if (walk->links[ino] != 0 && walk->parent[ino] == 0) {
            result = check_inode(request, walk, ino, true);
            if (result != MICROS_MFS_RESULT_OK) {
                return result;
            }
        }
    }
    if (preserve_orphans) {
        /* Preserve unlinked-while-open inodes (nlink == 0) and their data blocks across
         * live RS reincarnation so VFS REOPEN can restore open_refs[] before close reclaims them. */
        for (uint32_t ino = MICROS_MFS_ROOT_INODE + 1; ino < MICROS_MFS_INODE_CAPACITY; ++ino) {
            if (walk->links[ino] == 0 && mfs_bitmap_get(old_imap, ino)) {
                const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);

                if (inode != NULL && inode->mode != 0U && inode->nlink == 0U) {
                    result = check_inode(request, walk, ino, false);
                    if (result != MICROS_MFS_RESULT_OK) {
                        return result;
                    }
                }
            }
        }
    }
    result = mfs_finish_replay(request);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    return reconcile(request, walk, repair, preserve_orphans);
}
