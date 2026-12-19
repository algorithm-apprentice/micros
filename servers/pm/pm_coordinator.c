#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"
#include "lib/runtime/memory.h"

/* ---- Coordinator initialization, instance validation, and request snapshots ---- */

static bool optional_binding_is_valid(
    micros_endpoint_t ep,
    const struct micros_pm_coordinator_bindings *bindings
)
{
    return ep == 0U
        || (
            pm_common_endpoint_is_concrete(ep)
            && ep != bindings->self
            && ep != bindings->vm
            && ep != bindings->vfs
            && ep != bindings->rs
        );
}

static bool coordinator_bindings_are_valid(
    const struct micros_pm_coordinator_bindings *bindings
)
{
    return (
        pm_common_endpoint_is_concrete(bindings->self)
        && pm_common_endpoint_is_concrete(bindings->vm)
        && pm_common_endpoint_is_concrete(bindings->vfs)
        && bindings->self != bindings->vm
        && bindings->self != bindings->vfs
        && bindings->vm != bindings->vfs
        && (
            bindings->rs == 0U
            || (
                pm_common_endpoint_is_concrete(bindings->rs)
                && bindings->rs != bindings->self
                && bindings->rs != bindings->vm
                && bindings->rs != bindings->vfs
            )
        )
        && optional_binding_is_valid(bindings->blk, bindings)
        && optional_binding_is_valid(bindings->tty, bindings)
        && optional_binding_is_valid(bindings->mfs, bindings)
        && optional_binding_is_valid(bindings->net, bindings)
        && optional_binding_is_valid(bindings->sched, bindings)
        && (bindings->sched == 0U || bindings->sched != bindings->net)
    );
}

enum micros_pm_coordinator_error micros_pm_coordinator_initialize(
    struct micros_pm_coordinator *coordinator,
    struct micros_pm_table *table,
    const struct micros_pm_coordinator_bindings *bindings
)
{
    struct micros_pm_coordinator_bindings captured_bindings;

    if (
        coordinator == NULL || table == NULL || bindings == NULL
        || !coordinator_bindings_are_valid(bindings)
    ) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (micros_pm_table_validate(table) != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        coordinator->initialization_magic != 0
        || table->init_attempted || table->last_pid != 0
    ) {
        return MICROS_PM_COORDINATOR_ERROR_STATE;
    }
    pm_common_copy_bytes(&captured_bindings, bindings, sizeof(captured_bindings));
    pm_common_zero_bytes(coordinator, sizeof(*coordinator));
    coordinator->table = table;
    pm_common_copy_bytes(&coordinator->bindings, &captured_bindings, sizeof(coordinator->bindings));
    coordinator->initialization_magic = MICROS_PM_COORDINATOR_INITIALIZATION_MAGIC;
    return MICROS_PM_COORDINATOR_OK;
}

bool pm_coordinator_spawn_backend_is_complete(const struct micros_pm_coordinator_backend *backend)
{
    return backend != NULL && backend->reserve != NULL && backend->abort_reserved != NULL
        && backend->prepare_execution != NULL && backend->abort_prepared != NULL
        && backend->activate != NULL && backend->grant_create != NULL
        && backend->grant_revoke != NULL && backend->call != NULL;
}

enum micros_pm_coordinator_error pm_coordinator_validate_instance(
    const struct micros_pm_coordinator *coordinator
)
{
    return (
        coordinator != NULL
        && coordinator->initialization_magic == MICROS_PM_COORDINATOR_INITIALIZATION_MAGIC
        && coordinator->table != NULL
        && coordinator_bindings_are_valid(&coordinator->bindings)
        && coordinator->reserved0 == 0U
        && coordinator->spawn_pending == (coordinator->pending_parent_reply != 0)
        && (!coordinator->parent_lost || coordinator->spawn_pending)
        && micros_pm_table_validate_metadata(coordinator->table) == MICROS_PM_MODEL_OK
    ) ? MICROS_PM_COORDINATOR_OK : MICROS_PM_COORDINATOR_ERROR_INVARIANT;
}

enum pm_coordinator_step pm_coordinator_prepare_snapshot(
    struct micros_pm_coordinator *coordinator, const uint8_t *bytes, size_t size,
    bool init, struct micros_spawn_stack_layout *layout, enum micros_pm_result *rejection
)
{
    struct micros_spawn_request request;
    enum micros_spawn_stack_layout_error error;

    if (
        bytes == NULL || size < MICROS_SPAWN_REQUEST_SIZE_MIN
        || size > MICROS_SPAWN_REQUEST_SIZE_MAX
        || micros_spawn_request_decode(bytes, size, &request) != MICROS_SPAWN_REQUEST_OK
        || (init && (request.descriptor_action_count != 0 || bytes[request.path.offset] != '/'))
    ) {
        *rejection = MICROS_PM_RESULT_MALFORMED;
        return PM_COORDINATOR_REJECTED;
    }
    error = micros_spawn_stack_layout_plan(&request, layout);
    if (error == MICROS_SPAWN_STACK_LAYOUT_ERROR_TOO_BIG) {
        *rejection = MICROS_PM_RESULT_TOO_BIG;
        return PM_COORDINATOR_REJECTED;
    }
    if (error != MICROS_SPAWN_STACK_LAYOUT_OK) {
        return PM_COORDINATOR_CORRUPT;
    }
    if (bytes != coordinator->request_bytes) {
        (void)micros_runtime_memcpy(coordinator->request_bytes, bytes, size);
    }
    pm_common_zero_bytes(&coordinator->request_bytes[size], sizeof(coordinator->request_bytes) - size);
    return PM_COORDINATOR_ADVANCED;
}

/* ---- Call frontend, reply helpers, and peer exchanges ---- */

enum micros_pm_coordinator_error pm_coordinator_reply_response(
    uint32_t request_type, uint64_t token, enum micros_pm_result result, uint64_t pid,
    enum micros_pm_exit_kind exit_kind, int32_t exit_code,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_coordinator_response built;

    pm_common_zero_bytes(&built, sizeof(built));
    built.kind = MICROS_PM_COORDINATOR_RESPONSE_REPLY;
    built.reply_token = token;
    if (micros_pm_build_result(
        request_type, result, pid, exit_kind, exit_code, &built.message
    ) != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_copy_bytes(response, &built, sizeof(*response));
    return MICROS_PM_COORDINATOR_OK;
}

void pm_coordinator_no_reply_response(
    enum micros_pm_coordinator_response_kind kind,
    struct micros_pm_coordinator_response *response
)
{
    pm_common_zero_bytes(response, sizeof(*response));
    response->kind = kind;
    response->message.source = MICROS_ENDPOINT_NONE;
}

enum pm_coordinator_step pm_coordinator_preflight_call(
    const struct micros_pm_coordinator *coordinator, uint32_t expected_type,
    const struct micros_ipc_message *message, struct micros_pm_request *request,
    struct micros_pm_process_handle *caller, enum micros_pm_result *rejection
)
{
    enum micros_pm_protocol_status status = micros_pm_decode_request(message, request);
    enum micros_pm_model_error error;
    uint64_t pid;

    if (status == MICROS_PM_PROTOCOL_INVARIANT
        || pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK) {
        return PM_COORDINATOR_CORRUPT;
    }
    switch (status) {
    case MICROS_PM_PROTOCOL_BAD_TYPE:
        *rejection = MICROS_PM_RESULT_BAD_TYPE;
        return PM_COORDINATOR_REJECTED;
    case MICROS_PM_PROTOCOL_BAD_VERSION:
        *rejection = MICROS_PM_RESULT_BAD_VERSION;
        return PM_COORDINATOR_REJECTED;
    case MICROS_PM_PROTOCOL_MALFORMED:
        *rejection = MICROS_PM_RESULT_MALFORMED;
        return PM_COORDINATOR_REJECTED;
    case MICROS_PM_PROTOCOL_OK:
        break;
    case MICROS_PM_PROTOCOL_INVARIANT:
    default:
        return PM_COORDINATOR_CORRUPT;
    }
    if (request->type != expected_type) {
        *rejection = MICROS_PM_RESULT_BAD_TYPE;
        return PM_COORDINATOR_REJECTED;
    }
    error = pm_core_find_running_by_endpoint_prevalidated(
        coordinator->table, request->source, caller, &pid
    );
    if (error == MICROS_PM_MODEL_ERROR_STALE) {
        *rejection = MICROS_PM_RESULT_CALLER;
        return PM_COORDINATOR_REJECTED;
    }
    if (error != MICROS_PM_MODEL_OK) {
        return PM_COORDINATOR_CORRUPT;
    }
    if (!coordinator->table->runtime_enabled) {
        *rejection = MICROS_PM_RESULT_STATE;
        return PM_COORDINATOR_REJECTED;
    }
    return PM_COORDINATOR_ADVANCED;
}

enum pm_coordinator_step pm_coordinator_classify_vfs_result(
    struct pm_coordinator_spawn *spawn, uint32_t command, int32_t result
)
{
    if (result == MICROS_VFS_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    if (
        result == MICROS_VFS_CONTROL_RESULT_NO_SPACE
        && (command == MICROS_VFS_CONTROL_PREPARE_IMAGE
            || command == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS
            || command == MICROS_VFS_CONTROL_COMMIT_HIDDEN)
    ) {
        spawn->rejection = MICROS_PM_RESULT_NO_SPACE;
        return PM_COORDINATOR_REJECTED;
    }
    if (command == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS
        && result == MICROS_VFS_CONTROL_RESULT_DESCRIPTOR) {
        spawn->rejection = MICROS_PM_RESULT_DESCRIPTOR;
        return PM_COORDINATOR_REJECTED;
    }
    if (command != MICROS_VFS_CONTROL_PREPARE_IMAGE) {
        return PM_COORDINATOR_CORRUPT;
    }
    switch (result) {
    case MICROS_VFS_CONTROL_RESULT_NOT_FOUND:
        spawn->rejection = MICROS_PM_RESULT_NOT_FOUND;
        break;
    case MICROS_VFS_CONTROL_RESULT_ACCESS:
        spawn->rejection = MICROS_PM_RESULT_ACCESS;
        break;
    case MICROS_VFS_CONTROL_RESULT_TOO_BIG:
        spawn->rejection = MICROS_PM_RESULT_TOO_BIG;
        break;
    case MICROS_VFS_CONTROL_RESULT_IO:
        spawn->rejection = MICROS_PM_RESULT_IO;
        break;
    case MICROS_VFS_CONTROL_RESULT_EXECUTABLE:
        spawn->rejection = MICROS_PM_RESULT_EXECUTABLE;
        break;
    default:
        return PM_COORDINATOR_CORRUPT;
    }
    return PM_COORDINATOR_REJECTED;
}

enum micros_pm_coordinator_error pm_coordinator_vfs_exchange(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
)
{
    struct micros_ipc_message message;

    if (
        micros_pm_coordinator_build_vfs_control(command, arguments, &message)
            != MICROS_PM_COORDINATOR_PROTOCOL_OK
        || backend->call(context, coordinator->bindings.vfs, &message)
            != MICROS_SYSCALL_ABI_OK
        || micros_pm_coordinator_decode_vfs_result(
            coordinator->bindings.vfs, command, &message, result
        ) != MICROS_PM_COORDINATOR_PROTOCOL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum pm_coordinator_step pm_coordinator_vfs_call(
    struct pm_coordinator_spawn *spawn, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
)
{
    if (pm_coordinator_vfs_exchange(
        spawn->coordinator, spawn->backend, spawn->context, command, arguments, result
    ) != MICROS_PM_COORDINATOR_OK) {
        return PM_COORDINATOR_CORRUPT;
    }
    return pm_coordinator_classify_vfs_result(spawn, command, result->result);
}

enum micros_pm_coordinator_error pm_coordinator_vm_exchange(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
)
{
    struct micros_ipc_message message;

    if (
        micros_pm_coordinator_build_vm_control(command, arguments, &message)
            != MICROS_PM_COORDINATOR_PROTOCOL_OK
        || backend->call(context, coordinator->bindings.vm, &message)
            != MICROS_SYSCALL_ABI_OK
        || micros_pm_coordinator_decode_vm_result(
            coordinator->bindings.vm, command, &message, result
        ) != MICROS_PM_COORDINATOR_PROTOCOL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    return MICROS_PM_COORDINATOR_OK;
}

enum pm_coordinator_step pm_coordinator_vm_call(
    struct pm_coordinator_spawn *spawn, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
)
{
    if (pm_coordinator_vm_exchange(
        spawn->coordinator, spawn->backend, spawn->context, command, arguments, result
    ) != MICROS_PM_COORDINATOR_OK) {
        return PM_COORDINATOR_CORRUPT;
    }
    if (result->result == MICROS_VM_CONTROL_RESULT_OK) {
        return PM_COORDINATOR_ADVANCED;
    }
    if (command != MICROS_VM_CONTROL_LOAD && command != MICROS_VM_CONTROL_EXEC_LOAD) {
        return PM_COORDINATOR_CORRUPT;
    }
    switch (result->result) {
    case MICROS_VM_CONTROL_RESULT_NO_SPACE:
        spawn->rejection = MICROS_PM_RESULT_NO_SPACE;
        break;
    case MICROS_VM_CONTROL_RESULT_EXECUTABLE:
        spawn->rejection = MICROS_PM_RESULT_EXECUTABLE;
        break;
    case MICROS_VM_CONTROL_RESULT_TOO_BIG:
        spawn->rejection = MICROS_PM_RESULT_TOO_BIG;
        break;
    default:
        return PM_COORDINATOR_CORRUPT;
    }
    return PM_COORDINATOR_REJECTED;
}

/* ---- Init spawn, parent-loss notification, and public spawn request ---- */

enum micros_pm_coordinator_error micros_pm_coordinator_spawn_init(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const uint8_t *request_bytes,
    size_t request_size,
    struct micros_pm_coordinator_child *child
)
{
    struct pm_coordinator_spawn spawn;
    struct micros_spawn_stack_layout layout;
    struct micros_pm_coordinator_child activated;
    struct micros_pm_command_name command;
    enum micros_pm_model_error model_error;
    enum micros_pm_coordinator_error error;
    enum pm_coordinator_step step;

    if (coordinator == NULL || child == NULL || !pm_coordinator_spawn_backend_is_complete(backend)) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (!coordinator->table->runtime_enabled || coordinator->table->init_attempted) {
        return MICROS_PM_COORDINATOR_ERROR_STATE;
    }
    step = pm_coordinator_prepare_snapshot(
        coordinator, request_bytes, request_size, true, &layout, &spawn.rejection
    );
    if (step != PM_COORDINATOR_ADVANCED) {
        return step == PM_COORDINATOR_REJECTED
            ? MICROS_PM_COORDINATOR_ERROR_ARGUMENT : MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (coordinator->last_spawn_token == UINT64_MAX) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        micros_pm_command_name_build(
            coordinator->request_bytes,
            request_size,
            &command
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(&spawn, sizeof(spawn));
    spawn.coordinator = coordinator;
    spawn.backend = backend;
    spawn.context = backend_context;
    spawn.init = true;
    spawn.parent_endpoint = MICROS_ENDPOINT_NONE;
    spawn.request_size = request_size;
    spawn.expected_stack = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;
    model_error = micros_pm_begin_init_named(
        coordinator->table, &command, &spawn.child, &spawn.pid
    );
    if (model_error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    ++coordinator->last_spawn_token;
    spawn.spawn_token = coordinator->last_spawn_token;
    spawn.record = &coordinator->table->records[spawn.child.slot];
    step = pm_coordinator_run_spawn(&spawn);
    if (step == PM_COORDINATOR_REJECTED) {
        error = pm_coordinator_rollback_spawn(&spawn);
        return error == MICROS_PM_COORDINATOR_OK
            ? MICROS_PM_COORDINATOR_ERROR_INVARIANT : error;
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    pm_common_zero_bytes(&activated, sizeof(activated));
    activated.process = spawn.child;
    activated.pid = spawn.pid;
    activated.endpoint = spawn.record->endpoint;
    *child = activated;
    return MICROS_PM_COORDINATOR_OK;
}

enum micros_pm_coordinator_error micros_pm_coordinator_parent_lost(
    struct micros_pm_coordinator *coordinator,
    uint64_t reply_token
)
{
    if (coordinator == NULL || reply_token == 0) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    if (pm_coordinator_validate_instance(coordinator) != MICROS_PM_COORDINATOR_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (!coordinator->spawn_pending || coordinator->parent_lost
        || coordinator->pending_parent_reply != reply_token) {
        return MICROS_PM_COORDINATOR_ERROR_STATE;
    }
    coordinator->parent_lost = true;
    return MICROS_PM_COORDINATOR_OK;
}

static enum micros_pm_coordinator_error build_spawn_response(
    uint32_t request_type, uint64_t reply_token, enum micros_pm_result result, uint64_t pid,
    struct micros_pm_coordinator_response *response
)
{
    return pm_coordinator_reply_response(
        request_type, reply_token, result, pid, MICROS_PM_EXIT_NONE, 0, response
    );
}

static bool parent_grant_failure_is_expected(micros_runtime_result_t status)
{
    switch (status) {
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return true;
    default:
        return false;
    }
}

static enum pm_coordinator_step copy_parent_request(
    struct pm_coordinator_spawn *spawn, const struct micros_pm_request *request,
    struct micros_spawn_stack_layout *layout
)
{
    micros_runtime_result_t status;

    pm_common_zero_bytes(spawn->coordinator->request_bytes,
                         sizeof(spawn->coordinator->request_bytes));
    status = spawn->backend->grant_copy_from(
        spawn->context, request->source, request->grant, 0,
        (uintptr_t)spawn->coordinator->request_bytes, request->request_size
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        if (!parent_grant_failure_is_expected(status)) {
            return PM_COORDINATOR_CORRUPT;
        }
        pm_common_zero_bytes(spawn->coordinator->request_bytes,
                             sizeof(spawn->coordinator->request_bytes));
        spawn->rejection = MICROS_PM_RESULT_GRANT;
        return PM_COORDINATOR_REJECTED;
    }
    return pm_coordinator_prepare_snapshot(
        spawn->coordinator, spawn->coordinator->request_bytes, request->request_size,
        false, layout, &spawn->rejection
    );
}

static enum micros_pm_coordinator_error finish_public_spawn(
    struct pm_coordinator_spawn *spawn, enum pm_coordinator_step step,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_coordinator_response built;
    enum micros_pm_coordinator_error error;
    bool lost;

    if (step == PM_COORDINATOR_REJECTED || step == PM_COORDINATOR_PARENT_GONE) {
        error = pm_coordinator_rollback_spawn(spawn);
        if (error != MICROS_PM_COORDINATOR_OK) {
            return error;
        }
    } else if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    lost = spawn->coordinator->parent_lost;
    spawn->coordinator->spawn_pending = false;
    spawn->coordinator->pending_parent_reply = 0;
    spawn->coordinator->parent_lost = false;
    pm_common_zero_bytes(spawn->coordinator->request_bytes,
                         sizeof(spawn->coordinator->request_bytes));
    if (lost) {
        pm_common_zero_bytes(&built, sizeof(built));
        built.kind = MICROS_PM_COORDINATOR_RESPONSE_PARENT_LOST;
        built.message.source = MICROS_ENDPOINT_NONE;
        pm_common_copy_bytes(response, &built, sizeof(*response));
        return MICROS_PM_COORDINATOR_OK;
    }
    {
        uint64_t reply_pid = 0U;

        if (step == PM_COORDINATOR_ADVANCED) {
            uint16_t pslot = spawn->coordinator->table->records[spawn->child.slot].parent.slot;

            reply_pid = pm_container_visible_pid(
                spawn->coordinator->table, pslot, spawn->child.slot
            );
            if (reply_pid == 0U) {
                reply_pid = spawn->pid;
            }
        }
        return build_spawn_response(
            MICROS_PM_MESSAGE_SPAWN, spawn->parent_reply_token,
            step == PM_COORDINATOR_ADVANCED ? MICROS_PM_RESULT_OK : spawn->rejection,
            reply_pid, response
        );
    }
}

static enum micros_pm_coordinator_error reserve_public_child(
    struct pm_coordinator_spawn *spawn, const struct micros_pm_request *request,
    struct micros_pm_process_handle parent, struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_command_name command;
    enum micros_pm_model_error error;

    error = pm_spawn_check_capacity(spawn->coordinator->table);
    if (error == MICROS_PM_MODEL_ERROR_CAPACITY) {
        return build_spawn_response(
            request->type, request->reply_token, MICROS_PM_RESULT_NO_SPACE, 0, response
        );
    }
    if (error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (spawn->coordinator->last_spawn_token == UINT64_MAX) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (
        micros_pm_command_name_build(
            spawn->coordinator->request_bytes,
            request->request_size,
            &command
        ) != MICROS_PM_MODEL_OK
    ) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    error = micros_pm_begin_spawn_named(
        spawn->coordinator->table,
        parent,
        request->reply_token,
        &command,
        &spawn->child,
        &spawn->pid
    );
    if (error == MICROS_PM_MODEL_ERROR_STATE || error == MICROS_PM_MODEL_ERROR_BUSY) {
        return build_spawn_response(
            request->type, request->reply_token, MICROS_PM_RESULT_BUSY, 0, response
        );
    }
    if (error == MICROS_PM_MODEL_ERROR_CAPACITY) {
        return build_spawn_response(
            request->type, request->reply_token, MICROS_PM_RESULT_NO_SPACE, 0, response
        );
    }
    if (error != MICROS_PM_MODEL_OK) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    ++spawn->coordinator->last_spawn_token;
    spawn->spawn_token = spawn->coordinator->last_spawn_token;
    spawn->coordinator->spawn_pending = true;
    spawn->coordinator->pending_parent_reply = request->reply_token;
    spawn->coordinator->parent_lost = false;
    spawn->record = &spawn->coordinator->table->records[spawn->child.slot];
    return finish_public_spawn(spawn, pm_coordinator_run_spawn(spawn), response);
}

enum micros_pm_coordinator_error micros_pm_coordinator_spawn_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
)
{
    struct micros_pm_request request;
    struct micros_pm_process_handle parent;
    struct micros_spawn_stack_layout layout;
    struct pm_coordinator_spawn spawn;
    enum micros_pm_result result;
    enum pm_coordinator_step step;

    if (coordinator == NULL || message == NULL || response == NULL
        || !pm_coordinator_spawn_backend_is_complete(backend)
        || backend->grant_copy_from == NULL) {
        return MICROS_PM_COORDINATOR_ERROR_ARGUMENT;
    }
    step = pm_coordinator_preflight_call(
        coordinator, MICROS_PM_MESSAGE_SPAWN, message, &request, &parent, &result
    );
    if (step == PM_COORDINATOR_CORRUPT) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    if (step == PM_COORDINATOR_REJECTED) {
        return build_spawn_response(message->type, message->reply_token, result, 0, response);
    }
    if (coordinator->spawn_pending) {
        return MICROS_PM_COORDINATOR_ERROR_STATE;
    }
    if (coordinator->shutdown_phase != MICROS_PM_SHUTDOWN_PHASE_IDLE) {
        return build_spawn_response(
            request.type, request.reply_token, MICROS_PM_RESULT_BUSY, 0, response
        );
    }
    pm_common_zero_bytes(&spawn, sizeof(spawn));
    spawn.coordinator = coordinator;
    spawn.backend = backend;
    spawn.context = backend_context;
    spawn.parent_endpoint = request.source;
    spawn.parent_reply_token = request.reply_token;
    spawn.request_size = request.request_size;
    step = copy_parent_request(&spawn, &request, &layout);
    if (step == PM_COORDINATOR_REJECTED) {
        return build_spawn_response(
            request.type, request.reply_token, spawn.rejection, 0, response
        );
    }
    if (step != PM_COORDINATOR_ADVANCED) {
        return MICROS_PM_COORDINATOR_ERROR_INVARIANT;
    }
    spawn.expected_stack = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;
    return reserve_public_child(&spawn, &request, parent, response);
}
