#include "kernel/ipc/ipc_filter.h"

#include "kernel/ipc/ipc_internal.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/bootstrap.h"
#include "micros/platform_info.h"

#ifndef MICROS_ENABLE_KERNEL_VALIDATORS
#define MICROS_ENABLE_KERNEL_VALIDATORS 1
#endif

#define IPC_FILTER_REGISTRY_MAGIC UINT64_C(0x49504346494c5452)

_Static_assert(
    IPC_FILTER_POOL_CAPACITY <= 32,
    "filter pool validation bitmask requires capacity <= 32"
);
_Static_assert(
    PROCESS_CAPACITY <= 64,
    "alarm bitmap requires MICROS_PROCESS_CAPACITY <= 64"
);

static struct ipc_filter_registry *bound_runtime_filter_registry;

void ipc_filter_bind_runtime_registry(
    struct ipc_filter_registry *filter_reg
)
{
    bound_runtime_filter_registry = filter_reg;
}

struct ipc_filter_registry *
ipc_filter_bound_runtime_registry(void)
{
    return bound_runtime_filter_registry;
}

#if MICROS_ENABLE_KERNEL_VALIDATORS
static bool filter_bytes_are_zero(const void *storage, size_t size)
{
    const uint8_t *bytes = storage;

    for (size_t i = 0; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}
#endif

static void canonicalize_alarm_message(struct ipc_message *message)
{
    uint64_t ev = KERNEL_EVENT_IPC_ALARM;

    ipc_clear_bytes(message, sizeof(*message));
    message->source = ENDPOINT_NONE;
    message->type = IPC_TYPE_KERNEL_ALARM;
    for (size_t i = 0; i < sizeof(ev); ++i) {
        message->payload[i] = (uint8_t)(ev >> (i * 8));
    }
}

static bool filter_source_is_canonical(endpoint_t source)
{
    struct process_handle proc;

    if (source == ENDPOINT_NONE) {
        return true;
    }
    if (source == ENDPOINT_ANY) {
        return false;
    }
    return endpoint_unpack(source, &proc) == ENDPOINT_OK
        && proc.slot < PROCESS_CAPACITY;
}

static bool filter_element_is_valid(
    const struct ipc_filter_element *el
)
{
    if (el == NULL || el->reserved != 0) {
        return false;
    }
    if ((el->flags & ~IPC_FILTER_MATCH_MASK) != 0
        || (el->flags & IPC_FILTER_MATCH_MASK) == 0) {
        return false;
    }
    if ((el->flags & IPC_FILTER_MATCH_SOURCE) != 0) {
        if (!filter_source_is_canonical(el->source)) {
            return false;
        }
    } else if (el->source != 0) {
        return false;
    }
    if ((el->flags & IPC_FILTER_MATCH_TYPE) == 0 && el->msg_type != 0) {
        return false;
    }
    return true;
}

static bool filter_endpoint_is_empty(const struct ipc_filter_endpoint *ep)
{
    return ep->head == 0 && ep->tail == 0 && ep->filter_count == 0
        && ep->total_elements == 0 && ep->filter_type == IPC_FILTER_TYPE_NONE
        && ep->alarm_armed == 0 && ep->alarm_pending == 0 && ep->alarm_deadline == 0;
}

static bool filter_bind_endpoint_slot(
    struct ipc_filter_endpoint *ep,
    endpoint_t endpoint
)
{
    if (ep->endpoint != endpoint) {
        if (!filter_endpoint_is_empty(ep)) {
            return false;
        }
        ipc_clear_bytes(ep, sizeof(*ep));
        ep->endpoint = endpoint;
    }
    return true;
}

static enum ipc_error resolve_filter_authorized_endpoint(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t caller_endpoint,
    const struct endpoint_record **record_out
)
{
    const struct endpoint_record *rec = NULL;
    const struct process *proc = NULL;
    enum endpoint_error ep_err;

    ep_err = endpoint_resolve_active(registry, objects, caller_endpoint, &rec);
    if (ep_err != ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    if (process_resolve(objects, rec->owner, &proc) != KERNEL_OBJECT_OK
        || proc == NULL) {
        return IPC_ERROR_INVARIANT;
    }
    ep_err = privilege_profile_allows_operation(
        registry, (uint8_t)proc->privilege_profile, PRIVILEGE_OPERATION_IPC_FILTER
    );
    if (ep_err != ENDPOINT_OK) {
        return ipc_endpoint_error_to_ipc(ep_err);
    }
    *record_out = rec;
    return IPC_OK;
}

void ipc_filter_registry_initialize(
    struct ipc_filter_registry *filter_reg
)
{
    if (filter_reg == NULL) {
        return;
    }
    ipc_clear_bytes(filter_reg, sizeof(*filter_reg));
    filter_reg->magic = IPC_FILTER_REGISTRY_MAGIC;
    filter_reg->active_count = 0;
    filter_reg->armed_bitmap = 0;
    filter_reg->free_head = 1U;
    for (size_t i = 0; i < PROCESS_CAPACITY; ++i) {
        filter_reg->endpoints[i].endpoint = ENDPOINT_NONE;
    }
    for (size_t i = 0; i < IPC_FILTER_POOL_CAPACITY; ++i) {
        filter_reg->slots[i].state = IPC_FILTER_SLOT_FREE;
        filter_reg->slots[i].next_slot =
            (i + 1U < IPC_FILTER_POOL_CAPACITY) ? (uint16_t)(i + 2U) : 0U;
    }
}

bool ipc_filter_allows(
    const struct ipc_filter_registry *filter_reg,
    uint16_t receiver_slot,
    endpoint_t receiver_endpoint,
    endpoint_t source_endpoint,
    uint32_t message_type
)
{
    const struct ipc_filter_endpoint *ep;
    uint16_t cur;
    size_t steps = 0;

    if (filter_reg == NULL || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC
        || receiver_slot >= PROCESS_CAPACITY) {
        return true;
    }
    ep = &filter_reg->endpoints[receiver_slot];
    if (ep->head == 0 || ep->endpoint != receiver_endpoint) {
        return true;
    }
    cur = ep->head;
    while (cur != 0 && cur <= IPC_FILTER_POOL_CAPACITY
           && steps < IPC_FILTER_PER_ENDPOINT_MAX) {
        const struct ipc_filter_slot *slot = &filter_reg->slots[cur - 1U];

        for (size_t i = 0; i < slot->element_count && i < IPC_FILTER_MAX_ELEMENTS; ++i) {
            const struct ipc_filter_element *el = &slot->elements[i];
            bool source_ok = (el->flags & IPC_FILTER_MATCH_SOURCE) == 0
                || el->source == source_endpoint;
            bool type_ok = (el->flags & IPC_FILTER_MATCH_TYPE) == 0
                || el->msg_type == message_type;

            if (source_ok && type_ok) {
                return ep->filter_type == IPC_FILTER_TYPE_WHITELIST;
            }
        }
        cur = slot->next_slot;
        ++steps;
    }
    return ep->filter_type == IPC_FILTER_TYPE_BLACKLIST;
}

bool ipc_filter_endpoint_predicate(
    const void *context,
    uint16_t receiver_slot,
    endpoint_t receiver_endpoint,
    endpoint_t source_endpoint,
    uint32_t message_type
)
{
    return ipc_filter_allows(
        (const struct ipc_filter_registry *)context,
        receiver_slot,
        receiver_endpoint,
        source_endpoint,
        message_type
    );
}

enum ipc_error ipc_filter_add(
    struct ipc_filter_registry *filter_reg,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t caller_endpoint,
    uint32_t filter_type,
    const struct ipc_filter_element *elements,
    size_t element_count
)
{
    const struct endpoint_record *rec = NULL;
    enum ipc_error auth_err;
    struct ipc_filter_endpoint *ep;
    uint16_t slot_ref;
    struct ipc_filter_slot *slot;

    if (filter_reg == NULL || registry == NULL || objects == NULL
        || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC) {
        return IPC_ERROR_INVARIANT;
    }
    auth_err = resolve_filter_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != IPC_OK) {
        return auth_err;
    }
    if ((filter_type != IPC_FILTER_TYPE_BLACKLIST
            && filter_type != IPC_FILTER_TYPE_WHITELIST)
        || elements == NULL || element_count == 0
        || element_count > IPC_FILTER_MAX_ELEMENTS) {
        return IPC_ERROR_ARGUMENT;
    }
    for (size_t i = 0; i < element_count; ++i) {
        if (!filter_element_is_valid(&elements[i])) {
            return IPC_ERROR_ARGUMENT;
        }
    }
    if (!ipc_thread_handle_is_zero(rec->receiver_head)) {
        return IPC_ERROR_STATE;
    }
    ep = &filter_reg->endpoints[rec->owner.slot];
    if (ep->endpoint != caller_endpoint && !filter_endpoint_is_empty(ep)) {
        return IPC_ERROR_INVARIANT;
    }
    if (ep->endpoint == caller_endpoint && ep->filter_count != 0
        && ep->filter_type != filter_type) {
        return IPC_ERROR_STATE;
    }
    if ((ep->endpoint == caller_endpoint && ep->filter_count >= IPC_FILTER_PER_ENDPOINT_MAX)
        || filter_reg->active_count >= IPC_FILTER_POOL_CAPACITY
        || filter_reg->free_head == 0) {
        return IPC_ERROR_CAPACITY;
    }
    slot_ref = filter_reg->free_head;
    if (slot_ref > IPC_FILTER_POOL_CAPACITY) {
        return IPC_ERROR_INVARIANT;
    }
    slot = &filter_reg->slots[slot_ref - 1U];
    if (slot->state != IPC_FILTER_SLOT_FREE) {
        return IPC_ERROR_INVARIANT;
    }
    if (!filter_bind_endpoint_slot(ep, caller_endpoint)) {
        return IPC_ERROR_INVARIANT;
    }
    filter_reg->free_head = slot->next_slot;

    ipc_clear_bytes(slot, sizeof(*slot));
    slot->state = IPC_FILTER_SLOT_ACTIVE;
    slot->filter_type = (uint8_t)filter_type;
    slot->element_count = (uint8_t)element_count;
    slot->owner_slot = rec->owner.slot;
    slot->owner_endpoint = caller_endpoint;
    slot->next_slot = 0U;
    ipc_copy_bytes(
        slot->elements, elements, element_count * sizeof(struct ipc_filter_element)
    );

    if (ep->tail == 0) {
        ep->head = slot_ref;
        ep->tail = slot_ref;
        ep->filter_type = (uint8_t)filter_type;
    } else {
        filter_reg->slots[ep->tail - 1U].next_slot = slot_ref;
        ep->tail = slot_ref;
    }
    ++ep->filter_count;
    ep->total_elements = (uint16_t)(ep->total_elements + element_count);
    ++filter_reg->active_count;
    return IPC_OK;
}

static bool reclaim_endpoint_filter_chain(
    struct ipc_filter_registry *filter_reg,
    struct ipc_filter_endpoint *ep,
    size_t *cleared_out
)
{
    uint16_t cur = ep->head;
    size_t cleared = 0;

    while (cur != 0) {
        if (cleared >= IPC_FILTER_PER_ENDPOINT_MAX
            || cur > IPC_FILTER_POOL_CAPACITY
            || filter_reg->active_count == 0) {
            return false;
        }
        struct ipc_filter_slot *slot = &filter_reg->slots[cur - 1U];
        uint16_t next = slot->next_slot;

        if (slot->state != IPC_FILTER_SLOT_ACTIVE) {
            return false;
        }
        ipc_clear_bytes(slot, sizeof(*slot));
        slot->state = IPC_FILTER_SLOT_FREE;
        slot->next_slot = filter_reg->free_head;
        filter_reg->free_head = cur;
        --filter_reg->active_count;
        ++cleared;
        cur = next;
    }
    ep->head = 0;
    ep->tail = 0;
    ep->filter_count = 0;
    ep->total_elements = 0;
    ep->filter_type = IPC_FILTER_TYPE_NONE;
    if (cleared_out != NULL) {
        *cleared_out = cleared;
    }
    return true;
}

enum ipc_error ipc_filter_clear(
    struct ipc_filter_registry *filter_reg,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t caller_endpoint,
    size_t *cleared_out
)
{
    const struct endpoint_record *rec = NULL;
    enum ipc_error auth_err;
    struct ipc_filter_endpoint *ep;
    size_t cleared = 0;

    if (filter_reg == NULL || registry == NULL || objects == NULL
        || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC) {
        return IPC_ERROR_INVARIANT;
    }
    if (cleared_out == NULL) {
        return IPC_ERROR_ARGUMENT;
    }
    auth_err = resolve_filter_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != IPC_OK) {
        return auth_err;
    }
    if (!ipc_thread_handle_is_zero(rec->receiver_head)) {
        return IPC_ERROR_STATE;
    }
    ep = &filter_reg->endpoints[rec->owner.slot];
    if (ep->endpoint != caller_endpoint) {
        if (!filter_endpoint_is_empty(ep)) {
            return IPC_ERROR_INVARIANT;
        }
        *cleared_out = 0;
        return IPC_OK;
    }
    if (!reclaim_endpoint_filter_chain(filter_reg, ep, &cleared)) {
        return IPC_ERROR_INVARIANT;
    }
    if (ep->alarm_armed == 0 && ep->alarm_pending == 0) {
        ep->endpoint = ENDPOINT_NONE;
    }
    *cleared_out = cleared;
    return IPC_OK;
}

enum ipc_error ipc_filter_status(
    const struct ipc_filter_registry *filter_reg,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t caller_endpoint,
    struct ipc_filter_status *status_out
)
{
    const struct endpoint_record *rec = NULL;
    enum ipc_error auth_err;
    const struct ipc_filter_endpoint *ep;

    if (filter_reg == NULL || registry == NULL || objects == NULL
        || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC) {
        return IPC_ERROR_INVARIANT;
    }
    if (status_out == NULL) {
        return IPC_ERROR_ARGUMENT;
    }
    auth_err = resolve_filter_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != IPC_OK) {
        return auth_err;
    }
    ep = &filter_reg->endpoints[rec->owner.slot];
    if (ep->endpoint != caller_endpoint) {
        if (!filter_endpoint_is_empty(ep)) {
            return IPC_ERROR_INVARIANT;
        }
        *status_out = (struct ipc_filter_status){
            .version = IPC_FILTER_ABI_VERSION,
            .filter_type = IPC_FILTER_TYPE_NONE,
            .active_filters = 0,
            .active_elements = 0,
            .pool_used = filter_reg->active_count,
            .pool_capacity = IPC_FILTER_POOL_CAPACITY,
        };
    } else {
        *status_out = (struct ipc_filter_status){
            .version = IPC_FILTER_ABI_VERSION,
            .filter_type = ep->filter_type,
            .active_filters = ep->filter_count,
            .active_elements = ep->total_elements,
            .pool_used = filter_reg->active_count,
            .pool_capacity = IPC_FILTER_POOL_CAPACITY,
        };
    }
    return IPC_OK;
}

enum ipc_error ipc_filter_set_alarm(
    struct ipc_filter_registry *filter_reg,
    struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t caller_endpoint,
    uint64_t timeout_ns,
    uint64_t now_counter
)
{
    const struct endpoint_record *rec = NULL;
    enum ipc_error auth_err;
    struct ipc_filter_endpoint *ep;
    uint16_t slot;

    if (filter_reg == NULL || registry == NULL || objects == NULL
        || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC) {
        return IPC_ERROR_INVARIANT;
    }
    auth_err = resolve_filter_authorized_endpoint(registry, objects, caller_endpoint, &rec);
    if (auth_err != IPC_OK) {
        return auth_err;
    }
    slot = rec->owner.slot;
    ep = &filter_reg->endpoints[slot];
    if (ep->endpoint != caller_endpoint && !filter_endpoint_is_empty(ep)) {
        return IPC_ERROR_INVARIANT;
    }

    if (timeout_ns == 0) {
        if (ep->endpoint == caller_endpoint) {
            ep->alarm_armed = 0;
            ep->alarm_pending = 0;
            ep->alarm_deadline = 0;
            filter_reg->armed_bitmap &= ~(UINT64_C(1) << slot);
            if (ep->filter_count == 0) {
                ep->endpoint = ENDPOINT_NONE;
            }
        }
        return IPC_OK;
    }

    if (!filter_bind_endpoint_slot(ep, caller_endpoint)) {
        return IPC_ERROR_INVARIANT;
    }
    /* Clear any stale unconsumed alarm from an earlier timed wait (never touches kernel notifications). */
    ep->alarm_pending = 0;

    uint64_t ticks = platform_ns_to_ticks_ceil(timeout_ns);
    if (ticks == 0) {
        ticks = 1;
    }
    uint64_t deadline = (UINT64_MAX - now_counter < ticks)
        ? UINT64_MAX
        : (now_counter + ticks);

    ep->alarm_armed = 1;
    ep->alarm_deadline = deadline;
    filter_reg->armed_bitmap |= (UINT64_C(1) << slot);
    return IPC_OK;
}

size_t ipc_filter_check_alarms(
    struct ipc_filter_registry *filter_reg,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    uint64_t now_counter
)
{
    uint64_t pending;
    size_t fired = 0;

    if (filter_reg == NULL || registry == NULL || objects == NULL
        || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC
        || filter_reg->armed_bitmap == 0) {
        return 0;
    }
    pending = filter_reg->armed_bitmap;
    while (pending != 0) {
        size_t slot = (size_t)__builtin_ctzll(pending);
        struct ipc_filter_endpoint *ep = &filter_reg->endpoints[slot];
        struct endpoint_selection dest;
        struct ipc_queue_selection receiver;
        struct ipc_message alarm_msg;
        enum ipc_error sel_err;

        pending &= pending - UINT64_C(1);
        if (ep->alarm_armed == 0 || now_counter < ep->alarm_deadline) {
            continue;
        }
        endpoint_t target_ep = ep->endpoint;

        ep->alarm_armed = 0;
        ep->alarm_deadline = 0;
        filter_reg->armed_bitmap &= ~(UINT64_C(1) << slot);

        if (ipc_admit_active_endpoint(registry, objects, target_ep, &dest) != IPC_OK) {
            if (ep->filter_count == 0 && ep->alarm_pending == 0) {
                ep->endpoint = ENDPOINT_NONE;
            }
            continue;
        }
        canonicalize_alarm_message(&alarm_msg);
        sel_err = ipc_select_queue_filtered(
            registry, filter_reg, objects, &dest, IPC_QUEUE_RECEIVER,
            ENDPOINT_NONE, IPC_TYPE_KERNEL_ALARM, &receiver
        );
        if (sel_err == IPC_OK) {
            struct scheduler_ipc_wake_plan wake;

            if (scheduler_prepare_ipc_wake(
                    objects, receiver.handle, THREAD_RTS_IPC_RECEIVE, &wake
                ) == KERNEL_OBJECT_OK) {
                struct endpoint_record *dest_rec = &registry->endpoints[slot];
                struct thread *recv_thread = &objects->threads[receiver.handle.slot];
                uintptr_t recv_buf = recv_thread->ipc_receive_buffer;

                scheduler_commit_ipc_wake_prevalidated(objects, &wake);
                ipc_unlink_thread(
                    objects, receiver.previous, receiver.handle,
                    &dest_rec->receiver_head, &dest_rec->receiver_tail
                );
                recv_thread->ipc_queue_kind = IPC_QUEUE_NONE;
                recv_thread->ipc_next = (struct thread_handle){0, 0};
                recv_thread->ipc_receive_source = 0;
                ipc_stage_delivery(recv_thread, recv_buf, &alarm_msg);
                ep->alarm_pending = 0;
                if (ep->filter_count == 0) {
                    ep->endpoint = ENDPOINT_NONE;
                }
                ++fired;
            }
        } else if (sel_err == IPC_ERROR_NOT_READY) {
            ep->alarm_pending = 1;
            ++fired;
        } else if (ep->filter_count == 0 && ep->alarm_pending == 0) {
            ep->endpoint = ENDPOINT_NONE;
        }
    }
    return fired;
}

enum ipc_error ipc_filter_find_pending_alarm(
    const struct ipc_filter_registry *filter_reg,
    uint16_t destination_slot,
    endpoint_t destination_endpoint,
    endpoint_t source_filter,
    struct ipc_message *message_out
)
{
    const struct ipc_filter_endpoint *ep;

    if (filter_reg == NULL || source_filter != ENDPOINT_ANY) {
        return IPC_ERROR_NOT_READY;
    }
    if (filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC
        || destination_slot >= PROCESS_CAPACITY || message_out == NULL) {
        return IPC_ERROR_INVARIANT;
    }
    ep = &filter_reg->endpoints[destination_slot];
    if (ep->endpoint != destination_endpoint || ep->alarm_pending == 0) {
        return IPC_ERROR_NOT_READY;
    }
    if (!ipc_filter_allows(
            filter_reg, destination_slot, destination_endpoint,
            ENDPOINT_NONE, IPC_TYPE_KERNEL_ALARM
        )) {
        return IPC_ERROR_NOT_READY;
    }
    canonicalize_alarm_message(message_out);
    return IPC_OK;
}

void ipc_filter_consume_pending_alarm(
    struct ipc_filter_registry *filter_reg,
    uint16_t destination_slot
)
{
    struct ipc_filter_endpoint *ep;

    if (filter_reg == NULL || destination_slot >= PROCESS_CAPACITY) {
        return;
    }
    ep = &filter_reg->endpoints[destination_slot];
    ep->alarm_pending = 0;
    if (ep->filter_count == 0 && ep->alarm_armed == 0) {
        ep->endpoint = ENDPOINT_NONE;
    }
}

bool ipc_filter_close_endpoint(
    struct ipc_filter_registry *filter_reg,
    endpoint_t closing_endpoint
)
{
    struct process_handle owner_proc;
    struct ipc_filter_endpoint *ep;

    if (filter_reg == NULL || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC) {
        return false;
    }
    if (closing_endpoint == ENDPOINT_NONE || closing_endpoint == ENDPOINT_ANY) {
        return true;
    }
    if (endpoint_unpack(closing_endpoint, &owner_proc) != ENDPOINT_OK
        || owner_proc.slot >= PROCESS_CAPACITY) {
        return true;
    }
    ep = &filter_reg->endpoints[owner_proc.slot];
    if (ep->endpoint != closing_endpoint) {
        return filter_endpoint_is_empty(ep)
            && (filter_reg->armed_bitmap & (UINT64_C(1) << owner_proc.slot)) == 0;
    }
    if (!reclaim_endpoint_filter_chain(filter_reg, ep, NULL)) {
        return false;
    }
    ep->alarm_armed = 0;
    ep->alarm_pending = 0;
    ep->alarm_deadline = 0;
    filter_reg->armed_bitmap &= ~(UINT64_C(1) << owner_proc.slot);
    ipc_clear_bytes(ep, sizeof(*ep));
    ep->endpoint = ENDPOINT_NONE;
    return true;
}

bool ipc_filter_registry_validate(
    const struct ipc_filter_registry *filter_reg,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects
)
{
#if !MICROS_ENABLE_KERNEL_VALIDATORS
    (void)registry;
    (void)objects;
    return filter_reg != NULL && filter_reg->magic == IPC_FILTER_REGISTRY_MAGIC;
#else
    uint32_t free_seen = 0;
    uint32_t chain_seen = 0;
    uint32_t active_slots = 0;
    uint64_t expected_armed_bitmap = 0;
    uint16_t cur;
    size_t steps = 0;

    if (filter_reg == NULL || filter_reg->magic != IPC_FILTER_REGISTRY_MAGIC
        || filter_reg->reserved != 0
        || filter_reg->active_count > IPC_FILTER_POOL_CAPACITY) {
        return false;
    }

    /* Validate free list has no cycles and only clean FREE slots. */
    cur = filter_reg->free_head;
    while (cur != 0) {
        if (cur > IPC_FILTER_POOL_CAPACITY || steps >= IPC_FILTER_POOL_CAPACITY) {
            return false;
        }
        size_t idx = (size_t)(cur - 1U);
        uint32_t bit = UINT32_C(1) << idx;
        const struct ipc_filter_slot *s = &filter_reg->slots[idx];

        if ((free_seen & bit) != 0 || s->state != IPC_FILTER_SLOT_FREE
            || s->filter_type != 0 || s->element_count != 0 || s->reserved0 != 0
            || s->owner_slot != 0 || s->owner_endpoint != 0 || s->reserved1 != 0
            || !filter_bytes_are_zero(s->elements, sizeof(s->elements))) {
            return false;
        }
        free_seen |= bit;
        cur = s->next_slot;
        ++steps;
    }

    /* Validate all slots individually. */
    for (size_t i = 0; i < IPC_FILTER_POOL_CAPACITY; ++i) {
        const struct ipc_filter_slot *s = &filter_reg->slots[i];
        uint32_t bit = UINT32_C(1) << i;

        if (s->state == IPC_FILTER_SLOT_FREE) {
            if ((free_seen & bit) == 0) {
                return false;
            }
        } else if (s->state == IPC_FILTER_SLOT_ACTIVE) {
            if ((free_seen & bit) != 0
                || s->reserved0 != 0 || s->reserved1 != 0
                || (s->filter_type != IPC_FILTER_TYPE_BLACKLIST
                    && s->filter_type != IPC_FILTER_TYPE_WHITELIST)
                || s->element_count == 0
                || s->element_count > IPC_FILTER_MAX_ELEMENTS
                || s->owner_slot >= PROCESS_CAPACITY) {
                return false;
            }
            for (size_t e = 0; e < s->element_count; ++e) {
                if (!filter_element_is_valid(&s->elements[e])) {
                    return false;
                }
            }
            for (size_t e = s->element_count; e < IPC_FILTER_MAX_ELEMENTS; ++e) {
                if (!filter_bytes_are_zero(&s->elements[e], sizeof(s->elements[e]))) {
                    return false;
                }
            }
            if (registry != NULL && objects != NULL) {
                const struct endpoint_record *rec = NULL;

                if (endpoint_resolve_active(registry, objects, s->owner_endpoint, &rec)
                        != ENDPOINT_OK
                    || rec->owner.slot != s->owner_slot) {
                    return false;
                }
            }
            ++active_slots;
        } else {
            return false;
        }
    }
    if (active_slots != filter_reg->active_count) {
        return false;
    }

    /* Validate every per-endpoint chain and alarm state. */
    for (size_t p = 0; p < PROCESS_CAPACITY; ++p) {
        const struct ipc_filter_endpoint *ep = &filter_reg->endpoints[p];

        if (ep->alarm_armed > 1U || ep->alarm_pending > 1U || ep->reserved1 != 0) {
            return false;
        }
        if (ep->alarm_armed != 0) {
            expected_armed_bitmap |= UINT64_C(1) << p;
            if (ep->endpoint == ENDPOINT_NONE || ep->alarm_deadline == 0) {
                return false;
            }
        } else if (ep->alarm_deadline != 0) {
            return false;
        }
        if (ep->alarm_armed != 0 || ep->alarm_pending != 0) {
            if (ep->endpoint == ENDPOINT_NONE) {
                return false;
            }
            if (registry != NULL && objects != NULL) {
                const struct endpoint_record *rec = NULL;

                if (endpoint_resolve_active(registry, objects, ep->endpoint, &rec)
                        != ENDPOINT_OK
                    || rec->owner.slot != p) {
                    return false;
                }
            }
        }
        if (ep->alarm_pending != 0 && registry != NULL && objects != NULL) {
            struct thread_handle rcur = registry->endpoints[p].receiver_head;
            size_t rsteps = 0;

            while (rcur.slot != 0 || rcur.generation != 0) {
                if (rcur.slot >= THREAD_CAPACITY || rsteps >= THREAD_CAPACITY) {
                    return false;
                }
                const struct thread *rt = &objects->threads[rcur.slot];

                if (rt->ipc_receive_source == ENDPOINT_ANY
                    && ipc_filter_allows(
                        filter_reg, (uint16_t)p, ep->endpoint,
                        ENDPOINT_NONE, IPC_TYPE_KERNEL_ALARM
                    )) {
                    return false;
                }
                rcur = rt->ipc_next;
                ++rsteps;
            }
        }

        if (ep->filter_count == 0) {
            if (ep->head != 0 || ep->tail != 0 || ep->total_elements != 0
                || ep->filter_type != IPC_FILTER_TYPE_NONE) {
                return false;
            }
            if (ep->alarm_armed == 0 && ep->alarm_pending == 0
                && ep->endpoint != ENDPOINT_NONE) {
                return false;
            }
            continue;
        }
        if (ep->filter_count > IPC_FILTER_PER_ENDPOINT_MAX
            || (ep->filter_type != IPC_FILTER_TYPE_BLACKLIST
                && ep->filter_type != IPC_FILTER_TYPE_WHITELIST)
            || ep->head == 0 || ep->tail == 0
            || ep->endpoint == ENDPOINT_NONE) {
            return false;
        }

        uint16_t node = ep->head;
        uint16_t last = 0;
        size_t count = 0;
        size_t total_el = 0;

        while (node != 0) {
            if (node > IPC_FILTER_POOL_CAPACITY
                || count >= IPC_FILTER_PER_ENDPOINT_MAX) {
                return false;
            }
            size_t idx = (size_t)(node - 1U);
            uint32_t bit = UINT32_C(1) << idx;
            const struct ipc_filter_slot *s = &filter_reg->slots[idx];

            if ((chain_seen & bit) != 0 || s->state != IPC_FILTER_SLOT_ACTIVE
                || s->owner_slot != p || s->owner_endpoint != ep->endpoint
                || s->filter_type != ep->filter_type) {
                return false;
            }
            chain_seen |= bit;
            total_el += s->element_count;
            last = node;
            node = s->next_slot;
            ++count;
        }
        if (count != ep->filter_count || last != ep->tail || total_el != ep->total_elements) {
            return false;
        }
    }

    if (expected_armed_bitmap != filter_reg->armed_bitmap) {
        return false;
    }
    if ((chain_seen & free_seen) != 0) {
        return false;
    }
    /* Every active slot must appear in exactly one endpoint chain. */
    for (size_t i = 0; i < IPC_FILTER_POOL_CAPACITY; ++i) {
        uint32_t bit = UINT32_C(1) << i;
        bool is_active = filter_reg->slots[i].state == IPC_FILTER_SLOT_ACTIVE;

        if (((chain_seen & bit) != 0) != is_active) {
            return false;
        }
    }
    return true;
#endif
}
