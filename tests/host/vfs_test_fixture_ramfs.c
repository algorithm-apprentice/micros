#include "tests/host/vfs_test_fixture_internal.h"

#include <string.h>

struct fixture_lookup_context {
    const uint8_t *path;
    size_t path_length;
    size_t current_slot;
    size_t root_slot;
    bool trailing_separator;
};

static uint64_t node_handle(size_t slot, uint32_t generation)
{
    return (uint64_t)generation << 32 | slot;
}

static bool decode_handle(
    uint64_t handle,
    size_t *slot,
    uint32_t *generation
)
{
    uint16_t decoded_slot = (uint16_t)handle;
    uint16_t reserved = (uint16_t)(handle >> 16);
    uint32_t decoded_generation = (uint32_t)(handle >> 32);

    if (
        handle == 0
        || reserved != 0
        || decoded_slot >= MICROS_RAMFS_NODE_CAPACITY
        || decoded_generation == 0
    ) {
        return false;
    }
    *slot = decoded_slot;
    *generation = decoded_generation;
    return true;
}

static struct vfs_test_node *resolve_node(
    struct vfs_test_fixture *fixture,
    uint64_t handle
)
{
    size_t slot;
    uint32_t generation;

    if (
        !decode_handle(handle, &slot, &generation)
        || !fixture->nodes[slot].live
        || fixture->nodes[slot].generation != generation
    ) {
        return NULL;
    }
    return &fixture->nodes[slot];
}

static bool mode_is_directory(uint32_t mode)
{
    return (
        mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_DIRECTORY;
}

static bool node_name_equals(
    const struct vfs_test_node *node,
    const uint8_t *name,
    size_t name_length
)
{
    return (
        node->name_length == name_length
        && memcmp(node->name, name, name_length) == 0
    );
}

static bool find_child(
    const struct vfs_test_fixture *fixture,
    size_t parent,
    const uint8_t *name,
    size_t name_length,
    size_t *slot
)
{
    size_t index;

    for (
        index = 1;
        index < MICROS_RAMFS_NODE_CAPACITY;
        ++index
    ) {
        if (
            fixture->nodes[index].live
            && !fixture->nodes[index].unlinked
            && fixture->nodes[index].parent == parent
            && node_name_equals(
                &fixture->nodes[index],
                name,
                name_length
            )
        ) {
            *slot = index;
            return true;
        }
    }
    return false;
}

static enum micros_ramfs_result lookup_resolve_authority(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct fixture_lookup_context *selected
)
{
    struct vfs_test_backend_grant *grant = request->path != NULL
        ? NULL
        : vfs_test_fixture_lookup_backend_grant(
            fixture,
            request->grant,
            fixture->ramfs_endpoint,
            MICROS_GRANT_PERMISSION_READ,
            request->length
        );
    struct vfs_test_node *start = resolve_node(
        fixture,
        request->start
    );
    struct vfs_test_node *root = resolve_node(
        fixture,
        request->root
    );

    if (
        (request->path == NULL && grant == NULL)
        || start == NULL
        || root == NULL
        || start->backend_references == 0
        || root->backend_references == 0
        || request->length == 0
        || request->length > MICROS_RAMFS_PATH_MAX
    ) {
        return (request->path == NULL && grant == NULL)
            ? MICROS_RAMFS_RESULT_GRANT
            : MICROS_RAMFS_RESULT_NODE;
    }
    selected->path = request->path != NULL ? request->path : grant->local;
    selected->path_length = request->length;
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result lookup_select_start(
    const struct micros_vfs_ramfs_request *request,
    struct fixture_lookup_context *selected
)
{
    uint32_t generation;

    if (
        selected->path[selected->path_length - 1] != 0
        || memchr(
            selected->path,
            0,
            selected->path_length - 1
        ) != NULL
    ) {
        return MICROS_RAMFS_RESULT_MALFORMED;
    }
    if (
        !decode_handle(
            request->start,
            &selected->current_slot,
            &generation
        )
        || !decode_handle(
            request->root,
            &selected->root_slot,
            &generation
        )
    ) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (
        selected->path_length > 1
        && selected->path[0] == '/'
    ) {
        selected->current_slot = selected->root_slot;
    }
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result lookup_walk_component(
    const struct vfs_test_fixture *fixture,
    const struct fixture_lookup_context *selected,
    size_t component_start,
    size_t component_length,
    size_t *current_slot
)
{
    size_t child_slot;

    if (component_length > MICROS_RAMFS_NAME_MAX) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    if (!mode_is_directory(fixture->nodes[*current_slot].mode)) {
        return (fixture->nodes[*current_slot].mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_RAMFS_MODE_SYMLINK
            ? MICROS_RAMFS_RESULT_SYMLINK : MICROS_RAMFS_RESULT_NOT_DIRECTORY;
    }
    if (
        component_length == 1
        && selected->path[component_start] == '.'
    ) {
        return MICROS_RAMFS_RESULT_OK;
    }
    if (
        component_length == 2
        && selected->path[component_start] == '.'
        && selected->path[component_start + 1] == '.'
    ) {
        if (fixture->nodes[*current_slot].unlinked) {
            return MICROS_RAMFS_RESULT_NOT_FOUND;
        }
        if (*current_slot != selected->root_slot) {
            *current_slot = fixture->nodes[*current_slot].parent;
        }
        return MICROS_RAMFS_RESULT_OK;
    }
    if (
        !find_child(
            fixture,
            *current_slot,
            &selected->path[component_start],
            component_length,
            &child_slot
        )
    ) {
        return MICROS_RAMFS_RESULT_NOT_FOUND;
    }
    *current_slot = child_slot;
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result lookup_walk_path(
    const struct vfs_test_fixture *fixture,
    struct fixture_lookup_context *selected
)
{
    size_t index = 0;

    while (index + 1 < selected->path_length) {
        enum micros_ramfs_result result;
        size_t component_start;
        size_t component_length;

        while (
            index + 1 < selected->path_length
            && selected->path[index] == '/'
        ) {
            selected->trailing_separator = true;
            ++index;
        }
        if (index + 1 >= selected->path_length) {
            break;
        }
        selected->trailing_separator = false;
        component_start = index;
        while (
            index + 1 < selected->path_length
            && selected->path[index] != '/'
        ) {
            ++index;
        }
        component_length = index - component_start;
        result = lookup_walk_component(
            fixture,
            selected,
            component_start,
            component_length,
            &selected->current_slot
        );
        if (result != MICROS_RAMFS_RESULT_OK) {
            return result;
        }
    }
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result lookup_publish(
    struct vfs_test_fixture *fixture,
    const struct fixture_lookup_context *selected,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_node *node =
        &fixture->nodes[selected->current_slot];

    if (
        selected->trailing_separator
        && !mode_is_directory(node->mode)
    ) {
        return (node->mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_RAMFS_MODE_SYMLINK
            ? MICROS_RAMFS_RESULT_SYMLINK : MICROS_RAMFS_RESULT_NOT_DIRECTORY;
    }
    ++node->backend_references;
    response->node = node_handle(
        selected->current_slot,
        node->generation
    );
    response->file_size = node->size;
    response->mode = node->mode;
    response->position = (uint64_t)node->uid | ((uint64_t)node->gid << 32);
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_lookup(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct fixture_lookup_context selected = {0};
    enum micros_ramfs_result result;

    result = lookup_resolve_authority(
        fixture,
        request,
        &selected
    );
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    result = lookup_select_start(request, &selected);
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    result = lookup_walk_path(fixture, &selected);
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    return lookup_publish(fixture, &selected, response);
}

static enum micros_ramfs_result fixture_create(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    bool directory,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_backend_grant *grant;
    struct vfs_test_node *parent;
    size_t parent_slot;
    uint32_t parent_generation;
    size_t name_length;
    size_t existing;
    size_t free_slot;

    grant = vfs_test_fixture_lookup_backend_grant(
        fixture,
        request->grant,
        fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_READ,
        request->length
    );
    parent = resolve_node(fixture, request->node);
    if (
        grant == NULL
        || parent == NULL
        || parent->backend_references == 0
        || !mode_is_directory(parent->mode)
        || request->length < 2
        || request->length > MICROS_RAMFS_NAME_MAX + 1
    ) {
        if (grant == NULL) {
            return MICROS_RAMFS_RESULT_GRANT;
        }
        if (parent == NULL || parent->backend_references == 0) {
            return MICROS_RAMFS_RESULT_NODE;
        }
        return MICROS_RAMFS_RESULT_NOT_DIRECTORY;
    }
    if (parent->unlinked) {
        return MICROS_RAMFS_RESULT_NOT_FOUND;
    }
    name_length = request->length - 1;
    if (
        grant->local[name_length] != 0
        || memchr(grant->local, 0, name_length) != NULL
        || memchr(grant->local, '/', name_length) != NULL
        || (
            name_length == 1
            && grant->local[0] == '.'
        )
        || (
            name_length == 2
            && grant->local[0] == '.'
            && grant->local[1] == '.'
        )
    ) {
        return MICROS_RAMFS_RESULT_MALFORMED;
    }
    if (
        !decode_handle(
            request->node,
            &parent_slot,
            &parent_generation
        )
    ) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (
        find_child(
            fixture,
            parent_slot,
            grant->local,
            name_length,
            &existing
        )
    ) {
        return MICROS_RAMFS_RESULT_EXISTS;
    }
    for (
        free_slot = 1;
        free_slot < MICROS_RAMFS_NODE_CAPACITY;
        ++free_slot
    ) {
        if (!fixture->nodes[free_slot].live) {
            break;
        }
    }
    if (free_slot == MICROS_RAMFS_NODE_CAPACITY) {
        return MICROS_RAMFS_RESULT_NO_SPACE;
    }
    uint32_t next_gen = fixture->nodes[free_slot].generation + 1;

    memset(&fixture->nodes[free_slot], 0, sizeof(fixture->nodes[free_slot]));
    fixture->nodes[free_slot].live = true;
    fixture->nodes[free_slot].generation = next_gen;
    fixture->nodes[free_slot].mode = request->mode;
    fixture->nodes[free_slot].uid = request->uid;
    fixture->nodes[free_slot].gid = request->gid;
    fixture->nodes[free_slot].backend_references =
        request->operation == MICROS_VFS_RAMFS_CREATE ? 1 : 0;
    fixture->nodes[free_slot].parent = (uint16_t)parent_slot;
    fixture->nodes[free_slot].name_length =
        (uint16_t)name_length;
    memcpy(
        fixture->nodes[free_slot].name,
        grant->local,
        name_length
    );
    (void)directory;
    if (request->operation == MICROS_VFS_RAMFS_CREATE) {
        response->node = node_handle(free_slot, next_gen);
        response->mode = request->mode;
        response->position = (uint64_t)request->uid | ((uint64_t)request->gid << 32);
    }
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_read(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_backend_grant *grant;
    struct vfs_test_node *node = resolve_node(
        fixture,
        request->node
    );
    size_t count;

    if (node == NULL || node->backend_references == 0) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (mode_is_directory(node->mode)) {
        return MICROS_RAMFS_RESULT_IS_DIRECTORY;
    }
    if (
        request->file_offset > node->size
        || request->count > MICROS_RAMFS_TRANSFER_MAX
    ) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    grant = vfs_test_fixture_lookup_backend_grant(
        fixture,
        request->grant,
        fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_WRITE,
        request->count
    );
    if (grant == NULL) {
        return MICROS_RAMFS_RESULT_GRANT;
    }
    count = request->count;
    if (count > node->size - (size_t)request->file_offset) {
        count = node->size - (size_t)request->file_offset;
    }
    memcpy(
        grant->local,
        &node->data[request->file_offset],
        count
    );
    response->file_size = node->size;
    response->position = request->file_offset + count;
    response->count = (uint32_t)count;
    if (fixture->corrupt_read_count && response->count != 0) {
        --response->count;
        --response->position;
    }
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_write(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_backend_grant *grant;
    struct vfs_test_node *node = resolve_node(
        fixture,
        request->node
    );
    uint64_t end;

    if (node == NULL || node->backend_references == 0) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (mode_is_directory(node->mode)) {
        return MICROS_RAMFS_RESULT_IS_DIRECTORY;
    }
    if (
        request->count > MICROS_RAMFS_TRANSFER_MAX
        || UINT64_MAX - request->file_offset < request->count
    ) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    end = request->file_offset + request->count;
    if (end > VFS_TEST_NODE_DATA_CAPACITY) {
        return MICROS_RAMFS_RESULT_NO_SPACE;
    }
    grant = vfs_test_fixture_lookup_backend_grant(
        fixture,
        request->grant,
        fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_READ,
        request->count
    );
    if (grant == NULL) {
        return MICROS_RAMFS_RESULT_GRANT;
    }
    if (request->file_offset > node->size) {
        memset(
            &node->data[node->size],
            0,
            request->file_offset - node->size
        );
    }
    memcpy(
        &node->data[request->file_offset],
        grant->local,
        request->count
    );
    if (end > node->size) {
        node->size = end;
    }
    response->file_size = node->size;
    response->position = end;
    response->count = request->count;
    return MICROS_RAMFS_RESULT_OK;
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64_le(uint8_t *bytes, uint64_t value)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static bool directory_record(
    const struct vfs_test_fixture *fixture,
    size_t directory_slot,
    uint64_t cursor,
    uint64_t *handle,
    uint32_t *mode,
    const uint8_t **name,
    size_t *name_length
)
{
    static const uint8_t dot[] = ".";
    static const uint8_t dotdot[] = "..";

    if (cursor == 0) {
        *handle = node_handle(
            directory_slot,
            fixture->nodes[directory_slot].generation
        );
        *mode = fixture->nodes[directory_slot].mode;
        *name = dot;
        *name_length = 1;
        return true;
    }
    if (cursor == 1) {
        size_t parent = fixture->nodes[directory_slot].parent;

        *handle = node_handle(
            parent,
            fixture->nodes[parent].generation
        );
        *mode = fixture->nodes[parent].mode;
        *name = dotdot;
        *name_length = 2;
        return true;
    }
    if (cursor < MICROS_RAMFS_DIRECTORY_CURSOR_END) {
        size_t slot = cursor - 2;

        if (
            slot < MICROS_RAMFS_NODE_CAPACITY
            && fixture->nodes[slot].live
            && fixture->nodes[slot].parent == directory_slot
            && slot != directory_slot
        ) {
            *handle = node_handle(
                slot,
                fixture->nodes[slot].generation
            );
            *mode = fixture->nodes[slot].mode;
            *name = fixture->nodes[slot].name;
            *name_length = fixture->nodes[slot].name_length;
            return true;
        }
    }
    return false;
}

static enum micros_ramfs_result fixture_getdents(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_backend_grant *grant;
    struct vfs_test_node *node = resolve_node(
        fixture,
        request->node
    );
    size_t directory_slot;
    uint32_t generation;
    uint64_t cursor;
    size_t output_count = 0;

    if (node == NULL || node->backend_references == 0) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (!mode_is_directory(node->mode)) {
        return MICROS_RAMFS_RESULT_NOT_DIRECTORY;
    }
    if (
        request->cursor > MICROS_RAMFS_DIRECTORY_CURSOR_END
        || request->count < MICROS_RAMFS_DIRECTORY_RECORD_SIZE
        || request->count > MICROS_RAMFS_TRANSFER_MAX
        || (
            request->count % MICROS_RAMFS_DIRECTORY_RECORD_SIZE
        ) != 0
    ) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    grant = vfs_test_fixture_lookup_backend_grant(
        fixture,
        request->grant,
        fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_WRITE,
        request->count
    );
    if (grant == NULL) {
        return MICROS_RAMFS_RESULT_GRANT;
    }
    if (
        !decode_handle(
            request->node,
            &directory_slot,
            &generation
        )
    ) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    cursor = request->cursor;
    while (cursor < MICROS_RAMFS_DIRECTORY_CURSOR_END) {
        uint64_t handle;
        uint32_t mode;
        const uint8_t *name;
        size_t name_length;
        uint8_t *record;

        if (
            !directory_record(
                fixture,
                directory_slot,
                cursor,
                &handle,
                &mode,
                &name,
                &name_length
            )
        ) {
            ++cursor;
            continue;
        }
        if (
            output_count + MICROS_RAMFS_DIRECTORY_RECORD_SIZE
                > request->count
        ) {
            break;
        }
        record = &grant->local[output_count];
        memset(record, 0, MICROS_RAMFS_DIRECTORY_RECORD_SIZE);
        write_u64_le(&record[0], handle);
        write_u32_le(&record[8], mode);
        write_u32_le(&record[12], (uint32_t)name_length);
        memcpy(&record[16], name, name_length);
        output_count += MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        ++cursor;
    }
    response->position = cursor;
    response->count = (uint32_t)output_count;
    if (
        fixture->corrupt_directory_record
        && output_count != 0
    ) {
        grant->local[
            MICROS_RAMFS_DIRECTORY_RECORD_SIZE - 1
        ] = UINT8_C(0xff);
    }
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_putnode(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request
)
{
    struct vfs_test_node *node = resolve_node(
        fixture,
        request->node
    );

    ++fixture->putnode_calls;
    fixture->putnode_count += request->count;
    fixture->last_putnode = request->node;
    fixture->last_putnode_count = request->count;
    if (
        node == NULL
        || request->count == 0
        || node->backend_references < request->count
        || (
            node == &fixture->nodes[0]
            && node->backend_references == request->count
        )
    ) {
        return MICROS_RAMFS_RESULT_REFERENCE;
    }
    node->backend_references -= request->count;
    if (node->backend_references == 0 && node->unlinked) {
        uint32_t saved_gen = node->generation;

        memset(node, 0, sizeof(*node));
        node->generation = saved_gen;
    }
    return MICROS_RAMFS_RESULT_OK;
}

static bool fixture_has_children(const struct vfs_test_fixture *fixture, size_t dir_slot)
{
    for (size_t i = 1; i < MICROS_RAMFS_NODE_CAPACITY; ++i) {
        if (fixture->nodes[i].live && !fixture->nodes[i].unlinked
            && fixture->nodes[i].parent == dir_slot) {
            return true;
        }
    }
    return false;
}

static bool fixture_is_ancestor(
    const struct vfs_test_fixture *fixture, size_t ancestor, size_t slot
)
{
    for (size_t step = 0; step < MICROS_RAMFS_NODE_CAPACITY; ++step) {
        if (slot == ancestor) {
            return true;
        }
        if (slot == 0) {
            return false;
        }
        slot = fixture->nodes[slot].parent;
    }
    return false;
}

static void fixture_detach_or_reclaim(struct vfs_test_node *node)
{
    node->unlinked = true;
    node->name_length = 0;
    memset(node->name, 0, sizeof(node->name));
    if (node->backend_references == 0) {
        uint32_t saved_gen = node->generation;

        memset(node, 0, sizeof(*node));
        node->generation = saved_gen;
    }
}

static enum micros_ramfs_result fixture_unlink_or_rmdir(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request
)
{
    bool is_rmdir = request->operation == MICROS_VFS_RAMFS_RMDIR;
    struct vfs_test_node *parent = resolve_node(fixture, request->node);
    struct vfs_test_backend_grant *grant;
    size_t parent_slot;
    uint32_t parent_gen;
    size_t target_slot;

    if (parent == NULL || parent->backend_references == 0
        || !decode_handle(request->node, &parent_slot, &parent_gen)) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (!mode_is_directory(parent->mode)) {
        return MICROS_RAMFS_RESULT_NOT_DIRECTORY;
    }
    grant = vfs_test_fixture_lookup_backend_grant(
        fixture, request->grant, fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_READ, request->length
    );
    if (grant == NULL) {
        return MICROS_RAMFS_RESULT_GRANT;
    }
    if (!find_child(fixture, parent_slot, grant->local, request->length - 1, &target_slot)) {
        return MICROS_RAMFS_RESULT_NOT_FOUND;
    }
    if (mode_is_directory(fixture->nodes[target_slot].mode) != is_rmdir) {
        return is_rmdir ? MICROS_RAMFS_RESULT_NOT_DIRECTORY : MICROS_RAMFS_RESULT_IS_DIRECTORY;
    }
    if (is_rmdir && fixture_has_children(fixture, target_slot)) {
        return MICROS_RAMFS_RESULT_NOT_EMPTY;
    }
    fixture_detach_or_reclaim(&fixture->nodes[target_slot]);
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_rename(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request
)
{
    struct vfs_test_node *old_parent = resolve_node(fixture, request->start);
    struct vfs_test_node *new_parent = resolve_node(fixture, request->root);
    struct vfs_test_backend_grant *grant;
    size_t old_parent_slot;
    size_t new_parent_slot;
    uint32_t gen;
    size_t src_slot;
    size_t dst_slot = 0;
    bool dst_found;
    bool src_is_dir;

    if (old_parent == NULL || new_parent == NULL
        || !decode_handle(request->start, &old_parent_slot, &gen)
        || !decode_handle(request->root, &new_parent_slot, &gen)) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    grant = vfs_test_fixture_lookup_backend_grant(
        fixture, request->grant, fixture->ramfs_endpoint,
        MICROS_GRANT_PERMISSION_READ, request->length + request->count
    );
    if (grant == NULL) {
        return MICROS_RAMFS_RESULT_GRANT;
    }
    if (!find_child(fixture, old_parent_slot, grant->local, request->length - 1, &src_slot)) {
        return MICROS_RAMFS_RESULT_NOT_FOUND;
    }
    src_is_dir = mode_is_directory(fixture->nodes[src_slot].mode);
    dst_found = find_child(
        fixture, new_parent_slot, grant->local + request->length, request->count - 1, &dst_slot
    );
    if (dst_found) {
        if (dst_slot == src_slot) {
            return MICROS_RAMFS_RESULT_OK;
        }
        if (mode_is_directory(fixture->nodes[dst_slot].mode) != src_is_dir) {
            return src_is_dir
                ? MICROS_RAMFS_RESULT_NOT_DIRECTORY : MICROS_RAMFS_RESULT_IS_DIRECTORY;
        }
        if (src_is_dir && fixture_has_children(fixture, dst_slot)) {
            return MICROS_RAMFS_RESULT_NOT_EMPTY;
        }
    }
    if (src_is_dir && old_parent_slot != new_parent_slot
        && fixture_is_ancestor(fixture, src_slot, new_parent_slot)) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    if (dst_found) {
        fixture_detach_or_reclaim(&fixture->nodes[dst_slot]);
    }
    fixture->nodes[src_slot].parent = (uint16_t)new_parent_slot;
    fixture->nodes[src_slot].name_length = (uint16_t)(request->count - 1);
    memset(fixture->nodes[src_slot].name, 0, sizeof(fixture->nodes[src_slot].name));
    memcpy(fixture->nodes[src_slot].name, grant->local + request->length, request->count - 1);
    return MICROS_RAMFS_RESULT_OK;
}

static enum micros_ramfs_result fixture_truncate(
    struct vfs_test_fixture *fixture,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_node *node = resolve_node(fixture, request->node);

    if (node == NULL || node->backend_references == 0) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    if (mode_is_directory(node->mode)) {
        return MICROS_RAMFS_RESULT_IS_DIRECTORY;
    }
    if ((node->mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_REGULAR) {
        return MICROS_RAMFS_RESULT_STATE;
    }
    if (request->file_offset > VFS_TEST_NODE_DATA_CAPACITY) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    if (request->file_offset < node->size) {
        memset(
            &node->data[request->file_offset], 0,
            (size_t)(node->size - request->file_offset)
        );
    }
    node->size = request->file_offset;
    response->file_size = node->size;
    return MICROS_RAMFS_RESULT_OK;
}

enum micros_vfs_backend_status vfs_test_fixture_ramfs_call(
    void *context,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    struct vfs_test_fixture *fixture = context;
    enum micros_ramfs_result result;

    ++fixture->ramfs_calls;
    if (
        fixture->force_ramfs_invariant
        || request == NULL
        || response == NULL
    ) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    memset(response, 0, sizeof(*response));
    if (
        fixture->inject_ramfs_result
        && request->operation
            == fixture->injected_ramfs_operation
    ) {
        fixture->inject_ramfs_result = false;
        response->result = fixture->injected_ramfs_result;
        return MICROS_VFS_BACKEND_OK;
    }
    switch (request->operation) {
    case MICROS_VFS_RAMFS_MOUNT:
        if (fixture->mounted) {
            result = MICROS_RAMFS_RESULT_STATE;
            break;
        }
        fixture->mounted = true;
        ++fixture->nodes[0].backend_references;
        response->node = node_handle(
            0,
            fixture->nodes[0].generation
        );
        response->mode = fixture->nodes[0].mode;
        response->position = (uint64_t)fixture->nodes[0].uid
            | ((uint64_t)fixture->nodes[0].gid << 32);
        result = MICROS_RAMFS_RESULT_OK;
        break;
    case MICROS_VFS_RAMFS_LOOKUP:
        if (
            request->length < 2
            || request->length > MICROS_RAMFS_PATH_MAX
        ) {
            return MICROS_VFS_BACKEND_INVARIANT;
        }
        result = fixture_lookup(fixture, request, response);
        break;
    case MICROS_VFS_RAMFS_CREATE:
        result = fixture_create(
            fixture,
            request,
            false,
            response
        );
        break;
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        result = fixture_create(
            fixture,
            request,
            true,
            response
        );
        break;
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR:
        result = fixture_unlink_or_rmdir(fixture, request);
        break;
    case MICROS_VFS_RAMFS_RENAME:
        result = fixture_rename(fixture, request);
        break;
    case MICROS_VFS_RAMFS_TRUNCATE:
        result = fixture_truncate(fixture, request, response);
        break;
    case MICROS_VFS_RAMFS_SETATTR: {
        struct vfs_test_node *node = resolve_node(fixture, request->node);

        if (node == NULL) {
            result = MICROS_RAMFS_RESULT_NODE;
            break;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0) {
            node->mode = (node->mode & MICROS_RAMFS_MODE_TYPE_MASK) | request->mode;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0) {
            node->uid = request->uid;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0) {
            node->gid = request->gid;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0) {
            node->atime_ns = request->atime_ns;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0) {
            node->mtime_ns = request->mtime_ns;
        }
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0) {
            node->ctime_ns = request->ctime_ns;
        }
        response->node = request->node;
        response->file_size = node->size;
        response->mode = node->mode;
        response->position = (uint64_t)node->uid | ((uint64_t)node->gid << 32);
        result = MICROS_RAMFS_RESULT_OK;
        break;
    }
    case MICROS_VFS_RAMFS_STAT_META: {
        struct vfs_test_node *node = resolve_node(fixture, request->node);

        if (node == NULL || node->backend_references == 0) {
            result = MICROS_RAMFS_RESULT_NODE;
            break;
        }
        response->node = node->atime_ns;
        response->file_size = node->mtime_ns;
        response->position = node->ctime_ns;
        response->count = node->unlinked ? 0U : (mode_is_directory(node->mode) ? 2U : 1U);
        response->mode = node->mode;
        result = MICROS_RAMFS_RESULT_OK;
        break;
    }
    case MICROS_VFS_RAMFS_SYMLINK: {
        struct vfs_test_node *parent = resolve_node(fixture, request->node);
        struct vfs_test_backend_grant *grant = vfs_test_fixture_lookup_backend_grant(
            fixture, request->grant, fixture->ramfs_endpoint, MICROS_GRANT_PERMISSION_READ,
            (size_t)request->length + (size_t)request->count
        );
        size_t parent_slot;
        uint32_t parent_gen;
        size_t existing;
        size_t free_slot;

        if (grant == NULL) {
            result = MICROS_RAMFS_RESULT_GRANT;
            break;
        }
        if (parent == NULL || parent->backend_references == 0) {
            result = MICROS_RAMFS_RESULT_NODE;
            break;
        }
        if (!mode_is_directory(parent->mode)) {
            result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
            break;
        }
        if (parent->unlinked) {
            result = MICROS_RAMFS_RESULT_NOT_FOUND;
            break;
        }
        if (request->length < 2 || request->length > MICROS_RAMFS_NAME_MAX + 1
            || request->count == 0 || request->count > MICROS_RAMFS_SYMLINK_MAX) {
            result = MICROS_RAMFS_RESULT_RANGE;
            break;
        }
        size_t name_len = request->length - 1;
        if (grant->local[name_len] != 0 || memchr(grant->local, 0, name_len) != NULL
            || memchr(grant->local, '/', name_len) != NULL
            || memchr(grant->local + request->length, 0, request->count) != NULL) {
            result = MICROS_RAMFS_RESULT_MALFORMED;
            break;
        }
        if (!decode_handle(request->node, &parent_slot, &parent_gen)) {
            result = MICROS_RAMFS_RESULT_NODE;
            break;
        }
        if (find_child(fixture, parent_slot, grant->local, name_len, &existing)) {
            result = MICROS_RAMFS_RESULT_EXISTS;
            break;
        }
        for (free_slot = 1; free_slot < MICROS_RAMFS_NODE_CAPACITY; ++free_slot) {
            if (!fixture->nodes[free_slot].live) {
                break;
            }
        }
        if (free_slot == MICROS_RAMFS_NODE_CAPACITY) {
            result = MICROS_RAMFS_RESULT_NO_SPACE;
            break;
        }
        uint32_t next_gen = fixture->nodes[free_slot].generation + 1;
        memset(&fixture->nodes[free_slot], 0, sizeof(fixture->nodes[free_slot]));
        fixture->nodes[free_slot].live = true;
        fixture->nodes[free_slot].generation = next_gen;
        fixture->nodes[free_slot].mode = MICROS_RAMFS_MODE_SYMLINK | UINT32_C(0777);
        fixture->nodes[free_slot].uid = request->uid;
        fixture->nodes[free_slot].gid = request->gid;
        fixture->nodes[free_slot].size = request->count;
        fixture->nodes[free_slot].parent = (uint16_t)parent_slot;
        fixture->nodes[free_slot].name_length = (uint16_t)name_len;
        memcpy(fixture->nodes[free_slot].name, grant->local, name_len);
        memcpy(fixture->nodes[free_slot].data, grant->local + request->length, request->count);
        result = MICROS_RAMFS_RESULT_OK;
        break;
    }
    case MICROS_VFS_RAMFS_READLINK: {
        struct vfs_test_node *node = resolve_node(fixture, request->node);
        struct vfs_test_backend_grant *grant = vfs_test_fixture_lookup_backend_grant(
            fixture, request->grant, fixture->ramfs_endpoint, MICROS_GRANT_PERMISSION_WRITE,
            request->count
        );

        if (grant == NULL) {
            result = MICROS_RAMFS_RESULT_GRANT;
            break;
        }
        if (node == NULL || node->backend_references == 0) {
            result = MICROS_RAMFS_RESULT_NODE;
            break;
        }
        if ((node->mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_RAMFS_MODE_SYMLINK) {
            result = MICROS_RAMFS_RESULT_MALFORMED;
            break;
        }
        uint32_t copied = node->size < request->count ? (uint32_t)node->size : request->count;
        memcpy(grant->local, node->data, copied);
        response->count = copied;
        result = MICROS_RAMFS_RESULT_OK;
        break;
    }
    case MICROS_VFS_RAMFS_READ:
        result = fixture_read(fixture, request, response);
        break;
    case MICROS_VFS_RAMFS_WRITE:
        result = fixture_write(fixture, request, response);
        break;
    case MICROS_VFS_RAMFS_GETDENTS:
        result = fixture_getdents(fixture, request, response);
        break;
    case MICROS_VFS_RAMFS_PUTNODE:
        result = fixture_putnode(fixture, request);
        break;
    case MICROS_VFS_RAMFS_STATVFS: {
        uint32_t live_nodes = 0;
        uint32_t used_blocks = 0;

        for (size_t i = 0; i < MICROS_RAMFS_NODE_CAPACITY; ++i) {
            if (fixture->nodes[i].live) {
                ++live_nodes;
                if (fixture->nodes[i].size != 0) {
                    used_blocks += (uint32_t)((fixture->nodes[i].size + MICROS_RAMFS_BLOCK_SIZE - 1)
                        / MICROS_RAMFS_BLOCK_SIZE);
                }
            }
        }
        if (used_blocks > MICROS_RAMFS_BLOCK_CAPACITY) {
            used_blocks = MICROS_RAMFS_BLOCK_CAPACITY;
        }
        uint32_t bfree = MICROS_RAMFS_BLOCK_CAPACITY - used_blocks;
        uint32_t ffree = MICROS_RAMFS_NODE_CAPACITY - live_nodes;

        response->node = (uint64_t)MICROS_RAMFS_BLOCK_SIZE
            | ((uint64_t)MICROS_RAMFS_BLOCK_CAPACITY << 32);
        response->file_size = (uint64_t)bfree | ((uint64_t)bfree << 32);
        response->position = (uint64_t)MICROS_RAMFS_NODE_CAPACITY
            | ((uint64_t)ffree << 32);
        response->count = MICROS_RAMFS_NAME_MAX;
        response->mode = (uint32_t)MICROS_RAMFS_SERVICE_ID;
        result = MICROS_RAMFS_RESULT_OK;
        break;
    }
    default:
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    response->result = result;
    return MICROS_VFS_BACKEND_OK;
}

static void seed_node(
    struct vfs_test_fixture *fixture,
    size_t slot,
    size_t parent,
    const char *name,
    uint32_t mode,
    const uint8_t *data,
    size_t size
)
{
    size_t name_length = strlen(name);

    fixture->nodes[slot].live = true;
    fixture->nodes[slot].generation = 1;
    fixture->nodes[slot].mode = mode;
    fixture->nodes[slot].parent = (uint16_t)parent;
    fixture->nodes[slot].name_length = (uint16_t)name_length;
    fixture->nodes[slot].size = size;
    memcpy(fixture->nodes[slot].name, name, name_length);
    if (size != 0) {
        memcpy(fixture->nodes[slot].data, data, size);
    }
}

void vfs_test_fixture_seed_ramfs(
    struct vfs_test_fixture *fixture
)
{
    static const uint8_t motd[] = "micros test fixture\n";

    seed_node(
        fixture,
        0,
        0,
        "",
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755),
        NULL,
        0
    );
    seed_node(
        fixture,
        1,
        0,
        "etc",
        MICROS_RAMFS_MODE_DIRECTORY | UINT32_C(0755),
        NULL,
        0
    );
    seed_node(
        fixture,
        2,
        1,
        "motd",
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        motd,
        sizeof(motd) - 1
    );
}

uint64_t vfs_test_fixture_find_path(
    const struct vfs_test_fixture *fixture,
    const char *path
)
{
    size_t current = 0;
    size_t index = 0;
    size_t length = strlen(path);

    while (index < length) {
        size_t start;
        size_t child;

        while (index < length && path[index] == '/') {
            ++index;
        }
        if (index == length) {
            break;
        }
        start = index;
        while (index < length && path[index] != '/') {
            ++index;
        }
        if (
            !find_child(
                fixture,
                current,
                (const uint8_t *)&path[start],
                index - start,
                &child
            )
        ) {
            return 0;
        }
        current = child;
    }
    return node_handle(
        current,
        fixture->nodes[current].generation
    );
}

bool vfs_test_fixture_add_root_file(
    struct vfs_test_fixture *fixture,
    const char *name,
    const uint8_t *bytes,
    size_t length
)
{
    return vfs_test_fixture_add_root_file_with_mode(
        fixture,
        name,
        MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        bytes,
        length
    );
}

bool vfs_test_fixture_add_root_file_with_mode(
    struct vfs_test_fixture *fixture,
    const char *name,
    uint32_t mode,
    const uint8_t *bytes,
    size_t length
)
{
    size_t name_length = strlen(name);
    size_t slot;
    size_t existing;

    if (
        name_length == 0
        || name_length > MICROS_RAMFS_NAME_MAX
        || length > VFS_TEST_NODE_DATA_CAPACITY
        || (
            mode
            & ~(
                MICROS_RAMFS_MODE_TYPE_MASK
                | MICROS_RAMFS_MODE_PERMISSIONS
            )
        ) != 0
        || (
            mode & MICROS_RAMFS_MODE_TYPE_MASK
        ) != MICROS_RAMFS_MODE_REGULAR
        || memchr(name, '/', name_length) != NULL
        || find_child(
            fixture,
            0,
            (const uint8_t *)name,
            name_length,
            &existing
        )
    ) {
        return false;
    }
    for (slot = 1; slot < MICROS_RAMFS_NODE_CAPACITY; ++slot) {
        if (!fixture->nodes[slot].live) {
            seed_node(
                fixture,
                slot,
                0,
                name,
                mode,
                bytes,
                length
            );
            return true;
        }
    }
    return false;
}
