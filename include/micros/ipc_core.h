#ifndef IPC_CORE_H
#define IPC_CORE_H

#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/scheduler_core.h"

struct ipc_kernel_notification_plan {
    bool active;
    bool deliver_to_receiver;
    uint16_t destination_slot;
    uint32_t reserved;
    uint64_t event_mask;
    struct thread_handle previous_receiver;
    struct thread_handle receiver;
    uintptr_t receive_buffer;
    struct ipc_message notification;
    struct scheduler_ipc_wake_plan wake;
};

bool ipc_thread_has_staged_kernel_notification(
    const struct thread *thread
);

/*
 * Portable operations consume a scheduler-held, non-current thread. Target
 * syscall integration owns the later current-thread transition and return
 * selection.
 */
enum ipc_error ipc_send(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle sender,
    endpoint_t destination,
    const struct ipc_message *message
);

enum ipc_error ipc_call(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle caller,
    endpoint_t destination,
    const struct ipc_message *request,
    uintptr_t reply_buffer
);

enum ipc_error ipc_reply(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle replier,
    uint64_t reply_token,
    const struct ipc_message *message
);

enum ipc_error ipc_reply_expected_caller(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle replier,
    uint64_t reply_token,
    endpoint_t expected_caller,
    const struct ipc_message *message
);

enum ipc_error ipc_reply_receive(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle replier,
    uint64_t reply_token,
    const struct ipc_message *reply_message,
    endpoint_t source,
    uintptr_t receive_buffer
);

enum ipc_error ipc_notify(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle notifier,
    endpoint_t destination,
    uint64_t event_mask
);

/* Kernel-internal pseudo-source; IRQ routing owns destination authority. */
enum ipc_error ipc_inject_kernel_notification(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t destination,
    uint64_t event_mask
);

enum ipc_error ipc_prepare_kernel_notification(
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t destination,
    uint64_t event_mask,
    struct ipc_kernel_notification_plan *plan
);

void ipc_commit_kernel_notification_prevalidated(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct ipc_kernel_notification_plan *plan
);

enum ipc_error ipc_receive(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle receiver,
    endpoint_t source,
    uintptr_t receive_buffer
);

enum ipc_error ipc_endpoint_close(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint
);

enum ipc_error ipc_stage_thread_no_message_completion(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle thread,
    enum ipc_error result
);

enum ipc_error ipc_sender_enqueue(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle sender,
    endpoint_t destination,
    const struct ipc_message *message,
    uint64_t reply_token,
    uintptr_t reply_buffer
);

enum ipc_error ipc_receiver_enqueue(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle receiver,
    endpoint_t source,
    uintptr_t receive_buffer
);

enum ipc_error ipc_receiver_commit_delivery(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle receiver,
    endpoint_t source,
    uintptr_t receive_buffer,
    struct thread_handle *matched_sender
);

enum ipc_error ipc_sender_commit_delivery(
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    struct thread_handle sender,
    endpoint_t destination,
    const struct ipc_message *message,
    struct thread_handle *matched_receiver
);

#endif
