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
    uint32_t type = mode & RAMFS_MODE_TYPE_MASK;

    return (
        (type == RAMFS_MODE_DIRECTORY
            || type == RAMFS_MODE_REGULAR
            || type == RAMFS_MODE_FIFO
            || type == RAMFS_MODE_SYMLINK
            || type == RAMFS_MODE_SOCKET)
        && (
            mode
            & ~(
                RAMFS_MODE_TYPE_MASK
                | RAMFS_MODE_PERMISSIONS
            )
        ) == 0
    );
}

bool ramfs_node_is_directory(const struct ramfs_node *node)
{
    return (
        node->mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_DIRECTORY;
}

bool ramfs_node_is_regular(const struct ramfs_node *node)
{
    return (
        node->mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_REGULAR;
}

bool ramfs_node_is_fifo(const struct ramfs_node *node)
{
    return (
        node->mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_FIFO;
}

bool ramfs_node_is_symlink(const struct ramfs_node *node)
{
    return (
        node->mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_SYMLINK;
}

bool ramfs_node_is_socket(const struct ramfs_node *node)
{
    return (
        node->mode & RAMFS_MODE_TYPE_MASK
    ) == RAMFS_MODE_SOCKET;
}

void ramfs_link_child(
    struct micros_ramfs_state *state,
    uint16_t parent_slot,
    uint16_t child_slot
)
{
    struct ramfs_node *parent = &state->nodes[parent_slot];
    struct ramfs_node *child = &state->nodes[child_slot];
    uint16_t prev = RAMFS_NODE_NONE;
    uint16_t cur = parent->first_child;

    while (cur != RAMFS_NODE_NONE && cur < child_slot) {
        prev = cur;
        cur = state->nodes[cur].next_sibling;
    }
    child->prev_sibling = prev;
    child->next_sibling = cur;
    if (prev == RAMFS_NODE_NONE) {
        parent->first_child = child_slot;
    } else {
        state->nodes[prev].next_sibling = child_slot;
    }
    if (cur != RAMFS_NODE_NONE) {
        state->nodes[cur].prev_sibling = child_slot;
    }
}

void ramfs_unlink_child(
    struct micros_ramfs_state *state,
    uint16_t parent_slot,
    uint16_t child_slot
)
{
    struct ramfs_node *parent = &state->nodes[parent_slot];
    struct ramfs_node *child = &state->nodes[child_slot];
    uint16_t prev = child->prev_sibling;
    uint16_t next = child->next_sibling;

    if (prev == RAMFS_NODE_NONE) {
        parent->first_child = next;
    } else {
        state->nodes[prev].next_sibling = next;
    }
    if (next != RAMFS_NODE_NONE) {
        state->nodes[next].prev_sibling = prev;
    }
    child->prev_sibling = RAMFS_NODE_NONE;
    child->next_sibling = RAMFS_NODE_NONE;
}

void ramfs_reclaim_node(struct micros_ramfs_state *state, uint16_t slot)
{
    struct ramfs_node *node = &state->nodes[slot];
    uint32_t saved_generation = node->generation;
    size_t logical;

    for (logical = 0; logical < RAMFS_BLOCK_CAPACITY; ++logical) {
        uint16_t block = node->blocks[logical];

        if (block != RAMFS_BLOCK_NONE) {
            ramfs_zero_bytes(state->data[block], RAMFS_BLOCK_SIZE);
            state->block_owner[block] = RAMFS_NODE_NONE;
            state->block_logical[block] = RAMFS_BLOCK_NONE;
            --state->allocated_block_count;
            if (
                state->block_owner[state->block_search] != RAMFS_NODE_NONE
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

uint64_t ramfs_handle(uint16_t slot, uint32_t generation)
{
    if (
        slot >= RAMFS_NODE_CAPACITY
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
        || decoded_slot >= RAMFS_NODE_CAPACITY
        || decoded_generation == 0
    ) {
        return false;
    }
    *slot = decoded_slot;
    *generation = decoded_generation;
    return true;
}

void ramfs_initialize_empty_node(struct ramfs_node *node)
{
    size_t index;

    ramfs_zero_bytes(node, sizeof(*node));
    node->first_child = RAMFS_NODE_NONE;
    node->next_sibling = RAMFS_NODE_NONE;
    node->prev_sibling = RAMFS_NODE_NONE;
    for (index = 0; index < RAMFS_BLOCK_CAPACITY; ++index) {
        node->blocks[index] = RAMFS_BLOCK_NONE;
    }
}

uint64_t ramfs_node_handle(
    uint16_t slot,
    const struct ramfs_node *node
)
{
    return ramfs_handle(slot, node->generation);
}

static enum ramfs_result resolve_node(
    const struct micros_ramfs_state *state,
    uint64_t handle,
    uint16_t *slot,
    const struct ramfs_node **node
)
{
    uint16_t decoded_slot;
    uint32_t generation;
    const struct ramfs_node *candidate;

    if (!ramfs_decode_handle(handle, &decoded_slot, &generation)) {
        return RAMFS_RESULT_NODE;
    }
    candidate = &state->nodes[decoded_slot];
    if (!candidate->live || candidate->generation != generation) {
        return RAMFS_RESULT_NODE;
    }
    *slot = decoded_slot;
    *node = candidate;
    return RAMFS_RESULT_OK;
}

enum ramfs_result ramfs_resolve_referenced_node(
    const struct micros_ramfs_state *state,
    uint64_t handle,
    uint16_t *slot,
    const struct ramfs_node **node
)
{
    enum ramfs_result result;

    result = resolve_node(state, handle, slot, node);
    if (result != RAMFS_RESULT_OK) {
        return result;
    }
    if ((*node)->reference_count == 0) {
        return RAMFS_RESULT_REFERENCE;
    }
    return RAMFS_RESULT_OK;
}

bool ramfs_names_equal(
    const struct ramfs_node *left,
    const struct ramfs_node *right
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
    const struct ramfs_node *node,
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

    for (offset = 0; offset < RAMFS_NODE_CAPACITY; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % RAMFS_NODE_CAPACITY);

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

    for (offset = 0; offset < RAMFS_BLOCK_CAPACITY; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % RAMFS_BLOCK_CAPACITY);

        if (state->block_owner[index] == RAMFS_NODE_NONE) {
            *block = index;
            return true;
        }
    }
    return false;
}

enum ramfs_result ramfs_handle_mount(
    struct micros_ramfs_state *state,
    struct ramfs_result_fields *fields
)
{
    struct ramfs_node *root = &state->nodes[0];

    if (root->reference_count == UINT32_MAX) {
        return RAMFS_RESULT_NO_SPACE;
    }
    ++root->reference_count;
    state->phase = RAMFS_PHASE_MOUNTED;
    fields->node = ramfs_node_handle(0, root);
    fields->mode = root->mode;
    fields->position = (uint64_t)root->uid | ((uint64_t)root->gid << 32);
    return RAMFS_RESULT_OK;
}

enum ramfs_result ramfs_handle_statvfs(
    const struct micros_ramfs_state *state,
    struct ramfs_result_fields *fields
)
{
    uint32_t bfree = (uint32_t)(RAMFS_BLOCK_CAPACITY - state->allocated_block_count);
    uint32_t ffree = (uint32_t)(RAMFS_NODE_CAPACITY - state->node_count);

    fields->node = (uint64_t)RAMFS_BLOCK_SIZE
        | ((uint64_t)RAMFS_BLOCK_CAPACITY << 32);
    fields->file_size = (uint64_t)bfree | ((uint64_t)bfree << 32);
    fields->position = (uint64_t)RAMFS_NODE_CAPACITY
        | ((uint64_t)ffree << 32);
    fields->count = RAMFS_NAME_MAX;
    fields->mode = (uint32_t)RAMFS_SERVICE_ID;
    return RAMFS_RESULT_OK;
}

enum ramfs_result ramfs_handle_stat(
    const struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    struct ramfs_result_fields *fields
)
{
    const struct ramfs_node *node;
    uint16_t slot;
    enum ramfs_result result;

    result = ramfs_resolve_referenced_node(state, request->node, &slot, &node);
    if (result != RAMFS_RESULT_OK) {
        return result;
    }
    fields->node = node->atime_ns;
    fields->file_size = node->mtime_ns;
    fields->position = node->ctime_ns;
    fields->count = node->link_count;
    fields->mode = node->mode;
    return RAMFS_RESULT_OK;
}

enum ramfs_result ramfs_handle_putnode(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request
)
{
    const struct ramfs_node *resolved_node;
    struct ramfs_node *node;
    uint16_t slot;
    enum ramfs_result result;

    result = resolve_node(
        state,
        request->node,
        &slot,
        &resolved_node
    );
    if (result != RAMFS_RESULT_OK) {
        return result;
    }
    if (request->count == 0) {
        return RAMFS_RESULT_RANGE;
    }
    if (
        request->count > resolved_node->reference_count
        || (
            slot == 0
            && resolved_node->reference_count - request->count < 1
        )
    ) {
        return RAMFS_RESULT_REFERENCE;
    }
    node = &state->nodes[slot];
    node->reference_count -= request->count;
    if (node->reference_count == 0 && node->link_count == 0) {
        ramfs_reclaim_node(state, slot);
    }
    return RAMFS_RESULT_OK;
}
