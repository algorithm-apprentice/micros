#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

static bool ends_before(const struct micros_mfs_lock *lock, uint64_t start)
{
    return !lock->unbounded && lock->end <= start;
}

static bool overlaps(const struct micros_mfs_lock *a, const struct micros_mfs_lock *b)
{
    return !ends_before(a, b->start) && !ends_before(b, a->start);
}

static const struct micros_mfs_lock *find_conflict(
    const struct micros_mfs_state *state, const struct micros_mfs_lock *wanted
)
{
    for (size_t i = 0; i < state->lock_count; ++i) {
        const struct micros_mfs_lock *held = &state->locks[i];

        if (held->ino == wanted->ino && held->owner_id != wanted->owner_id
            && (held->type == MICROS_MFS_LOCK_WRLCK || wanted->type == MICROS_MFS_LOCK_WRLCK)
            && overlaps(held, wanted)) {
            return held;
        }
    }
    return NULL;
}

static bool precedes(const struct micros_mfs_lock *a, const struct micros_mfs_lock *b)
{
    if (a->ino != b->ino) {
        return a->ino < b->ino;
    }
    if (a->owner_id != b->owner_id) {
        return a->owner_id < b->owner_id;
    }
    return a->start < b->start;
}

static bool append_lock(
    struct micros_mfs_state *state, size_t *count, const struct micros_mfs_lock *lock
)
{
    if (*count != 0) {
        struct micros_mfs_lock *previous = &state->lock_plan[*count - 1];

        if (previous->ino == lock->ino && previous->owner_id == lock->owner_id
            && previous->type == lock->type && previous->end == lock->start) {
            previous->end = lock->end;
            previous->unbounded = lock->unbounded;
            return true;
        }
    }
    if (*count == MICROS_MFS_LOCK_CAPACITY) {
        return false;
    }
    micros_runtime_memcpy(&state->lock_plan[(*count)++], lock, sizeof(*lock));
    return true;
}

static bool append_with_replacement(
    struct micros_mfs_state *state, size_t *count, const struct micros_mfs_lock *next,
    const struct micros_mfs_lock *wanted, bool *pending
)
{
    if (*pending && !precedes(next, wanted)) {
        if (!append_lock(state, count, wanted)) {
            return false;
        }
        *pending = false;
    }
    return append_lock(state, count, next);
}

static bool replace_lock(struct micros_mfs_state *state, const struct micros_mfs_lock *wanted)
{
    bool pending = wanted->type != MICROS_MFS_LOCK_UNLCK;
    size_t count = 0;

    for (size_t i = 0; i < state->lock_count; ++i) {
        struct micros_mfs_lock old;

        micros_runtime_memcpy(&old, &state->locks[i], sizeof(old));
        if (old.ino != wanted->ino || old.owner_id != wanted->owner_id || !overlaps(&old, wanted)) {
            if (!append_with_replacement(state, &count, &old, wanted, &pending)) {
                return false;
            }
            continue;
        }
        if (old.start < wanted->start) {
            struct micros_mfs_lock left;

            micros_runtime_memcpy(&left, &old, sizeof(left));
            left.end = wanted->start;
            left.unbounded = false;
            if (!append_lock(state, &count, &left)) {
                return false;
            }
        }
        if (!wanted->unbounded && (old.unbounded || old.end > wanted->end)) {
            old.start = wanted->end;
            if (!append_with_replacement(state, &count, &old, wanted, &pending)) {
                return false;
            }
        }
    }
    if (pending && !append_lock(state, &count, wanted)) {
        return false;
    }
    micros_runtime_memcpy(state->locks, state->lock_plan, count * sizeof(state->locks[0]));
    state->lock_count = count;
    return true;
}

enum micros_mfs_result mfs_lock(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    const uint32_t op = mfs_read_u32_le(payload + 4);
    const uint32_t type = mfs_read_u32_le(payload + 20);
    const uint64_t length = mfs_read_u64_le(payload + 32);
    const struct micros_mfs_lock *conflict = NULL;
    struct micros_mfs_lock wanted = {
        .owner_id = mfs_read_u32_le(payload + 16), .type = (uint8_t)type,
        .start = mfs_read_u64_le(payload + 24), .unbounded = length == 0,
    };
    enum micros_mfs_result result;

    if ((op != MICROS_MFS_LOCK_OP_SETLK && op != MICROS_MFS_LOCK_OP_GETLK)
        || type > MICROS_MFS_LOCK_WRLCK || wanted.owner_id == 0
        || (op == MICROS_MFS_LOCK_OP_GETLK && type == MICROS_MFS_LOCK_UNLCK)
        || !mfs_bytes_are_zero(payload + 40, 8)) {
        return MICROS_MFS_RESULT_MALFORMED;
    }
    if (length > UINT64_MAX - wanted.start) {
        return MICROS_MFS_RESULT_RANGE;
    }
    wanted.end = wanted.unbounded ? UINT64_MAX : wanted.start + length;
    result = mfs_get_node(request, 8, &wanted.ino);
    if (result != MICROS_MFS_RESULT_OK) {
        return result;
    }
    if (mfs_dirent_type(mfs_inode(request, wanted.ino)->mode) != MICROS_MFS_DTYPE_REG) {
        return MICROS_MFS_RESULT_INVALID_OP;
    }
    if (type != MICROS_MFS_LOCK_UNLCK) {
        conflict = find_conflict(request->state, &wanted);
    }
    if (op == MICROS_MFS_LOCK_OP_GETLK) {
        if (conflict != NULL) {
            request->reply.aux[0] = conflict->type;
            request->reply.aux[1] = conflict->owner_id;
            request->reply.value[0] = conflict->start;
            request->reply.value[1] = conflict->unbounded ? 0 : conflict->end - conflict->start;
        }
        return MICROS_MFS_RESULT_OK;
    }
    if (conflict != NULL) {
        return MICROS_MFS_RESULT_LOCKED;
    }
    return replace_lock(request->state, &wanted) ? MICROS_MFS_RESULT_OK : MICROS_MFS_RESULT_NO_SPACE;
}

void mfs_purge_locks(struct micros_mfs_state *state, uint32_t ino)
{
    size_t kept = 0;

    for (size_t i = 0; i < state->lock_count; ++i) {
        if (state->locks[i].ino != ino) {
            if (kept != i) {
                micros_runtime_memcpy(
                    &state->locks[kept], &state->locks[i], sizeof(state->locks[kept])
                );
            }
            ++kept;
        }
    }
    state->lock_count = kept;
}
