#include "servers/ramfs/ramfs_internal.h"

bool ramfs_endpoint_is_valid(micros_endpoint_t endpoint)
{
    uint32_t generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    return (
        endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
        && generation != 0
        && generation <= MICROS_ENDPOINT_GENERATION_MAX
    );
}

bool ramfs_mode_is_canonical(uint32_t mode)
{
    uint32_t type = mode & MICROS_RAMFS_MODE_TYPE_MASK;

    return (
        (type == MICROS_RAMFS_MODE_DIRECTORY
            || type == MICROS_RAMFS_MODE_REGULAR
            || type == MICROS_RAMFS_MODE_FIFO
            || type == MICROS_RAMFS_MODE_SYMLINK
            || type == MICROS_RAMFS_MODE_SOCKET)
        && (
            mode
            & ~(
                MICROS_RAMFS_MODE_TYPE_MASK
                | MICROS_RAMFS_MODE_PERMISSIONS
            )
        ) == 0
    );
}

bool ramfs_node_is_directory(const struct micros_ramfs_node *node)
{
    return (
        node->mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_DIRECTORY;
}

bool ramfs_node_is_regular(const struct micros_ramfs_node *node)
{
    return (
        node->mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_REGULAR;
}

bool ramfs_node_is_fifo(const struct micros_ramfs_node *node)
{
    return (
        node->mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_FIFO;
}

bool ramfs_node_is_symlink(const struct micros_ramfs_node *node)
{
    return (
        node->mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_SYMLINK;
}

bool ramfs_node_is_socket(const struct micros_ramfs_node *node)
{
    return (
        node->mode & MICROS_RAMFS_MODE_TYPE_MASK
    ) == MICROS_RAMFS_MODE_SOCKET;
}

void ramfs_link_child(
    struct micros_ramfs_state *state,
    uint16_t parent_slot,
    uint16_t child_slot
)
{
    struct micros_ramfs_node *parent = &state->nodes[parent_slot];
    struct micros_ramfs_node *child = &state->nodes[child_slot];
    uint16_t prev = MICROS_RAMFS_NODE_NONE;
    uint16_t cur = parent->first_child;

    while (cur != MICROS_RAMFS_NODE_NONE && cur < child_slot) {
        prev = cur;
        cur = state->nodes[cur].next_sibling;
    }
    child->prev_sibling = prev;
    child->next_sibling = cur;
    if (prev == MICROS_RAMFS_NODE_NONE) {
        parent->first_child = child_slot;
    } else {
        state->nodes[prev].next_sibling = child_slot;
    }
    if (cur != MICROS_RAMFS_NODE_NONE) {
        state->nodes[cur].prev_sibling = child_slot;
    }
}

void ramfs_unlink_child(
    struct micros_ramfs_state *state,
    uint16_t parent_slot,
    uint16_t child_slot
)
{
    struct micros_ramfs_node *parent = &state->nodes[parent_slot];
    struct micros_ramfs_node *child = &state->nodes[child_slot];
    uint16_t prev = child->prev_sibling;
    uint16_t next = child->next_sibling;

    if (prev == MICROS_RAMFS_NODE_NONE) {
        parent->first_child = next;
    } else {
        state->nodes[prev].next_sibling = next;
    }
    if (next != MICROS_RAMFS_NODE_NONE) {
        state->nodes[next].prev_sibling = prev;
    }
    child->prev_sibling = MICROS_RAMFS_NODE_NONE;
    child->next_sibling = MICROS_RAMFS_NODE_NONE;
}

void ramfs_reclaim_node(struct micros_ramfs_state *state, uint16_t slot)
{
    struct micros_ramfs_node *node = &state->nodes[slot];
    uint32_t saved_generation = node->generation;
    size_t logical;

    for (logical = 0; logical < MICROS_RAMFS_BLOCK_CAPACITY; ++logical) {
        uint16_t block = node->blocks[logical];

        if (block != MICROS_RAMFS_BLOCK_NONE) {
            ramfs_zero_bytes(state->data[block], MICROS_RAMFS_BLOCK_SIZE);
            state->block_owner[block] = MICROS_RAMFS_NODE_NONE;
            state->block_logical[block] = MICROS_RAMFS_BLOCK_NONE;
            --state->allocated_block_count;
            if (
                state->block_owner[state->block_search] != MICROS_RAMFS_NODE_NONE
                || block < state->block_search
            ) {
                state->block_search = block;
            }
        }
    }
    ramfs_initialize_empty_node(node);
    node->generation = saved_generation;
    --state->node_count;
    if (
        saved_generation < UINT32_MAX
        && (
            state->nodes[state->node_search].live
            || state->nodes[state->node_search].generation == UINT32_MAX
            || slot < state->node_search
        )
    ) {
        state->node_search = slot;
    }
}

uint64_t micros_ramfs_handle(uint16_t slot, uint32_t generation)
{
    if (
        slot >= MICROS_RAMFS_NODE_CAPACITY
        || generation == 0
    ) {
        return 0;
    }
    return (uint64_t)generation << 32 | slot;
}

bool ramfs_decode_handle(
    uint64_t handle,
    uint16_t *slot,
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

void ramfs_initialize_empty_node(struct micros_ramfs_node *node)
{
    size_t index;

    ramfs_zero_bytes(node, sizeof(*node));
    node->first_child = MICROS_RAMFS_NODE_NONE;
    node->next_sibling = MICROS_RAMFS_NODE_NONE;
    node->prev_sibling = MICROS_RAMFS_NODE_NONE;
    for (index = 0; index < MICROS_RAMFS_BLOCK_CAPACITY; ++index) {
        node->blocks[index] = MICROS_RAMFS_BLOCK_NONE;
    }
}

uint64_t ramfs_node_handle(
    uint16_t slot,
    const struct micros_ramfs_node *node
)
{
    return micros_ramfs_handle(slot, node->generation);
}

static enum micros_ramfs_result resolve_node(
    const struct micros_ramfs_state *state,
    uint64_t handle,
    uint16_t *slot,
    const struct micros_ramfs_node **node
)
{
    uint16_t decoded_slot;
    uint32_t generation;
    const struct micros_ramfs_node *candidate;

    if (!ramfs_decode_handle(handle, &decoded_slot, &generation)) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    candidate = &state->nodes[decoded_slot];
    if (!candidate->live || candidate->generation != generation) {
        return MICROS_RAMFS_RESULT_NODE;
    }
    *slot = decoded_slot;
    *node = candidate;
    return MICROS_RAMFS_RESULT_OK;
}

enum micros_ramfs_result ramfs_resolve_referenced_node(
    const struct micros_ramfs_state *state,
    uint64_t handle,
    uint16_t *slot,
    const struct micros_ramfs_node **node
)
{
    enum micros_ramfs_result result;

    result = resolve_node(state, handle, slot, node);
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    if ((*node)->reference_count == 0) {
        return MICROS_RAMFS_RESULT_REFERENCE;
    }
    return MICROS_RAMFS_RESULT_OK;
}

bool ramfs_names_equal(
    const struct micros_ramfs_node *left,
    const struct micros_ramfs_node *right
)
{
    size_t index;

    if (left->name_length != right->name_length) {
        return false;
    }
    for (index = 0; index < left->name_length; ++index) {
        if (left->name[index] != right->name[index]) {
            return false;
        }
    }
    return true;
}

bool ramfs_name_equals_bytes(
    const struct micros_ramfs_node *node,
    const uint8_t *name,
    size_t name_length
)
{
    size_t index;

    if (node->name_length != name_length) {
        return false;
    }
    for (index = 0; index < name_length; ++index) {
        if (node->name[index] != name[index]) {
            return false;
        }
    }
    return true;
}

bool ramfs_find_free_node(
    const struct micros_ramfs_state *state,
    uint16_t *slot
)
{
    uint16_t start = state->node_search;
    uint16_t offset;

    for (offset = 0; offset < MICROS_RAMFS_NODE_CAPACITY; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % MICROS_RAMFS_NODE_CAPACITY);

        if (
            !state->nodes[index].live
            && state->nodes[index].generation < UINT32_MAX
        ) {
            *slot = index;
            return true;
        }
    }
    return false;
}

bool ramfs_find_free_block(
    const struct micros_ramfs_state *state,
    uint16_t *block
)
{
    uint16_t start = state->block_search;
    uint16_t offset;

    for (offset = 0; offset < MICROS_RAMFS_BLOCK_CAPACITY; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % MICROS_RAMFS_BLOCK_CAPACITY);

        if (state->block_owner[index] == MICROS_RAMFS_NODE_NONE) {
            *block = index;
            return true;
        }
    }
    return false;
}

enum micros_ramfs_result ramfs_handle_mount(
    struct micros_ramfs_state *state,
    struct ramfs_result_fields *fields
)
{
    struct micros_ramfs_node *root = &state->nodes[0];

    if (root->reference_count == UINT32_MAX) {
        return MICROS_RAMFS_RESULT_NO_SPACE;
    }
    ++root->reference_count;
    state->phase = MICROS_RAMFS_PHASE_MOUNTED;
    fields->node = ramfs_node_handle(0, root);
    fields->mode = root->mode;
    fields->position = (uint64_t)root->uid | ((uint64_t)root->gid << 32);
    return MICROS_RAMFS_RESULT_OK;
}

enum micros_ramfs_result ramfs_handle_statvfs(
    const struct micros_ramfs_state *state,
    struct ramfs_result_fields *fields
)
{
    uint32_t bfree = (uint32_t)(MICROS_RAMFS_BLOCK_CAPACITY - state->allocated_block_count);
    uint32_t ffree = (uint32_t)(MICROS_RAMFS_NODE_CAPACITY - state->node_count);

    fields->node = (uint64_t)MICROS_RAMFS_BLOCK_SIZE
        | ((uint64_t)MICROS_RAMFS_BLOCK_CAPACITY << 32);
    fields->file_size = (uint64_t)bfree | ((uint64_t)bfree << 32);
    fields->position = (uint64_t)MICROS_RAMFS_NODE_CAPACITY
        | ((uint64_t)ffree << 32);
    fields->count = MICROS_RAMFS_NAME_MAX;
    fields->mode = (uint32_t)MICROS_RAMFS_SERVICE_ID;
    return MICROS_RAMFS_RESULT_OK;
}

enum micros_ramfs_result ramfs_handle_stat(
    const struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    struct ramfs_result_fields *fields
)
{
    const struct micros_ramfs_node *node;
    uint16_t slot;
    enum micros_ramfs_result result;

    result = ramfs_resolve_referenced_node(state, request->node, &slot, &node);
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    fields->node = node->atime_ns;
    fields->file_size = node->mtime_ns;
    fields->position = node->ctime_ns;
    fields->count = node->link_count;
    fields->mode = node->mode;
    return MICROS_RAMFS_RESULT_OK;
}

enum micros_ramfs_result ramfs_handle_putnode(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request
)
{
    const struct micros_ramfs_node *resolved_node;
    struct micros_ramfs_node *node;
    uint16_t slot;
    enum micros_ramfs_result result;

    result = resolve_node(
        state,
        request->node,
        &slot,
        &resolved_node
    );
    if (result != MICROS_RAMFS_RESULT_OK) {
        return result;
    }
    if (request->count == 0) {
        return MICROS_RAMFS_RESULT_RANGE;
    }
    if (
        request->count > resolved_node->reference_count
        || (
            slot == 0
            && resolved_node->reference_count - request->count < 1
        )
    ) {
        return MICROS_RAMFS_RESULT_REFERENCE;
    }
    node = &state->nodes[slot];
    node->reference_count -= request->count;
    if (node->reference_count == 0 && node->link_count == 0) {
        ramfs_reclaim_node(state, slot);
    }
    return MICROS_RAMFS_RESULT_OK;
}
