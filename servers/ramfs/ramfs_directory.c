#include "servers/ramfs/ramfs_internal.h"

static void write_directory_record(
    uint8_t *record,
    uint64_t handle,
    uint32_t mode,
    const uint8_t *name,
    uint32_t name_length
)
{
    ramfs_zero_bytes(record, MICROS_RAMFS_DIRECTORY_RECORD_SIZE);
    ramfs_write_u64_le(&record[0], handle);
    ramfs_write_u32_le(&record[8], mode);
    ramfs_write_u32_le(&record[12], name_length);
    if (name_length != 0) {
        ramfs_copy_bytes(&record[16], name, name_length);
    }
}

static void build_directory_records(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    uint16_t directory_slot,
    uint64_t *cursor,
    uint32_t *output_count
)
{
    static const uint8_t dot[] = ".";
    static const uint8_t dotdot[] = "..";
    const struct micros_ramfs_node *directory = &state->nodes[directory_slot];
    uint16_t child_slot;

    if (directory->link_count == 0) {
        *cursor = MICROS_RAMFS_DIRECTORY_CURSOR_END;
        return;
    }
    if (*cursor == 0) {
        if (*output_count + MICROS_RAMFS_DIRECTORY_RECORD_SIZE > request->count) {
            return;
        }
        write_directory_record(
            &state->scratch[*output_count],
            ramfs_node_handle(directory_slot, directory),
            directory->mode,
            dot,
            1
        );
        *output_count += MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        *cursor = 1;
    }
    if (*cursor == 1) {
        uint16_t parent_slot;
        const struct micros_ramfs_node *parent;

        if (*output_count + MICROS_RAMFS_DIRECTORY_RECORD_SIZE > request->count) {
            return;
        }
        parent_slot = (uint16_t)directory->parent;
        parent = &state->nodes[parent_slot];
        write_directory_record(
            &state->scratch[*output_count],
            ramfs_node_handle(parent_slot, parent),
            parent->mode,
            dotdot,
            2
        );
        *output_count += MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        *cursor = 2;
    }
    child_slot = directory->first_child;
    while (
        child_slot != MICROS_RAMFS_NODE_NONE
        && (uint64_t)child_slot + 2U < *cursor
    ) {
        child_slot = state->nodes[child_slot].next_sibling;
    }
    while (child_slot != MICROS_RAMFS_NODE_NONE) {
        const struct micros_ramfs_node *candidate = &state->nodes[child_slot];

        if (*output_count + MICROS_RAMFS_DIRECTORY_RECORD_SIZE > request->count) {
            *cursor = (uint64_t)child_slot + 2U;
            return;
        }
        write_directory_record(
            &state->scratch[*output_count],
            ramfs_node_handle(child_slot, candidate),
            candidate->mode,
            candidate->name,
            candidate->name_length
        );
        *output_count += MICROS_RAMFS_DIRECTORY_RECORD_SIZE;
        child_slot = candidate->next_sibling;
    }
    *cursor = MICROS_RAMFS_DIRECTORY_CURSOR_END;
}

enum micros_ramfs_core_error ramfs_handle_getdents(
    struct micros_ramfs_state *state,
    const struct micros_ramfs_request *request,
    const struct micros_ramfs_io *io,
    struct ramfs_result_fields *fields,
    enum micros_ramfs_result *result
)
{
    const struct micros_ramfs_node *directory;
    uint16_t directory_slot;
    uint64_t cursor;
    uint32_t output_count = 0;
    enum micros_ramfs_copy_result copy_result;

    *result = ramfs_resolve_referenced_node(
        state,
        request->node,
        &directory_slot,
        &directory
    );
    if (*result != MICROS_RAMFS_RESULT_OK) {
        return MICROS_RAMFS_CORE_OK;
    }
    if (!ramfs_node_is_directory(directory)) {
        *result = MICROS_RAMFS_RESULT_NOT_DIRECTORY;
        return MICROS_RAMFS_CORE_OK;
    }
    if (
        request->cursor > MICROS_RAMFS_DIRECTORY_CURSOR_END
        || request->count < MICROS_RAMFS_DIRECTORY_RECORD_SIZE
        || request->count > MICROS_RAMFS_TRANSFER_MAX
        || (
            request->count % MICROS_RAMFS_DIRECTORY_RECORD_SIZE
        ) != 0
        || UINT64_MAX - request->grant_offset < request->count
    ) {
        *result = MICROS_RAMFS_RESULT_RANGE;
        return MICROS_RAMFS_CORE_OK;
    }
    if (request->cursor == MICROS_RAMFS_DIRECTORY_CURSOR_END) {
        fields->position = MICROS_RAMFS_DIRECTORY_CURSOR_END;
        *result = MICROS_RAMFS_RESULT_OK;
        return MICROS_RAMFS_CORE_OK;
    }

    cursor = request->cursor;
    build_directory_records(state, request, directory_slot, &cursor, &output_count);
    if (output_count != 0) {
        copy_result = ramfs_copy_grant(
            state,
            io,
            MICROS_RAMFS_COPY_TO_VFS,
            request->grant,
            request->grant_offset,
            state->scratch,
            output_count
        );
        ramfs_zero_bytes(state->scratch, output_count);
        if (copy_result == MICROS_RAMFS_COPY_INVARIANT) {
            return MICROS_RAMFS_CORE_ERROR_INVARIANT;
        }
        if (copy_result == MICROS_RAMFS_COPY_REJECTED) {
            *result = MICROS_RAMFS_RESULT_GRANT;
            return MICROS_RAMFS_CORE_OK;
        }
    }
    fields->position = cursor;
    fields->count = output_count;
    *result = MICROS_RAMFS_RESULT_OK;
    return MICROS_RAMFS_CORE_OK;
}
