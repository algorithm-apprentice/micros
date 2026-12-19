#include "servers/ramfs/ramfs_internal.h"

static bool find_child(
    const struct micros_ramfs_state *state,
    uint16_t parent_slot,
    const uint8_t *name,
    size_t name_length,
    uint16_t *child_slot
)
{
    uint16_t index = state->nodes[parent_slot].first_child;

    while (index != RAMFS_NODE_NONE) {
        const struct ramfs_node *node = &state->nodes[index];

        if (ramfs_name_equals_bytes(node, name, name_length)) {
            *child_slot = index;
            return true;
        }
        index = node->next_sibling;
    }
    return false;
}

static bool is_ancestor(
    const struct micros_ramfs_state *state,
    uint16_t ancestor,
    uint16_t node
)
{
    size_t depth;

    for (depth = 0; depth < RAMFS_NODE_CAPACITY; ++depth) {
        uint16_t parent;
        uint32_t generation;

        if (node == ancestor) {
            return true;
        }
        if (
            !ramfs_decode_handle(
                state->nodes[node].parent,
                &parent,
                &generation
            )
            || !state->nodes[parent].live
            || state->nodes[parent].generation != generation
            || parent == node
        ) {
            return false;
        }
        node = parent;
    }
    return false;
}

static enum ramfs_core_error publish_lookup_reference(
    struct micros_ramfs_state *state,
    uint16_t current_slot,
    size_t staged_length,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    ramfs_zero_bytes(state->scratch, staged_length);
    ++state->nodes[current_slot].reference_count;
    fields->node = ramfs_node_handle(
        current_slot,
        &state->nodes[current_slot]
    );
    fields->file_size = state->nodes[current_slot].size;
    fields->mode = state->nodes[current_slot].mode;
    fields->position = (uint64_t)state->nodes[current_slot].uid
        | ((uint64_t)state->nodes[current_slot].gid << 32);
    *result = RAMFS_RESULT_OK;
    return RAMFS_CORE_OK;
}

static enum ramfs_core_error walk_staged_lookup(
    struct micros_ramfs_state *state,
    uint16_t start_slot,
    uint16_t root_slot,
    size_t path_size,
    size_t staged_length,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    uint16_t current_slot;
    size_t position;
    bool absolute;
    bool trailing_separator = false;

    absolute = path_size != 0 && state->scratch[0] == '/';
    if (!absolute && state->nodes[start_slot].link_count == 0) {
        *result = RAMFS_RESULT_NOT_FOUND;
        goto lookup_done;
    }
    current_slot = absolute ? root_slot : start_slot;
    position = 0;
    if (absolute) {
        while (
            position < path_size
            && state->scratch[position] == '/'
        ) {
            ++position;
        }
        trailing_separator = position == path_size;
    }
    if (!absolute && path_size == 0) {
        if (!ramfs_node_is_directory(&state->nodes[current_slot])) {
            *result = RAMFS_RESULT_NOT_DIRECTORY;
            goto lookup_done;
        }
    }

    while (position < path_size) {
        size_t component_start;
        size_t component_length;
        uint16_t child_slot;

        while (
            position < path_size
            && state->scratch[position] == '/'
        ) {
            ++position;
        }
        if (position == path_size) {
            trailing_separator = true;
            break;
        }
        component_start = position;
        while (
            position < path_size
            && state->scratch[position] != '/'
        ) {
            ++position;
        }
        component_length = position - component_start;
        if (!ramfs_node_is_directory(&state->nodes[current_slot])) {
            *result = ramfs_node_is_symlink(&state->nodes[current_slot])
                ? RAMFS_RESULT_SYMLINK : RAMFS_RESULT_NOT_DIRECTORY;
            goto lookup_done;
        }
        if (component_length > RAMFS_NAME_MAX) {
            *result = RAMFS_RESULT_RANGE;
            goto lookup_done;
        }
        if (
            component_length == 1
            && state->scratch[component_start] == '.'
        ) {
        } else if (
            component_length == 2
            && state->scratch[component_start] == '.'
            && state->scratch[component_start + 1] == '.'
        ) {
            if (state->nodes[current_slot].link_count == 0) {
                *result = RAMFS_RESULT_NOT_FOUND;
                goto lookup_done;
            }
            if (current_slot != root_slot) {
                current_slot =
                    (uint16_t)state->nodes[current_slot].parent;
            }
        } else if (
            !find_child(
                state,
                current_slot,
                &state->scratch[component_start],
                component_length,
                &child_slot
            )
        ) {
            *result = RAMFS_RESULT_NOT_FOUND;
            goto lookup_done;
        } else {
            current_slot = child_slot;
        }
        trailing_separator = (
            position < path_size
            && state->scratch[position] == '/'
        );
    }

    if (
        trailing_separator
        && !ramfs_node_is_directory(&state->nodes[current_slot])
    ) {
        *result = ramfs_node_is_symlink(&state->nodes[current_slot])
            ? RAMFS_RESULT_SYMLINK : RAMFS_RESULT_NOT_DIRECTORY;
        goto lookup_done;
    }
    if (state->nodes[current_slot].reference_count == UINT32_MAX) {
        *result = RAMFS_RESULT_NO_SPACE;
        goto lookup_done;
    }
    return publish_lookup_reference(
        state,
        current_slot,
        staged_length,
        fields,
        result
    );

lookup_done:
    ramfs_zero_bytes(state->scratch, staged_length);
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_lookup(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    const struct ramfs_node *start;
    const struct ramfs_node *root;
    uint16_t start_slot;
    uint16_t root_slot;
    size_t path_size;
    size_t position;
    enum ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(
        state,
        request->start,
        &start_slot,
        &start
    );
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    *result = ramfs_resolve_referenced_node(
        state,
        request->root,
        &root_slot,
        &root
    );
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(root)) {
        *result = RAMFS_RESULT_NOT_DIRECTORY;
        return RAMFS_CORE_OK;
    }
    if (
        start->link_count != 0
        && root_slot != 0
        && start_slot != root_slot
        && !is_ancestor(state, root_slot, start_slot)
    ) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    if (
        request->length == 0
        || request->length > RAMFS_PATH_MAX
        || UINT64_MAX - request->grant_offset < request->length
    ) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }

    copy_result = ramfs_copy_grant(
        state,
        io,
        RAMFS_COPY_FROM_VFS,
        request->grant,
        request->grant_offset,
        state->scratch,
        request->length
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        ramfs_zero_bytes(state->scratch, request->length);
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        ramfs_zero_bytes(state->scratch, request->length);
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }

    path_size = request->length - 1;
    if (state->scratch[path_size] != 0) {
        ramfs_zero_bytes(state->scratch, request->length);
        *result = RAMFS_RESULT_MALFORMED;
        return RAMFS_CORE_OK;
    }
    for (position = 0; position < path_size; ++position) {
        if (state->scratch[position] == 0) {
            ramfs_zero_bytes(state->scratch, request->length);
            *result = RAMFS_RESULT_MALFORMED;
            return RAMFS_CORE_OK;
        }
    }
    return walk_staged_lookup(
        state,
        start_slot,
        root_slot,
        path_size,
        request->length,
        fields,
        result
    );
}

static bool directory_has_children(
    const struct micros_ramfs_state *state,
    uint16_t directory_slot
)
{
    return state->nodes[directory_slot].first_child != RAMFS_NODE_NONE;
}

static bool component_is_dot_or_dotdot(
    const uint8_t *bytes,
    size_t name_length
)
{
    return (
        (name_length == 1 && bytes[0] == '.')
        || (name_length == 2 && bytes[0] == '.' && bytes[1] == '.')
    );
}

static bool component_syntax_is_valid(
    const uint8_t *bytes,
    size_t length_with_nul
)
{
    size_t name_length;
    size_t index;

    if (length_with_nul < 2 || length_with_nul > RAMFS_NAME_MAX + 1) {
        return false;
    }
    name_length = length_with_nul - 1;
    if (bytes[name_length] != 0) {
        return false;
    }
    for (index = 0; index < name_length; ++index) {
        if (bytes[index] == 0 || bytes[index] == '/') {
            return false;
        }
    }
    return true;
}

static bool component_bytes_are_valid(
    const uint8_t *bytes,
    size_t length_with_nul
)
{
    return component_syntax_is_valid(bytes, length_with_nul)
        && !component_is_dot_or_dotdot(bytes, length_with_nul - 1);
}

static void detach_or_reclaim_node(
    struct micros_ramfs_state *state,
    uint16_t slot
)
{
    struct ramfs_node *node = &state->nodes[slot];

    if (node->parent != 0) {
        ramfs_unlink_child(state, (uint16_t)node->parent, slot);
    }
    node->link_count = 0;
    node->parent = 0;
    node->name_length = 0;
    ramfs_zero_bytes(node->name, sizeof(node->name));
    if (node->reference_count == 0) {
        ramfs_reclaim_node(state, slot);
    }
}

static void publish_created_node(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    struct ramfs_result_fields *fields,
    uint16_t parent_slot,
    uint16_t free_slot,
    size_t name_length
)
{
    struct ramfs_node *parent;
    uint32_t next_generation = state->nodes[free_slot].generation + 1;
    bool mkdir_request = request->type == RAMFS_MESSAGE_MKDIR;
    bool create_request = request->type == RAMFS_MESSAGE_CREATE;

    parent = &state->nodes[parent_slot];
    ramfs_initialize_empty_node(&state->nodes[free_slot]);
    state->nodes[free_slot].live = true;
    state->nodes[free_slot].generation = next_generation;
    state->nodes[free_slot].mode = request->mode;
    state->nodes[free_slot].uid = request->uid;
    state->nodes[free_slot].gid = request->gid;
    state->nodes[free_slot].link_count = mkdir_request ? 2 : 1;
    state->nodes[free_slot].reference_count = create_request ? 1 : 0;
    state->nodes[free_slot].name_length = (uint16_t)name_length;
    state->nodes[free_slot].parent = ramfs_node_handle(
        parent_slot,
        parent
    );
    ramfs_copy_bytes(state->nodes[free_slot].name, state->scratch, name_length);
    ramfs_link_child(state, parent_slot, free_slot);
    if (mkdir_request) {
        ++parent->link_count;
    }
    ++state->node_count;
    state->node_search = (uint16_t)(
        (free_slot + 1U) % RAMFS_NODE_CAPACITY
    );
    ramfs_zero_bytes(state->scratch, request->length);
    if (create_request) {
        fields->node = ramfs_node_handle(
            free_slot,
            &state->nodes[free_slot]
        );
        fields->mode = state->nodes[free_slot].mode;
        fields->position = (uint64_t)state->nodes[free_slot].uid
            | ((uint64_t)state->nodes[free_slot].gid << 32);
    }
}

static enum ramfs_core_error create_from_staged_name(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result,
    uint16_t parent_slot
)
{
    uint16_t existing_slot;
    uint16_t free_slot;
    size_t name_length;
    bool mkdir_request = request->type == RAMFS_MESSAGE_MKDIR;

    if (!component_syntax_is_valid(state->scratch, request->length)) {
        *result = RAMFS_RESULT_MALFORMED;
        goto create_done;
    }
    name_length = request->length - 1;
    if (
        component_is_dot_or_dotdot(state->scratch, name_length)
        || find_child(
            state,
            parent_slot,
            state->scratch,
            name_length,
            &existing_slot
        )
    ) {
        *result = RAMFS_RESULT_EXISTS;
        goto create_done;
    }
    if (
        (mkdir_request && state->nodes[parent_slot].link_count == UINT32_MAX)
        || !ramfs_find_free_node(state, &free_slot)
    ) {
        *result = RAMFS_RESULT_NO_SPACE;
        goto create_done;
    }

    publish_created_node(
        state,
        request,
        fields,
        parent_slot,
        free_slot,
        name_length
    );
    *result = RAMFS_RESULT_OK;
    return RAMFS_CORE_OK;

create_done:
    ramfs_zero_bytes(state->scratch, request->length);
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_create_or_mkdir(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    const struct ramfs_node *resolved_parent;
    uint16_t parent_slot;
    bool mkdir_request = request->type == RAMFS_MESSAGE_MKDIR;
    uint32_t expected_type = mkdir_request
        ? RAMFS_MODE_DIRECTORY
        : (request->type == RAMFS_MESSAGE_MKFIFO
            ? RAMFS_MODE_FIFO
            : (request->type == RAMFS_MESSAGE_MKSOCK
                ? RAMFS_MODE_SOCKET : RAMFS_MODE_REGULAR));
    enum ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(
        state,
        request->node,
        &parent_slot,
        &resolved_parent
    );
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(resolved_parent)) {
        *result = RAMFS_RESULT_NOT_DIRECTORY;
        return RAMFS_CORE_OK;
    }
    if (resolved_parent->link_count == 0) {
        *result = RAMFS_RESULT_NOT_FOUND;
        return RAMFS_CORE_OK;
    }
    if (
        !ramfs_mode_is_canonical(request->mode)
        || (request->mode & RAMFS_MODE_TYPE_MASK) != expected_type
    ) {
        *result = RAMFS_RESULT_MALFORMED;
        return RAMFS_CORE_OK;
    }
    if (
        request->length < 2
        || request->length > RAMFS_NAME_MAX + 1
        || UINT64_MAX - request->grant_offset < request->length
    ) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }

    copy_result = ramfs_copy_grant(
        state,
        io,
        RAMFS_COPY_FROM_VFS,
        request->grant,
        request->grant_offset,
        state->scratch,
        request->length
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        ramfs_zero_bytes(state->scratch, request->length);
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        ramfs_zero_bytes(state->scratch, request->length);
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }
    return create_from_staged_name(
        state,
        request,
        fields,
        result,
        parent_slot
    );
}

enum ramfs_core_error ramfs_handle_unlink_or_rmdir(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    enum ramfs_result *result
)
{
    const struct ramfs_node *resolved_parent;
    uint16_t parent_slot;
    uint16_t target_slot;
    bool rmdir_request = request->type == RAMFS_MESSAGE_RMDIR;
    enum ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(
        state, request->node, &parent_slot, &resolved_parent
    );
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(resolved_parent)) {
        *result = RAMFS_RESULT_NOT_DIRECTORY;
        return RAMFS_CORE_OK;
    }
    if (resolved_parent->link_count == 0) {
        *result = RAMFS_RESULT_NOT_FOUND;
        return RAMFS_CORE_OK;
    }
    if (
        request->length < 2
        || request->length > RAMFS_NAME_MAX + 1
        || UINT64_MAX - request->grant_offset < request->length
    ) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    copy_result = ramfs_copy_grant(
        state, io, RAMFS_COPY_FROM_VFS,
        request->grant, request->grant_offset, state->scratch, request->length
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        ramfs_zero_bytes(state->scratch, request->length);
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        ramfs_zero_bytes(state->scratch, request->length);
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }
    if (!component_bytes_are_valid(state->scratch, request->length)) {
        *result = RAMFS_RESULT_MALFORMED;
        goto done;
    }
    if (!find_child(state, parent_slot, state->scratch, request->length - 1, &target_slot)) {
        *result = RAMFS_RESULT_NOT_FOUND;
        goto done;
    }
    if (ramfs_node_is_directory(&state->nodes[target_slot]) != rmdir_request) {
        *result = rmdir_request
            ? RAMFS_RESULT_NOT_DIRECTORY : RAMFS_RESULT_IS_DIRECTORY;
        goto done;
    }
    if (rmdir_request && directory_has_children(state, target_slot)) {
        *result = RAMFS_RESULT_NOT_EMPTY;
        goto done;
    }
    if (rmdir_request) {
        --state->nodes[parent_slot].link_count;
    }
    detach_or_reclaim_node(state, target_slot);
    *result = RAMFS_RESULT_OK;

done:
    ramfs_zero_bytes(state->scratch, request->length);
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_rename(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    enum ramfs_result *result
)
{
    const struct ramfs_node *old_parent;
    const struct ramfs_node *new_parent;
    uint16_t old_parent_slot;
    uint16_t new_parent_slot;
    uint16_t src_slot;
    uint16_t dst_slot = 0;
    bool dst_found;
    bool src_is_dir;
    size_t old_len = request->length;
    size_t new_len = request->count;
    size_t total;
    enum ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(state, request->start, &old_parent_slot, &old_parent);
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    *result = ramfs_resolve_referenced_node(state, request->root, &new_parent_slot, &new_parent);
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(old_parent) || !ramfs_node_is_directory(new_parent)) {
        *result = RAMFS_RESULT_NOT_DIRECTORY;
        return RAMFS_CORE_OK;
    }
    if (old_parent->link_count == 0 || new_parent->link_count == 0) {
        *result = RAMFS_RESULT_NOT_FOUND;
        return RAMFS_CORE_OK;
    }
    if (
        old_len < 2 || old_len > RAMFS_NAME_MAX + 1
        || new_len < 2 || new_len > RAMFS_NAME_MAX + 1
    ) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    total = old_len + new_len;
    if (UINT64_MAX - request->grant_offset < total) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    copy_result = ramfs_copy_grant(
        state, io, RAMFS_COPY_FROM_VFS,
        request->grant, request->grant_offset, state->scratch, total
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        ramfs_zero_bytes(state->scratch, total);
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        ramfs_zero_bytes(state->scratch, total);
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }
    if (
        !component_bytes_are_valid(&state->scratch[0], old_len)
        || !component_bytes_are_valid(&state->scratch[old_len], new_len)
    ) {
        *result = RAMFS_RESULT_MALFORMED;
        goto done;
    }
    if (!find_child(state, old_parent_slot, &state->scratch[0], old_len - 1, &src_slot)) {
        *result = RAMFS_RESULT_NOT_FOUND;
        goto done;
    }
    src_is_dir = ramfs_node_is_directory(&state->nodes[src_slot]);
    dst_found = find_child(
        state, new_parent_slot, &state->scratch[old_len], new_len - 1, &dst_slot
    );
    if (dst_found) {
        if (dst_slot == src_slot) {
            *result = RAMFS_RESULT_OK;
            goto done;
        }
        if (ramfs_node_is_directory(&state->nodes[dst_slot]) != src_is_dir) {
            *result = src_is_dir
                ? RAMFS_RESULT_NOT_DIRECTORY : RAMFS_RESULT_IS_DIRECTORY;
            goto done;
        }
        if (src_is_dir && directory_has_children(state, dst_slot)) {
            *result = RAMFS_RESULT_NOT_EMPTY;
            goto done;
        }
    }
    if (src_is_dir && old_parent_slot != new_parent_slot) {
        if (is_ancestor(state, src_slot, new_parent_slot)) {
            *result = RAMFS_RESULT_RANGE;
            goto done;
        }
        if (!dst_found && state->nodes[new_parent_slot].link_count == UINT32_MAX) {
            *result = RAMFS_RESULT_NO_SPACE;
            goto done;
        }
    }
    if (dst_found) {
        if (src_is_dir) {
            --state->nodes[new_parent_slot].link_count;
        }
        detach_or_reclaim_node(state, dst_slot);
    }
    if (old_parent_slot != new_parent_slot) {
        if (src_is_dir) {
            --state->nodes[old_parent_slot].link_count;
            ++state->nodes[new_parent_slot].link_count;
        }
        ramfs_unlink_child(state, old_parent_slot, src_slot);
        ramfs_link_child(state, new_parent_slot, src_slot);
    }
    state->nodes[src_slot].parent = ramfs_node_handle(
        new_parent_slot, &state->nodes[new_parent_slot]
    );
    ramfs_zero_bytes(state->nodes[src_slot].name, sizeof(state->nodes[src_slot].name));
    state->nodes[src_slot].name_length = (uint16_t)(new_len - 1);
    ramfs_copy_bytes(
        state->nodes[src_slot].name,
        &state->scratch[old_len],
        new_len - 1
    );
    *result = RAMFS_RESULT_OK;

done:
    ramfs_zero_bytes(state->scratch, total);
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_setattr(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    const struct ramfs_node *resolved;
    struct ramfs_node *node;
    uint16_t slot;

    if (
        (request->attr_mask & ~RAMFS_SETATTR_ALL_MASK) != 0
        || ((request->attr_mask & RAMFS_SETATTR_MODE) != 0
            && (request->mode & ~RAMFS_MODE_PERMISSIONS) != 0)
        || ((request->attr_mask & RAMFS_SETATTR_MODE) == 0 && request->mode != 0)
        || ((request->attr_mask & RAMFS_SETATTR_UID) == 0 && request->uid != 0)
        || ((request->attr_mask & RAMFS_SETATTR_GID) == 0 && request->gid != 0)
        || ((request->attr_mask & RAMFS_SETATTR_ATIME) == 0 && request->atime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_MTIME) == 0 && request->mtime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_CTIME) == 0 && request->ctime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_CTIME) != 0
            && (request->attr_mask
                & (RAMFS_SETATTR_MODE | RAMFS_SETATTR_UID | RAMFS_SETATTR_GID)) != 0)
    ) {
        *result = RAMFS_RESULT_MALFORMED;
        return RAMFS_CORE_OK;
    }
    *result = ramfs_resolve_referenced_node(state, request->node, &slot, &resolved);
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    node = &state->nodes[slot];
    if ((request->attr_mask & RAMFS_SETATTR_MODE) != 0) {
        node->mode = (node->mode & RAMFS_MODE_TYPE_MASK) | request->mode;
    }
    if ((request->attr_mask & RAMFS_SETATTR_UID) != 0) {
        node->uid = request->uid;
    }
    if ((request->attr_mask & RAMFS_SETATTR_GID) != 0) {
        node->gid = request->gid;
    }
    if ((request->attr_mask & RAMFS_SETATTR_ATIME) != 0) {
        node->atime_ns = request->atime_ns;
    }
    if ((request->attr_mask & RAMFS_SETATTR_MTIME) != 0) {
        node->mtime_ns = request->mtime_ns;
    }
    if ((request->attr_mask & RAMFS_SETATTR_CTIME) != 0) {
        node->ctime_ns = request->ctime_ns;
    }
    fields->node = ramfs_node_handle(slot, node);
    fields->file_size = node->size;
    fields->mode = node->mode;
    fields->position = (uint64_t)node->uid | ((uint64_t)node->gid << 32);
    *result = RAMFS_RESULT_OK;
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_symlink(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    enum ramfs_result *result
)
{
    const struct ramfs_node *resolved_parent;
    uint16_t parent_slot;
    uint16_t free_slot;
    uint16_t free_block;
    uint16_t existing_slot;
    size_t name_length;
    size_t total;
    enum ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(state, request->node, &parent_slot, &resolved_parent);
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(resolved_parent)) {
        *result = RAMFS_RESULT_NOT_DIRECTORY;
        return RAMFS_CORE_OK;
    }
    if (resolved_parent->link_count == 0) {
        *result = RAMFS_RESULT_NOT_FOUND;
        return RAMFS_CORE_OK;
    }
    if (request->length < 2 || request->length > RAMFS_NAME_MAX + 1
        || request->count == 0 || request->count > RAMFS_SYMLINK_MAX) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    total = (size_t)request->length + (size_t)request->count;
    if (UINT64_MAX - request->grant_offset < total) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    copy_result = ramfs_copy_grant(
        state, io, RAMFS_COPY_FROM_VFS,
        request->grant, request->grant_offset, state->scratch, total
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        ramfs_zero_bytes(state->scratch, total);
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        ramfs_zero_bytes(state->scratch, total);
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }
    if (!component_syntax_is_valid(state->scratch, request->length)) {
        *result = RAMFS_RESULT_MALFORMED;
        goto symlink_done;
    }
    for (size_t i = 0; i < request->count; ++i) {
        if (state->scratch[request->length + i] == 0) {
            *result = RAMFS_RESULT_MALFORMED;
            goto symlink_done;
        }
    }
    name_length = request->length - 1;
    if (
        component_is_dot_or_dotdot(state->scratch, name_length)
        || find_child(state, parent_slot, state->scratch, name_length, &existing_slot)
    ) {
        *result = RAMFS_RESULT_EXISTS;
        goto symlink_done;
    }
    if (!ramfs_find_free_node(state, &free_slot) || !ramfs_find_free_block(state, &free_block)) {
        *result = RAMFS_RESULT_NO_SPACE;
        goto symlink_done;
    }
    {
        struct ramfs_node *parent = &state->nodes[parent_slot];
        struct ramfs_node *node = &state->nodes[free_slot];
        uint32_t next_generation = node->generation + 1;

        ramfs_initialize_empty_node(node);
        node->live = true;
        node->generation = next_generation;
        node->mode = RAMFS_MODE_SYMLINK | UINT32_C(0777);
        node->uid = request->uid;
        node->gid = request->gid;
        node->size = request->count;
        node->link_count = 1;
        node->reference_count = 0;
        node->name_length = (uint16_t)name_length;
        node->parent = ramfs_node_handle(parent_slot, parent);
        node->blocks[0] = free_block;
        ramfs_copy_bytes(node->name, state->scratch, name_length);
        ramfs_copy_bytes(
            state->data[free_block],
            &state->scratch[request->length],
            request->count
        );
        ramfs_link_child(state, parent_slot, free_slot);
        state->block_owner[free_block] = free_slot;
        state->block_logical[free_block] = 0;
        ++state->allocated_block_count;
        ++state->node_count;
        state->node_search = (uint16_t)(
            (free_slot + 1U) % RAMFS_NODE_CAPACITY
        );
        state->block_search = (uint16_t)(
            (free_block + 1U) % RAMFS_BLOCK_CAPACITY
        );
    }
    *result = RAMFS_RESULT_OK;

symlink_done:
    ramfs_zero_bytes(state->scratch, total);
    return RAMFS_CORE_OK;
}

enum ramfs_core_error ramfs_handle_readlink(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    struct ramfs_result_fields *fields,
    enum ramfs_result *result
)
{
    const struct ramfs_node *node;
    uint16_t slot;
    uint32_t copied;
    enum ramfs_copy_result copy_result;

    if (request->file_offset != 0 || request->count == 0 || request->count > RAMFS_TRANSFER_MAX
        || UINT64_MAX - request->grant_offset < request->count) {
        *result = RAMFS_RESULT_RANGE;
        return RAMFS_CORE_OK;
    }
    *result = ramfs_resolve_referenced_node(state, request->node, &slot, &node);
    if (*result != RAMFS_RESULT_OK) {
        return RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_symlink(node)) {
        *result = RAMFS_RESULT_MALFORMED;
        return RAMFS_CORE_OK;
    }
    copied = node->size < request->count ? (uint32_t)node->size : request->count;
    copy_result = ramfs_copy_grant(
        state, io, RAMFS_COPY_TO_VFS,
        request->grant, request->grant_offset, state->data[node->blocks[0]], copied
    );
    if (copy_result == RAMFS_COPY_INVARIANT) {
        return RAMFS_CORE_ERROR_INVARIANT;
    }
    if (copy_result == RAMFS_COPY_REJECTED) {
        *result = RAMFS_RESULT_GRANT;
        return RAMFS_CORE_OK;
    }
    fields->count = copied;
    *result = RAMFS_RESULT_OK;
    return RAMFS_CORE_OK;
}
