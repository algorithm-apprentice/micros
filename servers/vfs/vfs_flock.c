#include "servers/vfs/vfs_internal.h"

_Static_assert(
    MICROS_VFS_PROCESS_CAPACITY <= 64,
    "wait-for-graph visited bitmask assumes at most 64 VFS process slots"
);

static const uint64_t FLOCK_EOF = (uint64_t)INT64_MAX;

static bool flock_mode_is_regular(uint32_t mode)
{
    return (mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_RAMFS_MODE_REGULAR;
}

static bool flock_type_is_lock(uint32_t lock_type)
{
    return lock_type == MICROS_VFS_LOCK_RD || lock_type == MICROS_VFS_LOCK_WR;
}

static bool flock_ranges_overlap(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end)
{
    return a_start <= b_end && b_start <= a_end;
}

static bool flock_entry_same_owner(
    const struct micros_vfs_flock_entry *entry, uint16_t owner_slot, uint8_t owner_is_ofd
)
{
    return entry->is_ofd == owner_is_ofd && entry->owner_slot == owner_slot;
}

static bool flock_entry_conflicts(
    const struct micros_vfs_flock_entry *entry, uint16_t vnode,
    uint16_t owner_slot, uint8_t owner_is_ofd,
    uint8_t lock_type, uint64_t start, uint64_t end
)
{
    return entry->vnode == vnode
        && !flock_entry_same_owner(entry, owner_slot, owner_is_ofd)
        && (entry->lock_type == MICROS_VFS_LOCK_WR || lock_type == MICROS_VFS_LOCK_WR)
        && flock_ranges_overlap(entry->start, entry->end, start, end);
}

static bool flock_find_conflict(
    const struct micros_vfs_state *state, uint16_t vnode,
    uint16_t owner_slot, uint8_t owner_is_ofd,
    uint8_t lock_type, uint64_t start, uint64_t end, size_t *best_slot
)
{
    bool found = false;
    size_t chosen = 0;

    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        const struct micros_vfs_flock_entry *e = &state->locks[i];

        if (!flock_entry_conflicts(e, vnode, owner_slot, owner_is_ofd, lock_type, start, end)) {
            continue;
        }
        if (!found || e->start < state->locks[chosen].start) {
            chosen = i;
            found = true;
        }
    }
    if (found && best_slot != NULL) {
        *best_slot = chosen;
    }
    return found;
}

static enum micros_vfs_result flock_normalize_range(
    const struct micros_vfs_open_file *file, const struct micros_vfs_vnode *vnode,
    uint32_t whence, int64_t l_start, int64_t l_len, uint64_t *start_out, uint64_t *end_out
)
{
    int64_t base;

    switch ((enum micros_vfs_seek_whence)whence) {
    case MICROS_VFS_SEEK_SET:
        base = 0;
        break;
    case MICROS_VFS_SEEK_CUR:
        if (file->position > (uint64_t)INT64_MAX) {
            return MICROS_VFS_RESULT_OVERFLOW;
        }
        base = (int64_t)file->position;
        break;
    case MICROS_VFS_SEEK_END:
        if (vnode->size > (uint64_t)INT64_MAX) {
            return MICROS_VFS_RESULT_OVERFLOW;
        }
        base = (int64_t)vnode->size;
        break;
    default:
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (l_start > INT64_MAX - base) {
        return MICROS_VFS_RESULT_OVERFLOW;
    }
    int64_t pos = base + l_start;

    if (l_len == 0) {
        if (pos < 0) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        *start_out = (uint64_t)pos;
        *end_out = FLOCK_EOF;
        return MICROS_VFS_RESULT_OK;
    }
    if (l_len > 0) {
        if (pos < 0) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (l_len - 1 > INT64_MAX - pos) {
            return MICROS_VFS_RESULT_OVERFLOW;
        }
        *start_out = (uint64_t)pos;
        *end_out = (uint64_t)(pos + (l_len - 1));
        return MICROS_VFS_RESULT_OK;
    }
    if (pos <= 0 || l_len == INT64_MIN || pos + l_len < 0) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    *start_out = (uint64_t)(pos + l_len);
    *end_out = (uint64_t)(pos - 1);
    return MICROS_VFS_RESULT_OK;
}

static bool flock_alloc_slot(const struct micros_vfs_state *state, size_t *slot_out)
{
    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        if (state->locks[i].vnode == 0) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static enum micros_vfs_result flock_apply_owner_range(
    struct micros_vfs_state *state, uint16_t vnode, uint16_t owner_slot, uint8_t owner_is_ofd,
    uint8_t lock_type, uint64_t start, uint64_t end
)
{
    size_t free_slots = 0;
    int32_t delta = lock_type == MICROS_VFS_LOCK_UN ? 0 : 1;

    /* Absorb any overlapping or adjacent same-type segments owned by the caller first so
     * delta computes the exact post-coalesce slot requirement and no post-pass is needed. */
    if (lock_type != MICROS_VFS_LOCK_UN) {
        bool expanded;

        do {
            expanded = false;
            for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
                const struct micros_vfs_flock_entry *e = &state->locks[i];

                if (e->vnode != vnode
                    || !flock_entry_same_owner(e, owner_slot, owner_is_ofd)
                    || e->lock_type != lock_type) {
                    continue;
                }
                bool touches = (e->start <= end || (end < FLOCK_EOF && end + 1 == e->start))
                    && (start <= e->end || (e->end < FLOCK_EOF && e->end + 1 == start));

                if (!touches) {
                    continue;
                }
                if (e->start < start) {
                    start = e->start;
                    expanded = true;
                }
                if (e->end > end) {
                    end = e->end;
                    expanded = true;
                }
            }
        } while (expanded);
    }
    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        const struct micros_vfs_flock_entry *e = &state->locks[i];

        if (e->vnode == 0) {
            ++free_slots;
            continue;
        }
        if (e->vnode != vnode || !flock_entry_same_owner(e, owner_slot, owner_is_ofd)
            || !flock_ranges_overlap(e->start, e->end, start, end)) {
            continue;
        }
        if (e->start < start && e->end > end) {
            ++delta;
        } else if (e->start >= start && e->end <= end) {
            --delta;
        }
    }
    if (delta > 0 && (size_t)delta > free_slots) {
        return MICROS_VFS_RESULT_NO_LOCKS;
    }
    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        struct micros_vfs_flock_entry *e = &state->locks[i];

        if (e->vnode != vnode || !flock_entry_same_owner(e, owner_slot, owner_is_ofd)
            || !flock_ranges_overlap(e->start, e->end, start, end)) {
            continue;
        }
        if (e->start >= start && e->end <= end) {
            vfs_zero_bytes(e, sizeof(*e));
        } else if (e->start < start && e->end > end) {
            uint64_t right_end = e->end;
            uint8_t right_type = e->lock_type;
            size_t right_slot = 0;

            e->end = start - 1;
            if (!flock_alloc_slot(state, &right_slot)) {
                return MICROS_VFS_RESULT_NO_LOCKS;
            }
            state->locks[right_slot] = (struct micros_vfs_flock_entry){
                .start = end + 1,
                .end = right_end,
                .vnode = vnode,
                .owner_slot = owner_slot,
                .lock_type = right_type,
                .is_ofd = owner_is_ofd,
            };
        } else if (e->start < start) {
            e->end = start - 1;
        } else {
            e->start = end + 1;
        }
    }
    if (lock_type != MICROS_VFS_LOCK_UN) {
        size_t slot = 0;

        if (!flock_alloc_slot(state, &slot)) {
            return MICROS_VFS_RESULT_NO_LOCKS;
        }
        state->locks[slot] = (struct micros_vfs_flock_entry){
            .start = start,
            .end = end,
            .vnode = vnode,
            .owner_slot = owner_slot,
            .lock_type = lock_type,
            .is_ofd = owner_is_ofd,
        };
    }
    return MICROS_VFS_RESULT_OK;
}

static bool flock_would_deadlock(
    const struct micros_vfs_state *state, size_t waiter_slot, uint16_t vnode,
    uint8_t lock_type, uint64_t start, uint64_t end
)
{
    uint64_t visited = UINT64_C(1) << waiter_slot;
    uint8_t queue[MICROS_VFS_PROCESS_CAPACITY];
    size_t head = 0;
    size_t tail = 0;

    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        const struct micros_vfs_flock_entry *e = &state->locks[i];

        if (e->is_ofd != 0
            || !flock_entry_conflicts(e, vnode, (uint16_t)(waiter_slot + 1), 0U, lock_type, start, end)) {
            continue;
        }
        uint8_t holder = (uint8_t)(e->owner_slot - 1);

        if ((visited & (UINT64_C(1) << holder)) == 0) {
            visited |= UINT64_C(1) << holder;
            queue[tail++] = holder;
        }
    }
    while (head < tail) {
        uint8_t cur = queue[head++];
        const struct micros_vfs_process_record *proc = &state->processes[cur];

        if (proc->state != MICROS_VFS_PROCESS_ACTIVE || proc->waiter_kind != MICROS_VFS_WAITER_FLOCK) {
            continue;
        }
        const struct micros_vfs_lock_waiter *w = &state->waiters[cur].flock;

        if (w->is_ofd != 0) {
            continue;
        }
        for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
            const struct micros_vfs_flock_entry *e = &state->locks[i];

            if (e->is_ofd != 0
                || !flock_entry_conflicts(e, w->vnode, (uint16_t)(cur + 1), 0U, w->lock_type, w->start, w->end)) {
                continue;
            }
            uint8_t next = (uint8_t)(e->owner_slot - 1);

            if (next == waiter_slot) {
                return true;
            }
            if ((visited & (UINT64_C(1) << next)) == 0) {
                visited |= UINT64_C(1) << next;
                queue[tail++] = next;
            }
        }
    }
    return false;
}

static void flock_unlink_waiter(struct micros_vfs_state *state, size_t process_slot)
{
    struct micros_vfs_lock_waiter *w = &state->waiters[process_slot].flock;
    struct micros_vfs_vnode *vnode = &state->vnodes[w->vnode - 1];
    uint16_t prev = w->previous;
    uint16_t next = w->next;

    if (prev != 0) {
        state->waiters[prev - 1].flock.next = next;
    } else {
        vnode->lock_waiter_first = (uint8_t)next;
    }
    if (next != 0) {
        state->waiters[next - 1].flock.previous = prev;
    } else {
        vnode->lock_waiter_last = (uint8_t)prev;
    }
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
}

static enum micros_vfs_core_error flock_wake_waiters(
    struct micros_vfs_state *state, uint16_t vnode_ref, const struct micros_vfs_io *io
)
{
    struct micros_vfs_vnode *vnode = &state->vnodes[vnode_ref - 1];
    bool progressed;

    if (vnode->lock_waiter_first == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    do {
        uint16_t cur = vnode->lock_waiter_first;

        progressed = false;
        while (cur != 0) {
            struct micros_vfs_lock_waiter w = state->waiters[cur - 1].flock;
            uint16_t next = w.next;
            uint16_t w_owner = w.is_ofd != 0 ? w.open_file : cur;

            if (!flock_find_conflict(state, w.vnode, w_owner, w.is_ofd, w.lock_type, w.start, w.end, NULL)) {
                enum micros_vfs_result res = flock_apply_owner_range(
                    state, w.vnode, w_owner, w.is_ofd, w.lock_type, w.start, w.end
                );
                struct micros_vfs_result_action reply = {
                    .active = true,
                    .request_type = MICROS_VFS_MESSAGE_FLOCK,
                    .reply_token = w.reply_token,
                    .result = res,
                };

                flock_unlink_waiter(state, (size_t)(cur - 1));
                if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
                    return MICROS_VFS_CORE_ERROR_INVARIANT;
                }
                progressed = true;
            }
            cur = next;
        }
    } while (progressed);
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_flock_release_process_vnode(
    struct micros_vfs_state *state, size_t process_slot, uint16_t vnode,
    const struct micros_vfs_io *io
)
{
    uint16_t owner = (uint16_t)(process_slot + 1);
    bool released = false;

    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        if (state->locks[i].vnode == vnode
            && state->locks[i].is_ofd == 0
            && state->locks[i].owner_slot == owner) {
            vfs_zero_bytes(&state->locks[i], sizeof(state->locks[i]));
            released = true;
        }
    }
    return released ? flock_wake_waiters(state, vnode, io) : MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_flock_release_ofd(
    struct micros_vfs_state *state, uint16_t open_file_ref, uint16_t vnode,
    const struct micros_vfs_io *io
)
{
    bool released = false;

    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        if (state->locks[i].vnode == vnode
            && state->locks[i].is_ofd != 0
            && state->locks[i].owner_slot == open_file_ref) {
            vfs_zero_bytes(&state->locks[i], sizeof(state->locks[i]));
            released = true;
        }
    }
    return released ? flock_wake_waiters(state, vnode, io) : MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_flock_cancel_waiter(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io,
    bool notify_interrupted
)
{
    if (state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_FLOCK) {
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_lock_waiter w = state->waiters[process_slot].flock;

    flock_unlink_waiter(state, process_slot);
    if (notify_interrupted) {
        struct micros_vfs_result_action reply = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_FLOCK,
            .reply_token = w.reply_token,
            .result = MICROS_VFS_RESULT_INTERRUPTED,
        };

        if (io == NULL || io->reply_application == NULL
            || io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_flock_handle(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *process = &state->processes[process_slot];
    struct micros_vfs_open_file *file = NULL;
    size_t file_slot = 0;
    uint32_t lock_type = request->argument & UINT32_C(0xffff);
    uint32_t whence = request->argument >> 16;
    uint64_t start = 0;
    uint64_t end = 0;
    enum micros_vfs_result res;
    bool is_ofd;
    uint32_t base_cmd;

    if (request->target_descriptor != 0 || request->grant != 0 || request->grant_offset != 0
        || request->path_length != 0 || request->count != 0 || request->open_flags != 0
        || request->mode != 0 || request->flags != 0
        || request->command < MICROS_VFS_FLOCK_GETLK || request->command > MICROS_VFS_FLOCK_OFD_SETLKW
        || whence > MICROS_VFS_SEEK_END
        || lock_type < MICROS_VFS_LOCK_RD || lock_type > MICROS_VFS_LOCK_UN) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    is_ofd = request->command >= MICROS_VFS_FLOCK_OFD_GETLK;
    base_cmd = is_ofd ? (request->command - 3U) : request->command;
    if (base_cmd == MICROS_VFS_FLOCK_GETLK && lock_type == MICROS_VFS_LOCK_UN) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_resolve_descriptor(state, process_slot, request->descriptor, &file_slot, &file)
        != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR, action);
        return MICROS_VFS_CORE_OK;
    }
    if (file->kind != MICROS_VFS_OBJECT_RAMFS
        || !flock_mode_is_regular(state->vnodes[file->vnode - 1].mode)) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (base_cmd != MICROS_VFS_FLOCK_GETLK) {
        if ((lock_type == MICROS_VFS_LOCK_RD && (file->access & MICROS_VFS_ACCESS_READ) == 0)
            || (lock_type == MICROS_VFS_LOCK_WR && (file->access & MICROS_VFS_ACCESS_WRITE) == 0)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_DESCRIPTOR, action);
            return MICROS_VFS_CORE_OK;
        }
    }
    res = flock_normalize_range(
        file, &state->vnodes[file->vnode - 1], whence, request->seek_offset, request->lock_length,
        &start, &end
    );
    if (res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    uint8_t owner_is_ofd = is_ofd ? 1U : 0U;
    uint16_t owner = is_ofd ? (uint16_t)(file_slot + 1U) : (uint16_t)(process_slot + 1U);

    if (base_cmd == MICROS_VFS_FLOCK_GETLK) {
        size_t conflict_slot = 0;

        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        if (!flock_find_conflict(
                state, file->vnode, owner, owner_is_ofd, (uint8_t)lock_type, start, end, &conflict_slot
            )) {
            action->descriptor = MICROS_VFS_LOCK_UN;
            return MICROS_VFS_CORE_OK;
        }
        const struct micros_vfs_flock_entry *c = &state->locks[conflict_slot];
        uint64_t pid = c->is_ofd != 0
            ? UINT64_MAX
            : state->processes[c->owner_slot - 1].semantic_pid;

        action->descriptor = c->lock_type;
        action->position = c->start;
        action->transferred_count = c->end == FLOCK_EOF ? 0 : (c->end - c->start + 1);
        action->uid = (uint32_t)pid;
        action->gid = (uint32_t)(pid >> 32);
        return MICROS_VFS_CORE_OK;
    }
    if (lock_type != MICROS_VFS_LOCK_UN
        && flock_find_conflict(
            state, file->vnode, owner, owner_is_ofd, (uint8_t)lock_type, start, end, NULL
        )) {
        if (base_cmd == MICROS_VFS_FLOCK_SETLK) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
            return MICROS_VFS_CORE_OK;
        }
        if (!is_ofd
            && flock_would_deadlock(state, process_slot, file->vnode, (uint8_t)lock_type, start, end)) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_DEADLK, action);
            return MICROS_VFS_CORE_OK;
        }
        if (state->pending.endpoint == request->source) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
            return MICROS_VFS_CORE_OK;
        }
        if (io == NULL || io->reply_application == NULL
            || process->waiter_kind != MICROS_VFS_WAITER_NONE) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        struct micros_vfs_vnode *vnode = &state->vnodes[file->vnode - 1];
        uint16_t prev = vnode->lock_waiter_last;
        uint16_t proc_ref = (uint16_t)(process_slot + 1U);

        state->waiters[process_slot].flock = (struct micros_vfs_lock_waiter){
            .reply_token = request->reply_token,
            .start = start,
            .end = end,
            .endpoint = request->source,
            .vnode = file->vnode,
            .descriptor = (uint16_t)request->descriptor,
            .previous = prev,
            .next = 0,
            .open_file = is_ofd ? (uint16_t)(file_slot + 1U) : 0U,
            .lock_type = (uint8_t)lock_type,
            .is_ofd = owner_is_ofd,
        };
        if (prev != 0) {
            state->waiters[prev - 1].flock.next = proc_ref;
        } else {
            vnode->lock_waiter_first = (uint8_t)proc_ref;
        }
        vnode->lock_waiter_last = (uint8_t)proc_ref;
        process->waiter_kind = MICROS_VFS_WAITER_FLOCK;
        vfs_zero_bytes(action, sizeof(*action));
        return MICROS_VFS_CORE_OK;
    }
    res = flock_apply_owner_range(
        state, file->vnode, owner, owner_is_ofd, (uint8_t)lock_type, start, end
    );
    if (res != MICROS_VFS_RESULT_OK) {
        vfs_prepare_result(request, res, action);
        return MICROS_VFS_CORE_OK;
    }
    if (lock_type != MICROS_VFS_LOCK_WR) {
        enum micros_vfs_core_error err = flock_wake_waiters(state, file->vnode, io);

        if (err != MICROS_VFS_CORE_OK) {
            return err;
        }
    }
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    return MICROS_VFS_CORE_OK;
}

static bool process_holds_vnode_descriptor(
    const struct micros_vfs_state *state, size_t process_slot, uint16_t vnode
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];

    for (size_t d = 0; d < MICROS_VFS_DESCRIPTOR_CAPACITY; ++d) {
        uint16_t ref = proc->descriptors[d];

        if (ref != 0 && state->open_files[ref - 1].kind == MICROS_VFS_OBJECT_RAMFS
            && state->open_files[ref - 1].vnode == vnode) {
            return true;
        }
    }
    return false;
}

bool vfs_flock_state_is_valid(const struct micros_vfs_state *state)
{
    bool seen_waiters[MICROS_VFS_PROCESS_CAPACITY];

    vfs_zero_bytes(seen_waiters, sizeof(seen_waiters));

    for (size_t i = 0; i < MICROS_VFS_LOCK_CAPACITY; ++i) {
        const struct micros_vfs_flock_entry *e = &state->locks[i];

        if (e->vnode == 0) {
            if (!vfs_bytes_are_zero(e, sizeof(*e))) {
                return false;
            }
            continue;
        }
        if (!vfs_reference_is_valid(e->vnode, MICROS_VFS_VNODE_CAPACITY)
            || e->is_ofd > 1U
            || !flock_type_is_lock(e->lock_type)
            || !vfs_bytes_are_zero(e->reserved, sizeof(e->reserved))
            || e->start > FLOCK_EOF
            || e->end > FLOCK_EOF
            || e->start > e->end
            || state->vnodes[e->vnode - 1].state != MICROS_VFS_VNODE_ACTIVE
            || !flock_mode_is_regular(state->vnodes[e->vnode - 1].mode)) {
            return false;
        }
        if (e->is_ofd == 0) {
            if (!vfs_reference_is_valid(e->owner_slot, MICROS_VFS_PROCESS_CAPACITY)
                || state->processes[e->owner_slot - 1].state != MICROS_VFS_PROCESS_ACTIVE
                || !process_holds_vnode_descriptor(state, (size_t)(e->owner_slot - 1), e->vnode)) {
                return false;
            }
        } else {
            if (!vfs_reference_is_valid(e->owner_slot, MICROS_VFS_OPEN_FILE_CAPACITY)
                || state->open_files[e->owner_slot - 1].state != MICROS_VFS_OPEN_FILE_ACTIVE
                || state->open_files[e->owner_slot - 1].kind != MICROS_VFS_OBJECT_RAMFS
                || state->open_files[e->owner_slot - 1].vnode != e->vnode) {
                return false;
            }
        }
        for (size_t j = i + 1; j < MICROS_VFS_LOCK_CAPACITY; ++j) {
            const struct micros_vfs_flock_entry *o = &state->locks[j];

            if (o->vnode != e->vnode) {
                continue;
            }
            if (!flock_entry_same_owner(o, e->owner_slot, e->is_ofd)) {
                if (flock_entry_conflicts(
                        o, e->vnode, e->owner_slot, e->is_ofd, e->lock_type, e->start, e->end
                    )) {
                    return false;
                }
            } else {
                if (flock_ranges_overlap(e->start, e->end, o->start, o->end)) {
                    return false;
                }
                if (e->lock_type == o->lock_type
                    && ((e->end < FLOCK_EOF && e->end + 1 == o->start)
                        || (o->end < FLOCK_EOF && o->end + 1 == e->start))) {
                    return false;
                }
            }
        }
    }
    for (size_t v = 0; v < MICROS_VFS_VNODE_CAPACITY; ++v) {
        const struct micros_vfs_vnode *vnode = &state->vnodes[v];

        if (vnode->lock_waiter_first == 0 && vnode->lock_waiter_last == 0) {
            continue;
        }
        if (vnode->state != MICROS_VFS_VNODE_ACTIVE || !flock_mode_is_regular(vnode->mode)
            || vnode->lock_waiter_first == 0 || vnode->lock_waiter_last == 0) {
            return false;
        }
        uint16_t cur = vnode->lock_waiter_first;
        uint16_t prev = 0;

        while (cur != 0) {
            if (!vfs_reference_is_valid(cur, MICROS_VFS_PROCESS_CAPACITY) || seen_waiters[cur - 1]) {
                return false;
            }
            const struct micros_vfs_process_record *proc = &state->processes[cur - 1];
            const struct micros_vfs_lock_waiter *w = &state->waiters[cur - 1].flock;

            if (proc->state != MICROS_VFS_PROCESS_ACTIVE
                || proc->waiter_kind != MICROS_VFS_WAITER_FLOCK
                || w->is_ofd > 1U
                || !vfs_bytes_are_zero(w->reserved, sizeof(w->reserved))
                || !vfs_bytes_are_zero(
                    (const uint8_t *)&state->waiters[cur - 1] + sizeof(*w),
                    sizeof(state->waiters[cur - 1]) - sizeof(*w)
                )
                || w->reply_token == 0 || w->endpoint != proc->endpoint
                || w->vnode != (uint16_t)(v + 1) || w->previous != prev
                || !flock_type_is_lock(w->lock_type)
                || w->start > FLOCK_EOF
                || w->end > FLOCK_EOF
                || w->start > w->end
                || w->descriptor >= MICROS_VFS_DESCRIPTOR_CAPACITY) {
                return false;
            }
            uint16_t fref = proc->descriptors[w->descriptor];

            if (!vfs_reference_is_valid(fref, MICROS_VFS_OPEN_FILE_CAPACITY)
                || (w->is_ofd != 0 ? (w->open_file != fref) : (w->open_file != 0))) {
                return false;
            }
            const struct micros_vfs_open_file *file = &state->open_files[fref - 1];

            if (file->state != MICROS_VFS_OPEN_FILE_ACTIVE
                || file->kind != MICROS_VFS_OBJECT_RAMFS || file->vnode != w->vnode
                || (w->lock_type == MICROS_VFS_LOCK_RD && (file->access & MICROS_VFS_ACCESS_READ) == 0)
                || (w->lock_type == MICROS_VFS_LOCK_WR && (file->access & MICROS_VFS_ACCESS_WRITE) == 0)) {
                return false;
            }
            seen_waiters[cur - 1] = true;
            prev = cur;
            cur = w->next;
        }
        if (prev != vnode->lock_waiter_last) {
            return false;
        }
    }
    for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
        if (!seen_waiters[p] && state->processes[p].waiter_kind == MICROS_VFS_WAITER_FLOCK) {
            return false;
        }
    }
    return true;
}
