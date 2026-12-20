#include "servers/mfs/mfs_internal.h"

#include "lib/runtime/memory.h"

static bool ends_before(const struct mfs_lock *lock, uint64_t start)
{
    return !lock->unbounded && lock->end <= start;
}

static bool overlaps(const struct mfs_lock *a, const struct mfs_lock *b)
{
    return !ends_before(a, b->start) && !ends_before(b, a->start);
}

static const struct mfs_lock *find_conflict(
    const struct mfs_state *state, const struct mfs_lock *wanted
)
{
    for (size_t i = 0; i < state->lock_count; ++i) {
        const struct mfs_lock *held = &state->locks[i];

        if (held->ino == wanted->ino && held->owner_id != wanted->owner_id
            && (held->type == MFS_LOCK_WRLCK || wanted->type == MFS_LOCK_WRLCK)
            && overlaps(held, wanted)) {
            return held;
        }
    }
    return NULL;
}

static bool precedes(const struct mfs_lock *a, const struct mfs_lock *b)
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
    struct mfs_state *state, size_t *count, const struct mfs_lock *lock
)
{
    if (*count != 0) {
        struct mfs_lock *previous = &state->lock_plan[*count - 1];

        if (previous->ino == lock->ino && previous->owner_id == lock->owner_id
            && previous->type == lock->type && previous->end == lock->start) {
            previous->end = lock->end;
            previous->unbounded = lock->unbounded;
            return true;
        }
    }
    if (*count == MFS_LOCK_CAPACITY) {
        return false;
    }
    micros_runtime_memcpy(&state->lock_plan[(*count)++], lock, sizeof(*lock));
    return true;
}

static bool append_with_replacement(
    struct mfs_state *state, size_t *count, const struct mfs_lock *next,
    const struct mfs_lock *wanted, bool *pending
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

static bool replace_lock(struct mfs_state *state, const struct mfs_lock *wanted)
{
    bool pending = wanted->type != MFS_LOCK_UNLCK;
    size_t count = 0;

    for (size_t i = 0; i < state->lock_count; ++i) {
        struct mfs_lock old;

        micros_runtime_memcpy(&old, &state->locks[i], sizeof(old));
        if (old.ino != wanted->ino || old.owner_id != wanted->owner_id || !overlaps(&old, wanted)) {
            if (!append_with_replacement(state, &count, &old, wanted, &pending)) {
                return false;
            }
            continue;
        }
        if (old.start < wanted->start) {
            struct mfs_lock left;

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

enum mfs_result mfs_lock_apply(
    struct mfs_request *request, uint32_t op, const struct mfs_lock *wanted
)
{
    const struct mfs_lock *conflict = NULL;

    if (wanted->type != MFS_LOCK_UNLCK) {
        conflict = find_conflict(request->state, wanted);
    }
    if (op == MFS_LOCK_OP_GETLK) {
        if (conflict != NULL) {
            request->reply.aux[0] = conflict->type;
            request->reply.aux[1] = conflict->owner_id;
            request->reply.value[0] = conflict->start;
            request->reply.value[1] = conflict->unbounded ? 0 : conflict->end - conflict->start;
        }
        return MFS_RESULT_OK;
    }
    if (conflict != NULL) {
        return MFS_RESULT_LOCKED;
    }
    return replace_lock(request->state, wanted) ? MFS_RESULT_OK : MFS_RESULT_NO_SPACE;
}

enum mfs_result mfs_lock(struct mfs_request *request)
{
    const uint8_t *payload = request->message->payload;
    const uint32_t op = mfs_read_u32_le(payload + 4);
    const uint32_t type = mfs_read_u32_le(payload + 20);
    const uint64_t length = mfs_read_u64_le(payload + 32);
    struct mfs_lock wanted = {
        .owner_id = mfs_read_u32_le(payload + 16), .type = (uint8_t)type,
        .start = mfs_read_u64_le(payload + 24), .unbounded = length == 0,
    };
    enum mfs_result result;

    if ((op != MFS_LOCK_OP_SETLK && op != MFS_LOCK_OP_GETLK)
        || type > MFS_LOCK_WRLCK || wanted.owner_id == 0
        || (op == MFS_LOCK_OP_GETLK && type == MFS_LOCK_UNLCK)
        || !mfs_bytes_are_zero(payload + 40, 8)) {
        return MFS_RESULT_MALFORMED;
    }
    if (length > UINT64_MAX - wanted.start) {
        return MFS_RESULT_RANGE;
    }
    wanted.end = wanted.unbounded ? UINT64_MAX : wanted.start + length;
    result = mfs_get_node(request, 8, &wanted.ino);
    if (result != MFS_RESULT_OK) {
        return result;
    }
    if (mfs_dirent_type(mfs_inode(request, wanted.ino)->mode) != MICROS_MFS_DTYPE_REG) {
        return MFS_RESULT_INVALID_OP;
    }
    return mfs_lock_apply(request, op, &wanted);
}

void mfs_purge_locks(struct mfs_state *state, uint32_t ino)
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
