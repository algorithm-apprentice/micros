#include "kernel/ipc/ipc_async.h"

#include "kernel/endpoint/endpoint_internal.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/ipc_abi.h"

#define MICROS_IPC_ASYNC_REGISTRY_MAGIC UINT64_C(0x4950434153594e43)

_Static_assert(
    MICROS_IPC_ASYNC_POOL_CAPACITY <= 64,
    "async pool validation bitmasks require capacity <= 64"
);

static micros_ipc_async_id_t async_pack_id(size_t slot, uint32_t generation)
{
    return ((uint64_t)generation << MICROS_IPC_ASYNC_SLOT_BITS) | (uint64_t)slot;
}

static bool async_unpack_id(
    micros_ipc_async_id_t async_id,
    size_t *slot_out,
    uint32_t *generation_out
)
{
    uint64_t slot = async_id & ((UINT64_C(1) << MICROS_IPC_ASYNC_SLOT_BITS) - 1U);
    uint64_t gen = async_id >> MICROS_IPC_ASYNC_SLOT_BITS;

    if (async_id == MICROS_IPC_ASYNC_ID_NONE
        || slot >= MICROS_IPC_ASYNC_POOL_CAPACITY
        || gen == 0 || gen > UINT32_MAX) {
        return false;
    }
    *slot_out = (size_t)slot;
    *generation_out = (uint32_t)gen;
    return true;
}

static bool async_bind_endpoint_slot(
    struct micros_ipc_async_endpoint *ep_rec,
    micros_endpoint_t endpoint
)
{
    if (ep_rec->endpoint != endpoint) {
        if (ep_rec->inbound_count != 0 || ep_rec->outbound_count != 0
            || ep_rec->inbound_head != 0 || ep_rec->outbound_head != 0) {
            return false;
        }
        ipc_clear_bytes(ep_rec, sizeof(*ep_rec));
        ep_rec->endpoint = endpoint;
    }
    return true;
}

static bool async_alloc_slot(
    struct micros_ipc_async_registry *async_reg,
    size_t *slot_out
)
{
    uint16_t ref = async_reg->free_head;
    struct micros_ipc_async_slot *slot;

    if (ref == 0 || ref > MICROS_IPC_ASYNC_POOL_CAPACITY) {
        return false;
    }
    slot = &async_reg->slots[ref - 1U];
    if (slot->state != MICROS_IPC_ASYNC_SLOT_FREE) {
        return false;
    }
    async_reg->free_head = slot->next_dest;
    slot->next_dest = 0;
    *slot_out = (size_t)(ref - 1U);
    return true;
}

static bool async_link_slot(
    struct micros_ipc_async_registry *async_reg,
    size_t slot_index,
    uint16_t sender_slot,
    micros_endpoint_t sender_endpoint,
    uint16_t dest_slot,
    micros_endpoint_t dest_endpoint,
    const struct micros_ipc_message *message
)
{
    struct micros_ipc_async_slot *slot = &async_reg->slots[slot_index];
    struct micros_ipc_async_endpoint *sender_ep = &async_reg->endpoints[sender_slot];
    struct micros_ipc_async_endpoint *dest_ep = &async_reg->endpoints[dest_slot];
    uint16_t ref = (uint16_t)(slot_index + 1U);

    if (!async_bind_endpoint_slot(sender_ep, sender_endpoint)
        || !async_bind_endpoint_slot(dest_ep, dest_endpoint)) {
        return false;
    }

    slot->state = MICROS_IPC_ASYNC_SLOT_QUEUED;
    slot->sender_slot = sender_slot;
    slot->dest_slot = dest_slot;
    slot->sender_endpoint = sender_endpoint;
    slot->dest_endpoint = dest_endpoint;
    ipc_copy_bytes(&slot->message, message, sizeof(*message));

    /* Append FIFO to destination inbound list */
    slot->prev_dest = dest_ep->inbound_tail;
    slot->next_dest = 0;
    if (dest_ep->inbound_tail != 0) {
        async_reg->slots[dest_ep->inbound_tail - 1U].next_dest = ref;
    } else {
        dest_ep->inbound_head = ref;
    }
    dest_ep->inbound_tail = ref;
    ++dest_ep->inbound_count;

    /* Append FIFO to sender outbound list */
    slot->prev_sender = sender_ep->outbound_tail;
    slot->next_sender = 0;
    if (sender_ep->outbound_tail != 0) {
        async_reg->slots[sender_ep->outbound_tail - 1U].next_sender = ref;
    } else {
        sender_ep->outbound_head = ref;
    }
    sender_ep->outbound_tail = ref;
    ++sender_ep->outbound_count;

    ++async_reg->active_count;
    return true;
}

static void async_unlink_and_reclaim(
    struct micros_ipc_async_registry *async_reg,
    size_t slot_index
)
{
    struct micros_ipc_async_slot *slot = &async_reg->slots[slot_index];
    struct micros_ipc_async_endpoint *dest_ep = &async_reg->endpoints[slot->dest_slot];
    struct micros_ipc_async_endpoint *sender_ep = &async_reg->endpoints[slot->sender_slot];
    uint16_t ref = (uint16_t)(slot_index + 1U);
    uint32_t next_gen;
    uint8_t next_state;

    if (slot->prev_dest != 0) {
        async_reg->slots[slot->prev_dest - 1U].next_dest = slot->next_dest;
    } else {
        dest_ep->inbound_head = slot->next_dest;
    }
    if (slot->next_dest != 0) {
        async_reg->slots[slot->next_dest - 1U].prev_dest = slot->prev_dest;
    } else {
        dest_ep->inbound_tail = slot->prev_dest;
    }
    --dest_ep->inbound_count;

    if (slot->prev_sender != 0) {
        async_reg->slots[slot->prev_sender - 1U].next_sender = slot->next_sender;
    } else {
        sender_ep->outbound_head = slot->next_sender;
    }
    if (slot->next_sender != 0) {
        async_reg->slots[slot->next_sender - 1U].prev_sender = slot->prev_sender;
    } else {
        sender_ep->outbound_tail = slot->prev_sender;
    }
    --sender_ep->outbound_count;

    --async_reg->active_count;

    if (slot->generation == UINT32_MAX) {
        next_gen = UINT32_MAX;
        next_state = MICROS_IPC_ASYNC_SLOT_QUARANTINED;
    } else {
        next_gen = slot->generation + 1U;
        next_state = MICROS_IPC_ASYNC_SLOT_FREE;
    }

    ipc_clear_bytes(slot, sizeof(*slot));
    slot->generation = next_gen;
    slot->state = next_state;
    if (next_state == MICROS_IPC_ASYNC_SLOT_FREE) {
        slot->next_dest = async_reg->free_head;
        async_reg->free_head = ref;
    }
}

void micros_ipc_async_registry_initialize(
    struct micros_ipc_async_registry *async_reg
)
{
    if (async_reg == NULL) {
        return;
    }
    ipc_clear_bytes(async_reg, sizeof(*async_reg));
    async_reg->magic = MICROS_IPC_ASYNC_REGISTRY_MAGIC;
    for (size_t i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        async_reg->endpoints[i].endpoint = MICROS_ENDPOINT_NONE;
    }
    for (size_t i = 0; i < MICROS_IPC_ASYNC_POOL_CAPACITY; ++i) {
        async_reg->slots[i].state = MICROS_IPC_ASYNC_SLOT_FREE;
        async_reg->slots[i].generation = 1U;
        async_reg->slots[i].next_dest =
            (i + 1U < MICROS_IPC_ASYNC_POOL_CAPACITY) ? (uint16_t)(i + 2U) : 0U;
    }
    async_reg->free_head = 1U;
}

bool micros_ipc_async_registry_validate_with_filter(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    uint64_t seen_free = 0;
    uint64_t seen_dest = 0;
    uint64_t seen_sender = 0;
    uint64_t expected_free = 0;
    uint64_t expected_queued = 0;
    uint32_t queued_count = 0;

    if (async_reg == NULL || async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC
        || async_reg->reserved != 0
        || async_reg->active_count > MICROS_IPC_ASYNC_POOL_CAPACITY) {
        return false;
    }
    for (size_t i = 0; i < MICROS_IPC_ASYNC_POOL_CAPACITY; ++i) {
        const struct micros_ipc_async_slot *s = &async_reg->slots[i];

        if (s->generation == 0 || s->reserved0 != 0 || s->reserved1 != 0) {
            return false;
        }
        if (s->state == MICROS_IPC_ASYNC_SLOT_FREE) {
            if (s->sender_slot != 0 || s->dest_slot != 0 || s->prev_dest != 0
                || s->prev_sender != 0 || s->next_sender != 0
                || s->sender_endpoint != 0 || s->dest_endpoint != 0) {
                return false;
            }
            expected_free |= UINT64_C(1) << i;
        } else if (s->state == MICROS_IPC_ASYNC_SLOT_QUARANTINED) {
            if (s->generation != UINT32_MAX || s->sender_slot != 0 || s->dest_slot != 0
                || s->next_dest != 0 || s->prev_dest != 0
                || s->prev_sender != 0 || s->next_sender != 0
                || s->sender_endpoint != 0 || s->dest_endpoint != 0) {
                return false;
            }
        } else if (s->state == MICROS_IPC_ASYNC_SLOT_QUEUED) {
            if (s->sender_slot >= MICROS_PROCESS_CAPACITY
                || s->dest_slot >= MICROS_PROCESS_CAPACITY
                || s->sender_endpoint == MICROS_ENDPOINT_NONE
                || s->dest_endpoint == MICROS_ENDPOINT_NONE
                || s->message.source != s->sender_endpoint
                || s->message.reply_token != 0
                || (s->message.type & MICROS_IPC_TYPE_KERNEL_MASK) != 0) {
                return false;
            }
            if (registry != NULL && objects != NULL) {
                const struct micros_endpoint_record *rec = NULL;

                if (micros_endpoint_resolve_active(registry, objects, s->sender_endpoint, &rec)
                        != MICROS_ENDPOINT_OK
                    || rec->owner.slot != s->sender_slot) {
                    return false;
                }
                if (micros_endpoint_resolve_active(registry, objects, s->dest_endpoint, &rec)
                        != MICROS_ENDPOINT_OK
                    || rec->owner.slot != s->dest_slot) {
                    return false;
                }
            }
            expected_queued |= UINT64_C(1) << i;
            ++queued_count;
        } else {
            return false;
        }
    }
    if (queued_count != async_reg->active_count) {
        return false;
    }

    /* Validate free list */
    uint16_t cur = async_reg->free_head;
    size_t steps = 0;

    while (cur != 0) {
        if (cur > MICROS_IPC_ASYNC_POOL_CAPACITY || steps >= MICROS_IPC_ASYNC_POOL_CAPACITY) {
            return false;
        }
        size_t idx = (size_t)(cur - 1U);
        uint64_t bit = UINT64_C(1) << idx;

        if ((seen_free & bit) != 0
            || async_reg->slots[idx].state != MICROS_IPC_ASYNC_SLOT_FREE) {
            return false;
        }
        seen_free |= bit;
        cur = async_reg->slots[idx].next_dest;
        ++steps;
    }
    if (seen_free != expected_free) {
        return false;
    }

    /* Validate per-endpoint inbound and outbound doubly-linked lists */
    for (size_t p = 0; p < MICROS_PROCESS_CAPACITY; ++p) {
        const struct micros_ipc_async_endpoint *ep = &async_reg->endpoints[p];
        uint16_t prev = 0;
        uint16_t count = 0;

        if (ep->inbound_count > MICROS_IPC_ASYNC_PER_DEST_LIMIT
            || ep->outbound_count > MICROS_IPC_ASYNC_PER_SENDER_LIMIT) {
            return false;
        }
        if ((ep->inbound_count != 0 || ep->outbound_count != 0)
            && ep->endpoint == MICROS_ENDPOINT_NONE) {
            return false;
        }
        cur = ep->inbound_head;
        while (cur != 0) {
            if (cur > MICROS_IPC_ASYNC_POOL_CAPACITY || count >= MICROS_IPC_ASYNC_POOL_CAPACITY) {
                return false;
            }
            size_t idx = (size_t)(cur - 1U);
            const struct micros_ipc_async_slot *s = &async_reg->slots[idx];
            uint64_t bit = UINT64_C(1) << idx;

            if ((seen_dest & bit) != 0 || s->state != MICROS_IPC_ASYNC_SLOT_QUEUED
                || s->dest_slot != p || s->dest_endpoint != ep->endpoint
                || s->prev_dest != prev) {
                return false;
            }
            /* No queued async message may coexist with a matching blocked receiver. */
            if (registry != NULL && objects != NULL) {
                struct micros_thread_handle rcur = registry->endpoints[p].receiver_head;
                size_t rsteps = 0;

                while (rcur.slot != 0 || rcur.generation != 0) {
                    if (rcur.slot >= MICROS_THREAD_CAPACITY
                        || rsteps >= MICROS_THREAD_CAPACITY) {
                        return false;
                    }
                    const struct micros_thread *rt = &objects->threads[rcur.slot];

                    if (
                        (rt->ipc_receive_source == MICROS_ENDPOINT_ANY
                            || rt->ipc_receive_source == s->sender_endpoint)
                        && (
                            filter_reg == NULL
                            || micros_ipc_filter_allows(
                                filter_reg,
                                (uint16_t)p,
                                ep->endpoint,
                                s->sender_endpoint,
                                s->message.type
                            )
                        )
                    ) {
                        return false;
                    }
                    rcur = rt->ipc_next;
                    ++rsteps;
                }
            }
            seen_dest |= bit;
            prev = cur;
            cur = s->next_dest;
            ++count;
        }
        if (count != ep->inbound_count || prev != ep->inbound_tail) {
            return false;
        }

        prev = 0;
        count = 0;
        cur = ep->outbound_head;
        while (cur != 0) {
            if (cur > MICROS_IPC_ASYNC_POOL_CAPACITY || count >= MICROS_IPC_ASYNC_POOL_CAPACITY) {
                return false;
            }
            size_t idx = (size_t)(cur - 1U);
            const struct micros_ipc_async_slot *s = &async_reg->slots[idx];
            uint64_t bit = UINT64_C(1) << idx;

            if ((seen_sender & bit) != 0 || s->state != MICROS_IPC_ASYNC_SLOT_QUEUED
                || s->sender_slot != p || s->sender_endpoint != ep->endpoint
                || s->prev_sender != prev) {
                return false;
            }
            seen_sender |= bit;
            prev = cur;
            cur = s->next_sender;
            ++count;
        }
        if (count != ep->outbound_count || prev != ep->outbound_tail) {
            return false;
        }
    }

    return seen_dest == expected_queued && seen_sender == expected_queued;
}

bool micros_ipc_async_registry_validate(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects
)
{
    return micros_ipc_async_registry_validate_with_filter(
        async_reg, NULL, registry, objects
    );
}

enum micros_ipc_error micros_ipc_sendnb_with_filter(
    struct micros_endpoint_registry *registry,
    const struct micros_ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
)
{
    struct ipc_participant sender;
    struct micros_endpoint_selection target;
    struct ipc_queue_selection receiver;
    struct micros_ipc_message snapshot;
    enum micros_ipc_error error;

    if (registry == NULL || objects == NULL || message == NULL
        || (uintptr_t)message % _Alignof(struct micros_ipc_message) != 0
        || (message->type & MICROS_IPC_TYPE_KERNEL_MASK) != 0) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    error = ipc_admit_operation_thread(registry, objects, handle, &sender);
    if (error != MICROS_IPC_OK) {
        return error;
    }
    error = ipc_admit_active_endpoint(registry, objects, destination, &target);
    if (error != MICROS_IPC_OK) {
        return error;
    }
    error = ipc_endpoint_error_to_ipc(micros_privilege_profile_allows_target(
        registry,
        (uint8_t)sender.endpoint.process->privilege_profile,
        MICROS_PRIVILEGE_OPERATION_SENDNB,
        (uint8_t)target.process->privilege_profile
    ));
    if (error != MICROS_IPC_OK) {
        return error;
    }
    error = ipc_select_queue_filtered(
        registry, filter_reg, objects, &target, MICROS_IPC_QUEUE_RECEIVER,
        sender.endpoint.record->value, message->type, &receiver
    );
    if (error == MICROS_IPC_ERROR_NOT_READY) {
        return MICROS_IPC_ERROR_WOULD_BLOCK;
    }
    if (error != MICROS_IPC_OK) {
        return error;
    }
    ipc_canonicalize_message(&snapshot, message, sender.endpoint.record->value, 0);
    return ipc_deliver_selected_sender(
        registry, objects, &sender, &target, &receiver, &snapshot, 0, 0
    );
}

enum micros_ipc_error micros_ipc_sendnb(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    micros_endpoint_t destination,
    const struct micros_ipc_message *message
)
{
    return micros_ipc_sendnb_with_filter(
        registry, micros_ipc_filter_bound_runtime_registry(),
        objects, handle, destination, message
    );
}

static enum micros_ipc_error admit_senda_caller(
    const struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    struct ipc_participant *caller
)
{
    const struct micros_thread *resolved;
    enum micros_kernel_object_error obj_err;
    enum micros_endpoint_error ep_err;
    micros_endpoint_t ep;

    ep_err = endpoint_preflight_registry(registry);
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    obj_err = scheduler_core_preflight_thread(objects, handle, &resolved);
    if (obj_err == MICROS_KERNEL_OBJECT_ERROR_STALE) {
        return MICROS_IPC_ERROR_DEAD_ENDPOINT;
    }
    if (obj_err != MICROS_KERNEL_OBJECT_OK) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    if (!micros_endpoint_thread_ipc_state_is_valid(registry, objects, handle)) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    /* Accept either running current thread (flags == 0) or scheduler-held thread (INACTIVE). */
    if (!resolved->scheduler_assigned
        || !micros_thread_ipc_state_is_clear(resolved)
        || (resolved->runtime_flags & MICROS_THREAD_RTS_IPC_MASK) != 0
        || (resolved->runtime_flags != 0
            && resolved->runtime_flags != MICROS_THREAD_RTS_INACTIVE)) {
        return MICROS_IPC_ERROR_STATE;
    }
    ep_err = micros_endpoint_pack(resolved->owner, &ep);
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    ep_err = micros_endpoint_select(registry, objects, ep, &caller->endpoint);
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    if (caller->endpoint.record->state != MICROS_ENDPOINT_STATE_ACTIVE) {
        return MICROS_IPC_ERROR_STATE;
    }
    caller->handle = handle;
    caller->thread = &objects->threads[handle.slot];
    return MICROS_IPC_OK;
}

static int64_t map_ipc_error_to_abi_i64(enum micros_ipc_error err)
{
    switch (err) {
    case MICROS_IPC_OK:
        return MICROS_SYSCALL_ABI_OK;
    case MICROS_IPC_ERROR_ARGUMENT:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    case MICROS_IPC_ERROR_DEAD_ENDPOINT:
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    case MICROS_IPC_ERROR_UNAUTHORIZED:
        return MICROS_SYSCALL_ABI_UNAUTHORIZED;
    case MICROS_IPC_ERROR_STATE:
        return MICROS_SYSCALL_ABI_STATE;
    case MICROS_IPC_ERROR_DEADLOCK:
        return MICROS_SYSCALL_ABI_DEADLOCK;
    case MICROS_IPC_ERROR_MESSAGE_FAULT:
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    case MICROS_IPC_ERROR_REPLY_TOKEN:
        return MICROS_SYSCALL_ABI_REPLY_TOKEN;
    case MICROS_IPC_ERROR_REPLY_TOKEN_EXHAUSTED:
        return MICROS_SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED;
    case MICROS_IPC_ERROR_ENDPOINT_CLOSING:
        return MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
    case MICROS_IPC_ERROR_CAPACITY:
        return MICROS_SYSCALL_ABI_CAPACITY;
    case MICROS_IPC_ERROR_WOULD_BLOCK:
        return MICROS_SYSCALL_ABI_WOULD_BLOCK;
    case MICROS_IPC_ERROR_TIMED_OUT:
        return MICROS_SYSCALL_ABI_TIMED_OUT;
    case MICROS_IPC_ERROR_NOT_READY:
    case MICROS_IPC_ERROR_INVARIANT:
    default:
        return MICROS_SYSCALL_ABI_STATE;
    }
}

enum micros_ipc_error micros_ipc_senda_batch_with_filter(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender_handle,
    struct micros_ipc_async_entry *entries,
    size_t count,
    size_t *accepted_out
)
{
    struct ipc_participant sender;
    enum micros_ipc_error error;
    size_t accepted = 0;
    uint16_t sender_slot;
    micros_endpoint_t sender_ep;
    struct micros_ipc_async_endpoint *sender_async;

    if (registry == NULL || async_reg == NULL || objects == NULL
        || entries == NULL || accepted_out == NULL
        || count == 0 || count > MICROS_IPC_ASYNC_BATCH_MAX) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    if (async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    error = admit_senda_caller(registry, objects, sender_handle, &sender);
    if (error != MICROS_IPC_OK) {
        return error;
    }
    error = ipc_endpoint_error_to_ipc(micros_privilege_profile_allows_operation(
        registry,
        (uint8_t)sender.endpoint.process->privilege_profile,
        MICROS_PRIVILEGE_OPERATION_SENDA
    ));
    if (error != MICROS_IPC_OK) {
        return error;
    }

    sender_slot = sender.endpoint.record->owner.slot;
    sender_ep = sender.endpoint.record->value;
    sender_async = &async_reg->endpoints[sender_slot];
    if (!async_bind_endpoint_slot(sender_async, sender_ep)) {
        return MICROS_IPC_ERROR_INVARIANT;
    }

    for (size_t i = 0; i < count; ++i) {
        struct micros_ipc_async_entry *entry = &entries[i];
        struct micros_endpoint_selection target;
        struct ipc_queue_selection receiver;
        struct micros_ipc_message snapshot;
        uint32_t in_flags = entry->flags;
        uint32_t clean_flags = in_flags & MICROS_IPC_ASYNC_INPUT_FLAGS_MASK;

        if ((in_flags & MICROS_IPC_ASYNC_FLAG_VALID) == 0) {
            continue;
        }
        entry->async_id = MICROS_IPC_ASYNC_ID_NONE;
        if ((in_flags & ~MICROS_IPC_ASYNC_INPUT_FLAGS_MASK) != 0
            || (entry->message.type & MICROS_IPC_TYPE_KERNEL_MASK) != 0) {
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
            entry->result = MICROS_SYSCALL_ABI_ARGUMENT;
            continue;
        }
        error = ipc_admit_active_endpoint(registry, objects, entry->destination, &target);
        if (error == MICROS_IPC_ERROR_INVARIANT) {
            return error;
        }
        if (error != MICROS_IPC_OK) {
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
            entry->result = map_ipc_error_to_abi_i64(error);
            continue;
        }
        error = ipc_endpoint_error_to_ipc(micros_privilege_profile_allows_target(
            registry,
            (uint8_t)sender.endpoint.process->privilege_profile,
            MICROS_PRIVILEGE_OPERATION_SENDA,
            (uint8_t)target.process->privilege_profile
        ));
        if (error == MICROS_IPC_ERROR_INVARIANT) {
            return error;
        }
        if (error != MICROS_IPC_OK) {
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
            entry->result = map_ipc_error_to_abi_i64(error);
            continue;
        }

        ipc_canonicalize_message(&snapshot, &entry->message, sender_ep, 0);

        /* Fast path: deliver immediately if a matching receiver is already blocked. */
        error = ipc_select_queue_filtered(
            registry, filter_reg, objects, &target, MICROS_IPC_QUEUE_RECEIVER,
            sender_ep, snapshot.type, &receiver
        );
        if (error == MICROS_IPC_OK) {
            struct micros_endpoint_record *dest_rec =
                &registry->endpoints[target.record->owner.slot];
            struct micros_thread *recv_thread = &objects->threads[receiver.handle.slot];
            uintptr_t recv_buf = recv_thread->ipc_receive_buffer;
            enum micros_kernel_object_error sched_err =
                micros_scheduler_commit_ipc_wake(
                    objects, receiver.handle, MICROS_THREAD_RTS_IPC_RECEIVE
                );

            if (sched_err != MICROS_KERNEL_OBJECT_OK) {
                enum micros_ipc_error wake_err = ipc_scheduler_error_to_ipc(sched_err);

                if (wake_err == MICROS_IPC_ERROR_INVARIANT) {
                    return wake_err;
                }
                entry->flags =
                    clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
                entry->result = map_ipc_error_to_abi_i64(wake_err);
                continue;
            }
            ipc_unlink_thread(
                objects, receiver.previous, receiver.handle,
                &dest_rec->receiver_head, &dest_rec->receiver_tail
            );
            recv_thread->ipc_queue_kind = MICROS_IPC_QUEUE_NONE;
            recv_thread->ipc_next = (struct micros_thread_handle){0, 0};
            recv_thread->ipc_receive_source = 0;
            ipc_stage_delivery(recv_thread, recv_buf, &snapshot);

            ++sender_async->delivered_count;
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE;
            entry->result = MICROS_SYSCALL_ABI_OK;
            entry->async_id = MICROS_IPC_ASYNC_ID_NONE;
            ++accepted;
            continue;
        }
        if (error != MICROS_IPC_ERROR_NOT_READY) {
            return error;
        }

        /* No receiver waiting: honor DONT_QUEUE or bounded kernel enqueue. */
        if ((clean_flags & MICROS_IPC_ASYNC_FLAG_DONT_QUEUE) != 0) {
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
            entry->result = MICROS_SYSCALL_ABI_WOULD_BLOCK;
            continue;
        }
        uint16_t dest_slot = target.record->owner.slot;
        struct micros_ipc_async_endpoint *dest_async = &async_reg->endpoints[dest_slot];
        size_t slot_index = 0;

        if (!async_bind_endpoint_slot(dest_async, target.record->value)) {
            return MICROS_IPC_ERROR_INVARIANT;
        }
        if (async_reg->active_count >= MICROS_IPC_ASYNC_POOL_CAPACITY
            || sender_async->outbound_count >= MICROS_IPC_ASYNC_PER_SENDER_LIMIT
            || dest_async->inbound_count >= MICROS_IPC_ASYNC_PER_DEST_LIMIT
            || !async_alloc_slot(async_reg, &slot_index)) {
            entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_DONE | MICROS_IPC_ASYNC_FLAG_ERROR;
            entry->result = MICROS_SYSCALL_ABI_CAPACITY;
            continue;
        }
        if (!async_link_slot(
                async_reg, slot_index, sender_slot, sender_ep,
                dest_slot, target.record->value, &snapshot
            )) {
            return MICROS_IPC_ERROR_INVARIANT;
        }
        entry->flags = clean_flags | MICROS_IPC_ASYNC_FLAG_QUEUED;
        entry->result = MICROS_SYSCALL_ABI_OK;
        entry->async_id = async_pack_id(slot_index, async_reg->slots[slot_index].generation);
        ++accepted;
    }

    *accepted_out = accepted;
    return MICROS_IPC_OK;
}

enum micros_ipc_error micros_ipc_senda_batch(
    struct micros_endpoint_registry *registry,
    struct micros_ipc_async_registry *async_reg,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle sender_handle,
    struct micros_ipc_async_entry *entries,
    size_t count,
    size_t *accepted_out
)
{
    return micros_ipc_senda_batch_with_filter(
        registry, async_reg, micros_ipc_filter_bound_runtime_registry(),
        objects, sender_handle, entries, count, accepted_out
    );
}

static enum micros_ipc_error resolve_senda_authorized_endpoint(
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    const struct micros_endpoint_record **record_out
)
{
    const struct micros_endpoint_record *rec = NULL;
    const struct micros_process *proc = NULL;
    enum micros_endpoint_error ep_err;

    ep_err = micros_endpoint_resolve_active(registry, objects, caller_endpoint, &rec);
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    if (micros_process_resolve(objects, rec->owner, &proc) != MICROS_KERNEL_OBJECT_OK
        || proc == NULL) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    ep_err = micros_privilege_profile_allows_operation(
        registry, (uint8_t)proc->privilege_profile, MICROS_PRIVILEGE_OPERATION_SENDA
    );
    if (ep_err != MICROS_ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    *record_out = rec;
    return MICROS_IPC_OK;
}

enum micros_ipc_error micros_ipc_async_cancel(
    struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    micros_ipc_async_id_t async_id
)
{
    const struct micros_endpoint_record *rec = NULL;
    enum micros_ipc_error auth_err;
    size_t slot_index = 0;
    uint32_t gen = 0;
    struct micros_ipc_async_slot *slot;

    if (async_reg == NULL || registry == NULL || objects == NULL
        || async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    auth_err = resolve_senda_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != MICROS_IPC_OK) {
        return auth_err;
    }
    if (!async_unpack_id(async_id, &slot_index, &gen)) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    slot = &async_reg->slots[slot_index];
    if (slot->state != MICROS_IPC_ASYNC_SLOT_QUEUED || slot->generation != gen) {
        return MICROS_IPC_ERROR_STATE;
    }
    if (slot->sender_endpoint != caller_endpoint) {
        return MICROS_IPC_ERROR_UNAUTHORIZED;
    }
    ++async_reg->endpoints[slot->sender_slot].canceled_count;
    async_unlink_and_reclaim(async_reg, slot_index);
    return MICROS_IPC_OK;
}

enum micros_ipc_error micros_ipc_async_cancel_dest(
    struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    micros_endpoint_t destination,
    size_t *canceled_out
)
{
    const struct micros_endpoint_record *rec = NULL;
    enum micros_ipc_error auth_err;
    struct micros_ipc_async_endpoint *sender_ep;
    uint16_t cur;
    size_t canceled = 0;

    if (async_reg == NULL || registry == NULL || objects == NULL || canceled_out == NULL
        || async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    if (destination == MICROS_ENDPOINT_NONE) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    auth_err = resolve_senda_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != MICROS_IPC_OK) {
        return auth_err;
    }
    sender_ep = &async_reg->endpoints[rec->owner.slot];
    if (sender_ep->endpoint != caller_endpoint) {
        *canceled_out = 0;
        return MICROS_IPC_OK;
    }
    cur = sender_ep->outbound_head;
    while (cur != 0) {
        size_t idx = (size_t)(cur - 1U);
        struct micros_ipc_async_slot *slot = &async_reg->slots[idx];
        uint16_t next = slot->next_sender;

        if (destination == MICROS_ENDPOINT_ANY || slot->dest_endpoint == destination) {
            ++sender_ep->canceled_count;
            async_unlink_and_reclaim(async_reg, idx);
            ++canceled;
        }
        cur = next;
    }
    *canceled_out = canceled;
    return MICROS_IPC_OK;
}

enum micros_ipc_error micros_ipc_async_status(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t caller_endpoint,
    struct micros_ipc_async_status *status_out
)
{
    const struct micros_endpoint_record *rec = NULL;
    enum micros_ipc_error auth_err;
    const struct micros_ipc_async_endpoint *ep;

    if (async_reg == NULL || registry == NULL || objects == NULL
        || async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    if (status_out == NULL) {
        return MICROS_IPC_ERROR_ARGUMENT;
    }
    auth_err = resolve_senda_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != MICROS_IPC_OK) {
        return auth_err;
    }
    ep = &async_reg->endpoints[rec->owner.slot];
    if (ep->endpoint != caller_endpoint) {
        *status_out = (struct micros_ipc_async_status){
            .version = MICROS_IPC_ASYNC_ABI_VERSION,
            .pool_used = async_reg->active_count,
            .pool_capacity = MICROS_IPC_ASYNC_POOL_CAPACITY,
        };
    } else {
        *status_out = (struct micros_ipc_async_status){
            .version = MICROS_IPC_ASYNC_ABI_VERSION,
            .outbound_queued = ep->outbound_count,
            .inbound_queued = ep->inbound_count,
            .pool_used = async_reg->active_count,
            .pool_capacity = MICROS_IPC_ASYNC_POOL_CAPACITY,
            .delivered_count = ep->delivered_count,
            .canceled_count = ep->canceled_count,
            .dead_endpoint_count = ep->dead_endpoint_count,
        };
    }
    return MICROS_IPC_OK;
}

bool micros_ipc_async_close_endpoint(
    struct micros_ipc_async_registry *async_reg,
    micros_endpoint_t closing_endpoint
)
{
    struct micros_process_handle owner_proc;
    struct micros_ipc_async_endpoint *ep;
    size_t steps = 0;

    if (async_reg == NULL || async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC) {
        return false;
    }
    if (closing_endpoint == MICROS_ENDPOINT_NONE || closing_endpoint == MICROS_ENDPOINT_ANY) {
        return true;
    }
    if (micros_endpoint_unpack(closing_endpoint, &owner_proc) != MICROS_ENDPOINT_OK
        || owner_proc.slot >= MICROS_PROCESS_CAPACITY) {
        return true;
    }
    ep = &async_reg->endpoints[owner_proc.slot];
    if (ep->endpoint != closing_endpoint) {
        /* Fail closed if another generation still owns live queued entries in this slot. */
        return ep->inbound_head == 0 && ep->outbound_head == 0
            && ep->inbound_count == 0 && ep->outbound_count == 0;
    }

    /* Drop all inbound async messages targeting this closing endpoint. */
    while (ep->inbound_head != 0) {
        if (steps >= MICROS_IPC_ASYNC_POOL_CAPACITY
            || ep->inbound_head > MICROS_IPC_ASYNC_POOL_CAPACITY) {
            return false;
        }
        size_t idx = (size_t)(ep->inbound_head - 1U);
        struct micros_ipc_async_slot *slot = &async_reg->slots[idx];
        struct micros_ipc_async_endpoint *sender_ep = &async_reg->endpoints[slot->sender_slot];

        if (sender_ep != ep && sender_ep->endpoint == slot->sender_endpoint) {
            ++sender_ep->dead_endpoint_count;
        }
        async_unlink_and_reclaim(async_reg, idx);
        ++steps;
    }

    /* Reclaim all undelivered outbound async messages sent by this closing endpoint. */
    steps = 0;
    while (ep->outbound_head != 0) {
        if (steps >= MICROS_IPC_ASYNC_POOL_CAPACITY
            || ep->outbound_head > MICROS_IPC_ASYNC_POOL_CAPACITY) {
            return false;
        }
        size_t idx = (size_t)(ep->outbound_head - 1U);

        async_unlink_and_reclaim(async_reg, idx);
        ++steps;
    }

    ipc_clear_bytes(ep, sizeof(*ep));
    ep->endpoint = MICROS_ENDPOINT_NONE;
    return true;
}

enum micros_ipc_error micros_ipc_async_find_pending_with_filter(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_ipc_filter_registry *filter_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t destination_endpoint,
    micros_endpoint_t source_filter,
    uint16_t *slot_ref_out,
    struct micros_ipc_message *message_out
)
{
    struct micros_process_handle dest_proc;
    const struct micros_ipc_async_endpoint *dest_ep;
    uint16_t cur;
    size_t steps = 0;

    if (async_reg == NULL) {
        return MICROS_IPC_ERROR_NOT_READY;
    }
    if (async_reg->magic != MICROS_IPC_ASYNC_REGISTRY_MAGIC
        || slot_ref_out == NULL || message_out == NULL) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    if (micros_endpoint_unpack(destination_endpoint, &dest_proc) != MICROS_ENDPOINT_OK
        || dest_proc.slot >= MICROS_PROCESS_CAPACITY) {
        return MICROS_IPC_ERROR_INVARIANT;
    }
    dest_ep = &async_reg->endpoints[dest_proc.slot];
    if (dest_ep->endpoint != destination_endpoint || dest_ep->inbound_head == 0) {
        return MICROS_IPC_ERROR_NOT_READY;
    }
    cur = dest_ep->inbound_head;
    while (cur != 0) {
        if (cur > MICROS_IPC_ASYNC_POOL_CAPACITY || steps >= MICROS_IPC_ASYNC_PER_DEST_LIMIT) {
            return MICROS_IPC_ERROR_INVARIANT;
        }
        const struct micros_ipc_async_slot *slot = &async_reg->slots[cur - 1U];

        if (slot->state != MICROS_IPC_ASYNC_SLOT_QUEUED
            || slot->dest_endpoint != destination_endpoint) {
            return MICROS_IPC_ERROR_INVARIANT;
        }
        if (
            (source_filter == MICROS_ENDPOINT_ANY || slot->sender_endpoint == source_filter)
            && (
                filter_reg == NULL
                || micros_ipc_filter_allows(
                    filter_reg,
                    dest_proc.slot,
                    destination_endpoint,
                    slot->sender_endpoint,
                    slot->message.type
                )
            )
        ) {
            const struct micros_endpoint_record *sender_rec = NULL;

            if (micros_endpoint_resolve_active(registry, objects, slot->sender_endpoint, &sender_rec)
                    != MICROS_ENDPOINT_OK
                || sender_rec->owner.slot != slot->sender_slot) {
                return MICROS_IPC_ERROR_INVARIANT;
            }
            *slot_ref_out = cur;
            ipc_copy_bytes(message_out, &slot->message, sizeof(*message_out));
            return MICROS_IPC_OK;
        }
        cur = slot->next_dest;
        ++steps;
    }
    return MICROS_IPC_ERROR_NOT_READY;
}

enum micros_ipc_error micros_ipc_async_find_pending(
    const struct micros_ipc_async_registry *async_reg,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t destination_endpoint,
    micros_endpoint_t source_filter,
    uint16_t *slot_ref_out,
    struct micros_ipc_message *message_out
)
{
    return micros_ipc_async_find_pending_with_filter(
        async_reg, NULL, registry, objects, destination_endpoint,
        source_filter, slot_ref_out, message_out
    );
}

void micros_ipc_async_consume_pending(
    struct micros_ipc_async_registry *async_reg,
    uint16_t slot_ref
)
{
    size_t idx = (size_t)(slot_ref - 1U);
    struct micros_ipc_async_slot *slot = &async_reg->slots[idx];
    struct micros_ipc_async_endpoint *sender_ep = &async_reg->endpoints[slot->sender_slot];

    if (sender_ep->endpoint == slot->sender_endpoint) {
        ++sender_ep->delivered_count;
    }
    async_unlink_and_reclaim(async_reg, idx);
}
