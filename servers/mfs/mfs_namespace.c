#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

struct component {
    char bytes[MICROS_MFS_NAME_MAX];
    uint16_t length;
};

struct directory_search {
    uint32_t found;
    uint32_t free;
    struct micros_mfs_dirent entry;
};

uint16_t mfs_dirent_type(uint32_t mode)
{
    switch (mode & MICROS_MFS_MODE_TYPE_MASK) {
    case MICROS_MFS_MODE_REGULAR: return MICROS_MFS_DTYPE_REG;
    case MICROS_MFS_MODE_DIRECTORY: return MICROS_MFS_DTYPE_DIR;
    case MICROS_MFS_MODE_SYMLINK: return MICROS_MFS_DTYPE_SYMLINK;
    case MICROS_MFS_MODE_FIFO: return MICROS_MFS_DTYPE_FIFO;
    case MICROS_MFS_MODE_SOCKET: return MICROS_MFS_DTYPE_SOCK;
    default: return MICROS_MFS_DTYPE_UNKNOWN;
    }
}

bool mfs_name_valid(const char *bytes, size_t length)
{
    if (length == 0 || length > MICROS_MFS_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] == '\0' || bytes[i] == '/') {
            return false;
        }
    }
    return true;
}

bool mfs_dirent_is_dot(const struct micros_mfs_dirent *entry)
{
    return entry->name_len == 1 && entry->name[0] == '.';
}

bool mfs_dirent_is_dotdot(const struct micros_mfs_dirent *entry)
{
    return entry->name_len == 2 && entry->name[0] == '.' && entry->name[1] == '.';
}

bool mfs_dirent_shape_valid(struct mfs_request *request, const struct micros_mfs_dirent *entry)
{
    return entry->inode == 0 ? mfs_bytes_are_zero(entry, sizeof(*entry))
        : entry->inode < MICROS_MFS_INODE_CAPACITY
            && mfs_name_valid(entry->name, entry->name_len)
            && mfs_bytes_are_zero(entry->name + entry->name_len, sizeof(entry->name) - entry->name_len)
            && entry->file_type != MICROS_MFS_DTYPE_UNKNOWN
            && entry->file_type == mfs_dirent_type(mfs_inode(request, entry->inode)->mode);
}

static bool mounted_dirent_valid(
    struct mfs_request *request, uint32_t dir, uint32_t position, const struct micros_mfs_dirent *entry
)
{
    if (!mfs_dirent_shape_valid(request, entry)) {
        return false;
    }
    if (entry->inode == 0) {
        return position >= 2;
    }
    if (!mfs_inode_allocated(request, entry->inode) || mfs_inode(request, entry->inode)->nlink == 0) {
        return false;
    }
    if (position == 0) {
        return mfs_dirent_is_dot(entry) && entry->inode == dir;
    }
    if (position == 1) {
        return mfs_dirent_is_dotdot(entry) && entry->file_type == MICROS_MFS_DTYPE_DIR
            && (dir == MICROS_MFS_ROOT_INODE ? entry->inode == dir : entry->inode != dir);
    }
    return !mfs_dirent_is_dot(entry) && !mfs_dirent_is_dotdot(entry)
        && entry->inode != dir && entry->inode != MICROS_MFS_ROOT_INODE;
}

static bool names_match(const struct micros_mfs_dirent *entry, const struct component *name)
{
    if (entry->name_len != name->length) {
        return false;
    }
    for (size_t i = 0; i < name->length; ++i) {
        if (entry->name[i] != name->bytes[i]) {
            return false;
        }
    }
    return true;
}

static enum micros_mfs_result copy_component(
    struct mfs_request *request, size_t offset, bool allow_dots, struct component *name
)
{
    const uint8_t *payload = request->message->payload;
    micros_grant_t grant = mfs_read_u32_le(payload + offset);
    uint32_t length = mfs_read_u32_le(payload + offset + 4);

    if (grant == MICROS_GRANT_NONE || length == 0 || length > sizeof(name->bytes)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    if (!request->backend->copy_from_caller(request->backend->context, request->message->source,
                                          grant, (uint8_t *)name->bytes, length)) {
        return MICROS_MFS_RESULT_GRANT;
    }
    if (!mfs_name_valid(name->bytes, length)
        || (!allow_dots && name->bytes[0] == '.'
            && (length == 1 || (length == 2 && name->bytes[1] == '.')))) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    name->length = (uint16_t)length;
    return MICROS_MFS_RESULT_OK;
}

static enum micros_mfs_result get_directory(struct mfs_request *request, size_t offset, uint32_t *dir)
{
    enum micros_mfs_result result = mfs_get_node(request, offset, dir);

    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    const struct micros_mfs_disk_inode *inode = mfs_inode(request, *dir);
    if (mfs_dirent_type(inode->mode) != MICROS_MFS_DTYPE_DIR) {
        return MICROS_MFS_RESULT_NOT_DIRECTORY;
    }
    return inode->nlink == 0 ? MICROS_MFS_RESULT_NOT_FOUND : MICROS_MFS_RESULT_OK;
}

static enum micros_mfs_result read_directory_block(
    struct mfs_request *request, uint32_t dir, uint32_t logical, const union micros_mfs_block **block
)
{
    uint32_t physical;
    enum micros_mfs_result result = mfs_get_file_block(request, dir, logical, &physical);

    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    if (physical == 0) {
        return MICROS_MFS_RESULT_CORRUPT;
    }
    *block = mfs_read_block(request, physical, &request->state->scratch);
    return *block == NULL ? MICROS_MFS_RESULT_IO : MICROS_MFS_RESULT_OK;
}

static enum micros_mfs_result search_directory(
    struct mfs_request *request, uint32_t dir, const struct component *name,
    struct directory_search *search
)
{
    const uint32_t blocks = (uint32_t)(mfs_inode(request, dir)->size / MICROS_MFS_BLOCK_SIZE);
    uint32_t position = 0;

    micros_runtime_memset(search, 0, sizeof(*search));
    search->found = UINT32_MAX;
    search->free = UINT32_MAX;
    for (uint32_t i = 0; i < blocks; ++i) {
        const union micros_mfs_block *block;
        enum micros_mfs_result result = read_directory_block(request, dir, i, &block);

        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        for (size_t slot = 0; slot < MICROS_MFS_DIRENTS_PER_BLOCK; ++slot, ++position) {
            const struct micros_mfs_dirent *entry = &block->dirents[slot];

            if (!mounted_dirent_valid(request, dir, position, entry)) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
            if (entry->inode == 0) {
                if (search->free == UINT32_MAX) {
                    search->free = position;
                }
            } else if (name == NULL ? position >= 2 : names_match(entry, name)) {
                micros_runtime_memcpy(&search->entry, entry, sizeof(*entry));
                search->found = position;
                return MICROS_MFS_RESULT_OK;
            }
        }
    }
    if (search->free == UINT32_MAX) {
        search->free = position;
    }
    return MICROS_MFS_RESULT_NOT_FOUND;
}

static enum micros_mfs_result edit_dirent(
    struct mfs_request *request, uint32_t dir, uint32_t position,
    const struct micros_mfs_dirent *entry
)
{
    uint32_t logical = position / MICROS_MFS_DIRENTS_PER_BLOCK;
    uint32_t physical;
    uint64_t end = ((uint64_t)logical + 1) * MICROS_MFS_BLOCK_SIZE;
    struct micros_mfs_disk_inode *inode;
    enum micros_mfs_result result;
    union micros_mfs_block *block;

    if (logical >= MICROS_MFS_DIRECTORY_BLOCKS_MAX) {
        return MICROS_MFS_RESULT_NO_SPACE;
    }
    result = mfs_ensure_file_block(request, dir, logical, &physical);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    block = mfs_edit_block(request, physical);
    inode = mfs_edit_inode(request, dir);
    if (block == NULL || inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    micros_runtime_memcpy(
        &block->dirents[position % MICROS_MFS_DIRENTS_PER_BLOCK], entry, sizeof(*entry)
    );
    if (end > inode->size) {
        inode->size = end;
    }
    return MICROS_MFS_RESULT_OK;
}

static void make_entry(
    struct micros_mfs_dirent *entry,
    uint32_t ino,
    uint16_t type,
    const struct component *name
)
{
    micros_runtime_memset(entry, 0, sizeof(*entry));
    entry->inode = ino;
    entry->file_type = type;
    entry->name_len = name->length;
    micros_runtime_memcpy(entry->name, name->bytes, name->length);
}

static void reply_with_node(struct mfs_request *request, uint32_t ino)
{
    const struct micros_mfs_disk_inode *inode = mfs_inode(request, ino);

    ++request->state->open_refs[ino];
    request->reply.aux[0] = ino;
    request->reply.aux[1] = inode->generation;
    request->reply.aux[2] = inode->mode;
    request->reply.value[0] = inode->size;
    request->reply.value[1] = (uint64_t)inode->uid | ((uint64_t)inode->gid << 32);
}

enum micros_mfs_result mfs_lookup(struct mfs_request *request)
{
    struct component name;
    struct directory_search search;
    uint32_t dir;
    enum micros_mfs_result result;
    const uint8_t *payload = request->message->payload;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 24, 24)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &dir);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = copy_component(request, 16, true, &name);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = search_directory(request, dir, &name, &search);
    if (result == MICROS_MFS_RESULT_OK) {
        if (request->state->open_refs[search.entry.inode] == UINT32_MAX) {
            return MICROS_MFS_RESULT_RANGE;
        }
        reply_with_node(request, search.entry.inode);
    }
    return result;
}

enum micros_mfs_result mfs_initialize_directory(struct mfs_request *request, uint32_t ino, uint32_t parent)
{
    struct micros_mfs_dirent dot;
    struct micros_mfs_dirent dotdot;
    enum micros_mfs_result result;

    micros_runtime_memset(&dot, 0, sizeof(dot));
    dot.inode = ino;
    dot.file_type = MICROS_MFS_DTYPE_DIR;
    dot.name_len = 1;
    dot.name[0] = '.';
    micros_runtime_memset(&dotdot, 0, sizeof(dotdot));
    dotdot.inode = parent;
    dotdot.file_type = MICROS_MFS_DTYPE_DIR;
    dotdot.name_len = 2;
    dotdot.name[0] = '.';
    dotdot.name[1] = '.';
    result = edit_dirent(request, ino, 0, &dot);

    return result == MICROS_MFS_RESULT_OK ? edit_dirent(request, ino, 1, &dotdot) : result;
}

static enum micros_mfs_result copy_symlink_target(struct mfs_request *request, uint32_t length)
{
    micros_grant_t grant = mfs_read_u32_le(request->message->payload + 24);

    if (grant == MICROS_GRANT_NONE || length == 0 || length > MICROS_MFS_SYMLINK_MAX) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    if (!request->backend->copy_from_caller(request->backend->context, request->message->source,
                                          grant, request->state->bounce, length)) {
        return MICROS_MFS_RESULT_GRANT;
    }
    for (uint32_t i = 0; i < length; ++i) {
        if (request->state->bounce[i] == 0) {
            return MICROS_MFS_RESULT_MALFORMED;
        }
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_create(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    bool symlink = request->message->type == MICROS_MFS_MESSAGE_SYMLINK;
    bool directory = request->message->type == MICROS_MFS_MESSAGE_MKDIR;
    bool fifo = request->message->type == MICROS_MFS_MESSAGE_MKFIFO;
    bool sock = request->message->type == MICROS_MFS_MESSAGE_MKSOCK;
    uint32_t permissions = mfs_read_u32_le(payload + 4);
    uint64_t timestamp = mfs_read_u64_le(payload + (symlink ? 40 : 32));
    uint32_t mode = directory ? MICROS_MFS_MODE_DIRECTORY
        : (fifo ? MICROS_MFS_MODE_FIFO
            : (sock ? MICROS_MFS_MODE_SOCKET : MICROS_MFS_MODE_REGULAR));
    struct component name;
    struct directory_search search;
    struct micros_mfs_disk_inode *inode;
    struct micros_mfs_disk_inode *parent;
    struct micros_mfs_dirent entry;
    uint32_t ino;
    uint32_t dir;
    enum micros_mfs_result result;

    if ((symlink && permissions != 0) || (!symlink
        && ((permissions & ~MICROS_MFS_MODE_PERMISSIONS) != 0 || !mfs_bytes_are_zero(payload + 40, 8)))) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &dir);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = copy_component(request, 16, false, &name);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = search_directory(request, dir, &name, &search);
    if (result != MICROS_MFS_RESULT_NOT_FOUND) {
        return result == MICROS_MFS_RESULT_OK ? MICROS_MFS_RESULT_EXISTS : result;
    }
    if (symlink) {
        result = copy_symlink_target(request, mfs_read_u32_le(payload + 28));
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        mode = MICROS_MFS_MODE_SYMLINK;
        permissions = 0777;
    }
    result = mfs_alloc_inode(request, &ino);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    inode = mfs_edit_inode(request, ino);
    if (inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    {
        uint32_t next_gen = inode->generation + 1;

        micros_runtime_memset(inode, 0, sizeof(*inode));
        inode->mode = mode | permissions;
        inode->generation = next_gen;
        inode->uid = mfs_read_u32_le(payload + (symlink ? 32 : 24));
        inode->gid = mfs_read_u32_le(payload + (symlink ? 36 : 28));
        inode->nlink = directory ? 2 : 1;
        inode->atime = timestamp;
        inode->mtime = timestamp;
        inode->ctime = timestamp;
    }
    if (directory) {
        result = mfs_initialize_directory(request, ino, dir);
    } else if (symlink) {
        result = mfs_write_file(request, ino, 0, mfs_read_u32_le(payload + 28), timestamp);
    }
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    make_entry(&entry, ino, mfs_dirent_type(mode), &name);
    result = edit_dirent(request, dir, search.free, &entry);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    parent = mfs_edit_inode(request, dir);
    parent->nlink += directory;
    parent->mtime = timestamp;
    parent->ctime = timestamp;
    reply_with_node(request, ino);
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_link(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint64_t timestamp = mfs_read_u64_le(payload + 32);
    struct component name;
    struct directory_search search;
    struct micros_mfs_dirent entry;
    struct micros_mfs_disk_inode *target;
    struct micros_mfs_disk_inode *parent;
    uint32_t ino;
    uint32_t dir;
    enum micros_mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 40, 8)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &dir);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = mfs_get_node(request, 16, &ino);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    uint16_t type = mfs_dirent_type(mfs_inode(request, ino)->mode);
    if (type == MICROS_MFS_DTYPE_DIR) {
        return MICROS_MFS_RESULT_IS_DIRECTORY;
    }
    if (mfs_inode(request, ino)->nlink == 0) {
        return MICROS_MFS_RESULT_NOT_FOUND;
    }
    result = copy_component(request, 24, false, &name);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = search_directory(request, dir, &name, &search);
    if (result != MICROS_MFS_RESULT_NOT_FOUND) {
        return result == MICROS_MFS_RESULT_OK ? MICROS_MFS_RESULT_EXISTS : result;
    }
    make_entry(&entry, ino, type, &name);
    result = edit_dirent(request, dir, search.free, &entry);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    target = mfs_edit_inode(request, ino);
    parent = mfs_edit_inode(request, dir);
    if (target == NULL || parent == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    ++target->nlink;
    if (timestamp != 0) {
        target->ctime = timestamp;
        parent->ctime = timestamp;
        parent->mtime = timestamp;
    }
    return MICROS_MFS_RESULT_OK;
}

static enum micros_mfs_result empty_directory(struct mfs_request *request, uint32_t ino)
{
    struct directory_search search;
    enum micros_mfs_result result = search_directory(request, ino, NULL, &search);

    if (result == MICROS_MFS_RESULT_OK) {
        return MICROS_MFS_RESULT_NOT_EMPTY;
    }
    return result == MICROS_MFS_RESULT_NOT_FOUND ? MICROS_MFS_RESULT_OK : result;
}

static enum micros_mfs_result remove_link(
    struct mfs_request *request, uint32_t ino, uint32_t dir, bool directory, uint64_t timestamp
)
{
    struct micros_mfs_disk_inode *parent = mfs_edit_inode(request, dir);
    struct micros_mfs_disk_inode *inode = mfs_edit_inode(request, ino);

    if (parent == NULL || inode == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    parent->nlink -= directory;
    inode->nlink = directory ? 0 : inode->nlink - 1;
    if (timestamp != 0) {
        parent->mtime = timestamp;
        parent->ctime = timestamp;
        inode->ctime = timestamp;
    }
    if (inode->nlink == 0 && request->state->open_refs[ino] == 0) {
        return mfs_reclaim_inode(request, ino);
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_unlink(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    bool directory = request->message->type == MICROS_MFS_MESSAGE_RMDIR;
    struct component name;
    struct directory_search search;
    uint32_t dir;
    enum micros_mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 32, 16)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &dir);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = copy_component(request, 16, false, &name);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    result = search_directory(request, dir, &name, &search);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    if ((search.entry.file_type == MICROS_MFS_DTYPE_DIR) != directory) {
        return directory ? MICROS_MFS_RESULT_NOT_DIRECTORY : MICROS_MFS_RESULT_IS_DIRECTORY;
    }
    if (request->state->swap_pinned_ino != 0U
        && search.entry.inode == request->state->swap_pinned_ino) {
        return MICROS_MFS_RESULT_BUSY;
    }
    if (directory) {
        result = empty_directory(request, search.entry.inode);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    {
        struct micros_mfs_dirent empty_entry;

        micros_runtime_memset(&empty_entry, 0, sizeof(empty_entry));
        result = edit_dirent(request, dir, search.found, &empty_entry);
    }
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    return remove_link(request, search.entry.inode, dir, directory, mfs_read_u64_le(payload + 24));
}

static enum micros_mfs_result check_move_parent(struct mfs_request *request, uint32_t ino, uint32_t dir)
{
    for (size_t i = 0; i < MICROS_MFS_INODE_CAPACITY; ++i) {
        const union micros_mfs_block *block;
        enum micros_mfs_result result;

        if (dir == ino) {
            return MICROS_MFS_RESULT_INVALID_OP;
        }
        if (dir == MICROS_MFS_ROOT_INODE) {
            return MICROS_MFS_RESULT_OK;
        }
        result = read_directory_block(request, dir, 0, &block);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        if (!mounted_dirent_valid(request, dir, 1, &block->dirents[1])) {
            return MICROS_MFS_RESULT_CORRUPT;
        }
        dir = block->dirents[1].inode;
    }
    return MICROS_MFS_RESULT_CORRUPT;
}

static enum micros_mfs_result move_link(
    struct mfs_request *request, uint32_t old_dir, uint32_t new_dir,
    const struct directory_search *source, const struct directory_search *destination,
    const struct component *new_name
)
{
    uint32_t ino = source->entry.inode;
    bool directory = source->entry.file_type == MICROS_MFS_DTYPE_DIR;
    bool replacing = destination->found != UINT32_MAX;
    uint64_t timestamp = mfs_read_u64_le(request->message->payload + 40);
    uint32_t position = destination->found;
    struct micros_mfs_dirent entry;
    enum micros_mfs_result result;
    struct micros_mfs_disk_inode *old_parent;
    struct micros_mfs_disk_inode *new_parent;
    struct micros_mfs_disk_inode *target;

    make_entry(&entry, ino, source->entry.file_type, new_name);
    if (!replacing) {
        position = old_dir == new_dir ? source->found : destination->free;
    }
    result = edit_dirent(request, new_dir, position, &entry);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    if (old_dir != new_dir || position != source->found) {
        struct micros_mfs_dirent empty_entry;

        micros_runtime_memset(&empty_entry, 0, sizeof(empty_entry));
        result = edit_dirent(request, old_dir, source->found, &empty_entry);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    if (replacing) {
        result = remove_link(request, destination->entry.inode, new_dir, directory, timestamp);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    if (directory && old_dir != new_dir) {
        struct micros_mfs_dirent dotdot;

        micros_runtime_memset(&dotdot, 0, sizeof(dotdot));
        dotdot.inode = new_dir;
        dotdot.file_type = MICROS_MFS_DTYPE_DIR;
        dotdot.name_len = 2;
        dotdot.name[0] = '.';
        dotdot.name[1] = '.';
        result = edit_dirent(request, ino, 1, &dotdot);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    old_parent = mfs_edit_inode(request, old_dir);
    new_parent = mfs_edit_inode(request, new_dir);
    target = mfs_edit_inode(request, ino);
    if (old_parent == NULL || new_parent == NULL || target == NULL) {
        return MICROS_MFS_RESULT_IO;
    }
    if (directory && old_dir != new_dir) {
        --old_parent->nlink;
        ++new_parent->nlink;
    }
    if (timestamp != 0) {
        old_parent->mtime = old_parent->ctime = timestamp;
        new_parent->mtime = new_parent->ctime = timestamp;
        target->ctime = timestamp;
    }
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_rename(struct mfs_request *request)
{
    struct component old_name;
    struct component new_name;
    struct directory_search source;
    struct directory_search destination;
    uint32_t old_dir;
    uint32_t new_dir;
    bool directory;
    enum micros_mfs_result result;

    if (mfs_read_u32_le(request->message->payload + 4) != 0) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &old_dir);
    if (result == MICROS_MFS_RESULT_OK) {
        result = get_directory(request, 24, &new_dir);
    }
    if (result == MICROS_MFS_RESULT_OK) {
        result = copy_component(request, 16, false, &old_name);
    }
    if (result == MICROS_MFS_RESULT_OK) {
        result = copy_component(request, 32, false, &new_name);
    }
    if (result == MICROS_MFS_RESULT_OK) {
        result = search_directory(request, old_dir, &old_name, &source);
    }
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    if (request->state->swap_pinned_ino != 0U
        && source.entry.inode == request->state->swap_pinned_ino) {
        return MICROS_MFS_RESULT_BUSY;
    }
    directory = source.entry.file_type == MICROS_MFS_DTYPE_DIR;
    result = search_directory(request, new_dir, &new_name, &destination);
    if (result == MICROS_MFS_RESULT_OK) {
        if (request->state->swap_pinned_ino != 0U
            && destination.entry.inode == request->state->swap_pinned_ino) {
            return MICROS_MFS_RESULT_BUSY;
        }
        if (destination.entry.inode == source.entry.inode) {
            return MICROS_MFS_RESULT_OK;
        }
        if ((destination.entry.file_type == MICROS_MFS_DTYPE_DIR) != directory) {
            return directory ? MICROS_MFS_RESULT_NOT_DIRECTORY : MICROS_MFS_RESULT_IS_DIRECTORY;
        }
        if (directory) {
            result = empty_directory(request, destination.entry.inode);
            if (result != MICROS_MFS_RESULT_OK) {
                return result;
            }
        }
    } else if (result != MICROS_MFS_RESULT_NOT_FOUND) {
        return result;
    }
    if (directory && old_dir != new_dir) {
        result = check_move_parent(request, source.entry.inode, new_dir);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    return move_link(request, old_dir, new_dir, &source, &destination, &new_name);
}

enum micros_mfs_result mfs_getdents(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t flags = mfs_read_u32_le(payload + 4);
    uint32_t cursor = mfs_read_u32_le(payload + 16);
    micros_grant_t grant = mfs_read_u32_le(payload + 20);
    uint32_t capacity = mfs_read_u32_le(payload + 24);
    bool ext = (flags & MICROS_MFS_GETDENTS_FLAG_EXT) != 0;
    size_t rec_size = ext ? MICROS_MFS_DIRENT_EXT_SIZE : MICROS_MFS_DIRENT_SIZE;
    uint32_t dir;
    uint32_t end;
    size_t written = 0;
    enum micros_mfs_result result;

    if ((flags & ~MICROS_MFS_GETDENTS_FLAG_EXT) != 0 || !mfs_bytes_are_zero(payload + 28, 20)
        || grant == MICROS_GRANT_NONE || capacity < rec_size
        || capacity > MICROS_MFS_TRANSFER_MAX) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = get_directory(request, 8, &dir);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    end = (uint32_t)(mfs_inode(request, dir)->size / MICROS_MFS_DIRENT_SIZE);
    if (cursor > end) {
        return MICROS_MFS_RESULT_RANGE;
    }
    while (cursor < end && capacity - written >= rec_size) {
        const union micros_mfs_block *block;
        size_t slot = cursor % MICROS_MFS_DIRENTS_PER_BLOCK;

        result = read_directory_block(request, dir, cursor / MICROS_MFS_DIRENTS_PER_BLOCK, &block);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
        for (; slot < MICROS_MFS_DIRENTS_PER_BLOCK && capacity - written >= rec_size;
             ++slot, ++cursor) {
            if (!mounted_dirent_valid(request, dir, cursor, &block->dirents[slot])) {
                return MICROS_MFS_RESULT_CORRUPT;
            }
            if (block->dirents[slot].inode != 0) {
                if (ext) {
                    struct micros_mfs_dirent_ext rec;

                    micros_runtime_memset(&rec, 0, sizeof(rec));
                    rec.inode = block->dirents[slot].inode;
                    rec.generation = mfs_inode(request, block->dirents[slot].inode)->generation;
                    rec.name_len = block->dirents[slot].name_len;
                    rec.file_type = block->dirents[slot].file_type;
                    rec.reserved = 0;

                    micros_runtime_memcpy(rec.name, block->dirents[slot].name, MICROS_MFS_NAME_MAX);
                    micros_runtime_memcpy(request->state->bounce + written, &rec, rec_size);
                } else {
                    micros_runtime_memcpy(request->state->bounce + written, &block->dirents[slot],
                                          MICROS_MFS_DIRENT_SIZE);
                }
                written += rec_size;
            }
        }
    }
    if (written != 0 && !request->backend->copy_to_caller(request->backend->context,
            request->message->source, grant, request->state->bounce, written)) {
        return MICROS_MFS_RESULT_GRANT;
    }
    request->reply.aux[0] = (uint32_t)written;
    request->reply.aux[1] = cursor;
    request->reply.aux[2] = cursor == end;
    return MICROS_MFS_RESULT_OK;
}

enum micros_mfs_result mfs_putnode(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    uint32_t ino;
    uint32_t *references;
    enum micros_mfs_result result;

    if (mfs_read_u32_le(payload + 4) != 0 || !mfs_bytes_are_zero(payload + 16, 32)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    result = mfs_get_node(request, 8, &ino);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    references = &request->state->open_refs[ino];
    if (ino == MICROS_MFS_ROOT_INODE && *references == 1) {
        return MICROS_MFS_RESULT_STATE;
    }
    if (*references == 1 && mfs_inode(request, ino)->nlink == 0) {
        result = mfs_reclaim_inode(request, ino);
        if (result != MICROS_MFS_RESULT_OK) {
            return result;
        }
    }
    --*references;
    if (*references == 0) {
        mfs_purge_locks(request->state, ino);
    }
    return MICROS_MFS_RESULT_OK;
}
