#include "tests/host/pm_test_internal.h"
#include "tests/host/pm_control_test_internal.h"
#include "tests/host/pm_control_execution_test_internal.h"
#include "tests/host/pm_coordinator_spawn_fixture.h"
#include "kernel/pm/pm_control_runtime_core.h"
#include "kernel/grant/grant_internal.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_service_internal.h"
#include "micros/work_observation.h"

#include <inttypes.h>
#include <stdlib.h>
#if defined(MICROS_TEST_WORK_COUNTS)
#include "tests/work/work_counts.h"
#endif
#if defined(MICROS_SELECTED_PM_LAUNCHER)
#include <unistd.h>
#endif

void pm04_test_core_copy(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_core_clear(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_output_copy(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_runtime_clear(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_common_clear(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_service_clear(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_service_copy(void *destination, const void *source, size_t size, uint8_t value);
void pm04_test_service_fill(void *destination, const void *source, size_t size, uint8_t value);

#define REQUIRE(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "PM01_FIXTURE_FAILURE line=%d expression=%s\n", __LINE__, #condition); \
            return false; \
        } \
    } while (false)

struct pm01_context {
    struct micros_pm_table table;
    struct micros_pm_table before_table;
    struct coordinator_spawn_fixture coordinator;
    struct pm_service_context service;
    struct micros_kernel_objects objects;
    struct micros_kernel_objects before_objects;
    struct micros_pm_control_state kernel;
    struct micros_pm_control_state before_kernel;
    struct pm_control_execution_test_context before_execution;
    struct micros_grant_registry grants;
    struct micros_grant_registry before_grants;
    _Alignas(8) uint8_t movement_source[sizeof(struct micros_pm_table) + 32];
    _Alignas(8) uint8_t movement_target[sizeof(struct micros_pm_table) + 32];
    uint8_t movement_expected[sizeof(struct micros_pm_table) + 32];
    size_t cases;
#if defined(MICROS_TEST_WORK_COUNTS)
    struct micros_test_work_snapshot snapshot;
#endif
};

static struct pm01_context context;

const struct micros_pm_coordinator_backend *pm_service_backend_get(void)
{
    /* The native service cases deliberately exercise the real static admission path. */
    abort();
}

static uint64_t digest(uint64_t value, const void *storage, size_t size)
{
    const unsigned char *bytes = storage;

    for (size_t index = 0; index < size; ++index) {
        value = (value ^ bytes[index]) * UINT64_C(1099511628211);
    }
    return value;
}

static uint64_t kernel_digest(
    const struct micros_pm_control_state *state, const struct micros_kernel_objects *objects
)
{
    uint64_t value = digest(UINT64_C(14695981039346656037), state, sizeof(*state));

    value = digest(value, objects, offsetof(struct micros_kernel_objects, processes));
    for (size_t index = 0; index < MICROS_PROCESS_CAPACITY; ++index) {
        const struct micros_process *process = &objects->processes[index];
        const uint64_t fields[] = {
            process->slot_state, process->generation, process->live_thread_count,
            process->sole_thread.slot, process->sole_thread.generation, process->address_space_root,
            process->primary_endpoint, process->privilege_profile, process->endpoint_lifecycle_consumed,
        };

        value = digest(value, fields, sizeof(fields));
    }
    return value;
}

static bool start_capture(void)
{
#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_begin(
        UINT64_C(0x504d30314e000001), context.cases + 1,
        (UINT32_C(1) << MICROS_WORK_OWNER_PM_SERVICE)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_PM)
            | (UINT32_C(1) << MICROS_WORK_OWNER_LIB_SPAWN)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_OBJECTS)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_SCHEDULER)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_ENDPOINT)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_GRANT)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_VM)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_BOOT)
            | (UINT32_C(1) << MICROS_WORK_OWNER_RUNTIME)
    ) == MICROS_TEST_WORK_OK);
#endif
    return true;
}

static bool finish_capture(void)
{
#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_finish(&context.snapshot) == MICROS_TEST_WORK_OK);
#endif
    return true;
}

static bool emit_capture(
    const char *name, int result, bool preserved, uint64_t before, uint64_t after
)
{
    ++context.cases;
    printf("MICROS_PM01_CASE {\"version\":1,\"case\":%zu,\"name\":\"%s\",\"result\":%d,"
           "\"preserved\":%u,\"before_state\":%" PRIu64 ",\"after_state\":%" PRIu64 "}\n",
           context.cases, name, result, (unsigned)preserved, before, after);
#if defined(MICROS_TEST_WORK_COUNTS)
    const struct micros_test_work_snapshot *snapshot = &context.snapshot;

    printf("MICROS_PM01_WORK {\"version\":%u,\"reserved0\":%u,\"producer\":%" PRIu64
           ",\"case\":%" PRIu64 ",\"owner_mask\":%u,\"reserved1\":%u,\"counts\":[",
           snapshot->version, snapshot->reserved0, snapshot->producer_label, snapshot->capture_label,
           snapshot->owner_mask, snapshot->reserved1);
    for (size_t owner = 0; owner < MICROS_WORK_OWNER_COUNT; ++owner) {
        printf("%s[", owner == 0 ? "" : ",");
        for (size_t kind = 0; kind < MICROS_WORK_KIND_COUNT; ++kind) {
            printf("%s%" PRIu64, kind == 0 ? "" : ",", snapshot->counts[owner][kind]);
        }
        putchar(']');
    }
    puts("]}");
#endif
    return true;
}

static bool begin(struct micros_pm_table *table)
{
    if (table != NULL) {
        context.before_table = *table;
    } else {
        context.before_kernel = context.kernel;
        context.before_objects = context.objects;
    }
    return start_capture();
}

static bool report(
    struct micros_pm_table *table, const char *name, int result, int expected, bool full_valid
)
{
    uint64_t before = UINT64_C(14695981039346656037);
    uint64_t after = before;
    bool preserved;

    REQUIRE(finish_capture());
    if (result != expected) {
        fprintf(stderr, "PM01_EXPECTATION case=%s result=%d expected=%d\n", name, result, expected);
        return false;
    }
    if (table != NULL) {
        before = digest(before, &context.before_table, sizeof(*table));
        after = digest(after, table, sizeof(*table));
        preserved = memcmp(&context.before_table, table, sizeof(*table)) == 0;
        REQUIRE(micros_pm_table_validate(table)
                == (full_valid ? MICROS_PM_MODEL_OK : MICROS_PM_MODEL_ERROR_INVARIANT));
    } else {
        /* Handle padding is not semantic. The complete registry must still be byte-preserved. */
        before = kernel_digest(&context.before_kernel, &context.before_objects);
        after = kernel_digest(&context.kernel, &context.objects);
        preserved = memcmp(&context.before_kernel, &context.kernel, sizeof(context.kernel)) == 0
            && memcmp(&context.before_objects, &context.objects, sizeof(context.objects)) == 0;
        REQUIRE(micros_pm_control_state_validate_objects(&context.kernel, &context.objects)
                == (full_valid ? MICROS_PM_CONTROL_OK : MICROS_PM_CONTROL_ERROR_INVARIANT));
    }
    return emit_capture(name, result, preserved, before, after);
}

static bool lookup_cases(void)
{
    struct micros_pm_table *table = &context.table;
    struct micros_pm_process_handle init, child, found;
    const struct micros_pm_process_record *record = NULL;
    uint64_t pid, found_pid;
    int result;

    REQUIRE(pm_test_initialize_running_init(table, &init));
    REQUIRE(pm_test_spawn_running_child(table, init, UINT32_C(0x103f), &child, &pid));
    REQUIRE(child.slot == 1 && pid == 2);
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, UINT32_C(0x103f), &found, &found_pid);
    REQUIRE(report(table, "caller-sparse", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(pm_test_handles_equal(found, child) && found_pid == pid);

    for (uint16_t index = 1; index < 63; ++index) {
        REQUIRE(pm_test_spawn_running_child(table, init, UINT32_C(0x1000) + index, &child, &pid));
    }
    REQUIRE(child.slot == 63 && pid == 64);
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, UINT32_C(0x103e), &found, &found_pid);
    REQUIRE(report(table, "caller-dense", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(pm_test_handles_equal(found, child) && found_pid == pid);
    REQUIRE(begin(table));
    result = micros_pm_process_resolve(table, child, &record);
    REQUIRE(report(table, "handle-dense", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(record == &table->records[63]);
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, UINT32_C(0x203e), &found, &found_pid);
    REQUIRE(report(table, "caller-stale", result, MICROS_PM_MODEL_ERROR_STALE, true));
    REQUIRE(pm_test_handles_equal(found, child) && found_pid == pid);
    REQUIRE(begin(table));
    result = micros_pm_table_validate(table);
    REQUIRE(report(table, "diagnostic", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_begin_spawn(table, init, 102, &found, &found_pid);
    REQUIRE(report(table, "capacity-full", result, MICROS_PM_MODEL_ERROR_CAPACITY, true));
    REQUIRE(pm_test_handles_equal(found, child) && found_pid == pid);
    table->records[62].reserved1 = 1;
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, UINT32_C(0x103f), &found, &found_pid);
    REQUIRE(report(table, "unrelated-record", result, MICROS_PM_MODEL_OK, false));
    REQUIRE(found.slot == 1 && found.generation == 1 && found_pid == 2);
    return true;
}

static bool lifecycle_cases(void)
{
    struct micros_pm_table *table = &context.table;
    struct micros_pm_process_handle init, child, found = {0, 0, 0};
    struct micros_pm_wait_outcome wait;
    struct micros_pm_wait_outcomes outcomes;
    struct micros_pm_exit_effects effects;
    uint64_t pid, reply, found_pid = UINT64_MAX;
    const micros_endpoint_t endpoint = UINT32_C(0x1029);
    int result;

    REQUIRE(pm_test_initialize_running_init(table, &init));
    REQUIRE(begin(table));
    result = micros_pm_begin_spawn(table, init, 101, &child, &pid);
    REQUIRE(report(table, "reserve", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(child.slot == 1 && child.generation == 1 && pid == 2);
    REQUIRE(begin(table));
    result = micros_pm_spawn_reserve_kernel(table, child, 11);
    REQUIRE(report(table, "reserve-kernel", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_spawn_prepare_image(table, child, 12);
    REQUIRE(report(table, "prepare-image", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_spawn_freeze_mappings(table, child, 13, 14);
    REQUIRE(report(table, "freeze-mappings", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_spawn_prepare_descriptors(table, child, 15);
    REQUIRE(report(table, "prepare-descriptors", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_spawn_prepare_execution(table, child, 16, endpoint);
    REQUIRE(report(table, "prepare-execution", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, endpoint, &found, &found_pid);
    REQUIRE(report(table, "caller-hidden", result, MICROS_PM_MODEL_ERROR_STALE, true));
    REQUIRE(found.generation == 0 && found_pid == UINT64_MAX);
    REQUIRE(begin(table));
    result = micros_pm_spawn_commit_hidden(table, child, 17);
    REQUIRE(report(table, "commit-hidden", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_spawn_activate(table, child, endpoint, &reply);
    REQUIRE(report(table, "activate", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(reply == 101 && table->records[child.slot].endpoint == endpoint);
    REQUIRE(begin(table));
    result = micros_pm_wait_begin(table, init, pid, 0, 401, &wait);
    REQUIRE(report(table, "wait-begin", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(wait.action == MICROS_PM_WAIT_ACTION_BLOCKED);
    REQUIRE(begin(table));
    result = micros_pm_exit_begin(table, child, 901, MICROS_PM_EXIT_NORMAL, 29, &effects);
    REQUIRE(report(table, "exit-begin", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(effects.reparented_count == 0);
    REQUIRE(begin(table));
    result = micros_pm_find_running_by_endpoint(table, endpoint, &found, &found_pid);
    REQUIRE(report(table, "caller-closing", result, MICROS_PM_MODEL_ERROR_STALE, true));
    REQUIRE(begin(table));
    result = micros_pm_exit_detach(table, child, 901);
    REQUIRE(report(table, "exit-detach", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_exit_release_vm(table, child, 901);
    REQUIRE(report(table, "exit-release-vm", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(begin(table));
    result = micros_pm_exit_release_process(table, child, 901, &outcomes);
    REQUIRE(report(table, "zombie", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(outcomes.count == 1 && outcomes.entries[0].child_pid == 2
            && outcomes.entries[0].exit_code == 29 && outcomes.entries[0].reply_token == 401);
    const struct micros_pm_process_record *waiting;
    REQUIRE(begin(table));
    result = micros_pm_process_resolve(table, init, &waiting);
    REQUIRE(report(table, "wait-ready-lookup", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(waiting == &table->records[init.slot] && waiting->wait.result_ready);
    REQUIRE(begin(table));
    result = micros_pm_wait_reply_complete(table, init, 401, true);
    REQUIRE(report(table, "wait-complete", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(table->records[child.slot].state == MICROS_PM_PROCESS_FREE);
    return true;
}

static bool coordinator_cases(void)
{
    struct coordinator_spawn_fixture *fixture = &context.coordinator;
    struct micros_pm_coordinator_child child;
    struct micros_pm_coordinator_response response;
    struct micros_ipc_message request;
    int result;

    REQUIRE(coordinator_spawn_fixture_initialize(fixture));
    REQUIRE(begin(&fixture->table));
    result = micros_pm_coordinator_spawn_init(
        &fixture->coordinator, coordinator_spawn_fixture_backend(), fixture,
        fixture->request, fixture->request_size, &child);
    REQUIRE(report(&fixture->table, "coordinator-init", result, MICROS_PM_COORDINATOR_OK, true));
    REQUIRE(!fixture->violation && child.pid == 1 && child.process.slot == 0
            && child.endpoint == UINT32_C(0x1006) && fixture->trace_count == 11
            && fixture->published && fixture->vm_committed && !fixture->grant_live && !fixture->image_live);
    for (unsigned failure = 0; failure < 2; ++failure) {
        REQUIRE(coordinator_spawn_fixture_initialize_parent(fixture));
        fixture->fail_step = failure ? COORDINATOR_MOCK_PREPARE_DESCRIPTORS : 0;
        request = coordinator_spawn_fixture_request(fixture);
        REQUIRE(begin(&fixture->table));
        result = micros_pm_coordinator_spawn_request(
            &fixture->coordinator, coordinator_spawn_fixture_backend(), fixture, &request, &response);
        REQUIRE(report(&fixture->table, failure ? "coordinator-rollback" : "coordinator-spawn",
                       result, MICROS_PM_COORDINATOR_OK, true));
        REQUIRE(!fixture->violation && response.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
                && coordinator_spawn_fixture_result_code(&response.message)
                    == (failure ? MICROS_PM_RESULT_NO_SPACE : MICROS_PM_RESULT_OK)
                && coordinator_spawn_fixture_result_pid(&response.message) == (failure ? 0 : 2));
        REQUIRE(failure ? coordinator_spawn_fixture_resources_are_empty(fixture)
                        : fixture->published && fixture->vm_committed && !fixture->grant_live && !fixture->image_live);
    }
    return true;
}

static bool service_cases(void)
{
    struct pm_service_context *service = &context.service;
    struct micros_ipc_message request = pm_test_wait_request(MICROS_PM_WAIT_NOHANG, 0);
    struct micros_ipc_message reply;

    memset(service, 0, sizeof(*service));
    REQUIRE(micros_pm_table_initialize(&service->process_table) == MICROS_PM_MODEL_OK);
    for (unsigned valid = 0; valid < 2; ++valid) {
        request.payload[0] = valid ? MICROS_PM_PROTOCOL_VERSION : 2;
        REQUIRE(begin(&service->process_table));
        enum micros_pm_coordinator_response_kind kind = pm_service_serve_request(service, &request, &reply);
        REQUIRE(report(&service->process_table, valid ? "service-caller" : "service-version", 0, 0, true));
        REQUIRE(kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY
                && coordinator_spawn_fixture_result_code(&reply)
                    == (valid ? MICROS_PM_RESULT_CALLER : MICROS_PM_RESULT_BAD_VERSION));
    }
    return true;
}

static bool kernel_cases(void)
{
    struct micros_pm_control_reserve_plan plan, first;
    struct micros_pm_control_abort_plan abort;
    int result;

    REQUIRE(pm_control_test_initialize_fixture(&context.objects, &context.kernel));
    REQUIRE(begin(NULL));
    result = micros_pm_control_reserve_preflight(&context.kernel, &context.objects, &plan);
    REQUIRE(report(NULL, "kernel-reserve", result, MICROS_PM_CONTROL_OK, true));
    REQUIRE(plan.process.slot == 3 && plan.process.generation == 1 && plan.transaction == 1);
    first = plan;
    REQUIRE(begin(NULL));
    result = micros_pm_control_reserve_preflight(&context.kernel, &context.objects, &plan);
    REQUIRE(report(NULL, "kernel-repeated-preflight", result, MICROS_PM_CONTROL_OK, true));
    REQUIRE(memcmp(&first, &plan, sizeof(plan)) == 0);
    micros_pm_control_reserve_commit_prevalidated(&context.kernel, &context.objects, &plan);
    REQUIRE(micros_pm_control_abort_preflight(&context.kernel, &context.objects, plan.transaction, &abort)
            == MICROS_PM_CONTROL_OK);
    micros_pm_control_abort_commit_prevalidated(&context.kernel, &context.objects, &abort);
    REQUIRE(begin(NULL));
    result = micros_pm_control_reserve_preflight(&context.kernel, &context.objects, &plan);
    REQUIRE(report(NULL, "kernel-next-slot", result, MICROS_PM_CONTROL_OK, true));
    REQUIRE(plan.process.slot == 4 && plan.process.generation == 1 && context.kernel.reservation_origin == 4);
    return true;
}

static bool asymmetric_history_cases(void)
{
    struct micros_pm_table *table = &context.table;
    struct micros_pm_process_handle init, child;
    struct micros_pm_control_state before_kernel;
    struct micros_pm_control_reserve_plan plan;
    struct micros_pm_control_abort_plan abort;
    struct micros_pm_spawn_rollback_action action;
    uint64_t pid;
    uint32_t released;
    int result;

    REQUIRE(pm_test_initialize_running_init(table, &init)
            && pm_control_test_initialize_fixture(&context.objects, &context.kernel));
    for (size_t index = 3; index < MICROS_PROCESS_CAPACITY; ++index) {
        context.objects.processes[index].slot_state = MICROS_KERNEL_OBJECT_SLOT_QUARANTINED;
        context.objects.processes[index].generation = MICROS_PROCESS_GENERATION_MAX;
    }
    context.kernel.reservation_origin = 63;
    before_kernel = context.kernel;
    REQUIRE(begin(table));
    REQUIRE(micros_pm_begin_spawn(table, init, 101, &child, &pid) == MICROS_PM_MODEL_OK);
    result = micros_pm_control_reserve_preflight(&context.kernel, &context.objects, &plan);
    REQUIRE(pm_test_rollback_spawn(table, child, MICROS_PM_SPAWN_PM_RECORD_RESERVED, 101, false, &released));
    REQUIRE(report(table, "kernel-failure-history", result, MICROS_PM_CONTROL_ERROR_CAPACITY, true));
    REQUIRE(table->allocation_origin == 2 && table->last_pid == 2 && released == 0
            && memcmp(&context.kernel, &before_kernel, sizeof(before_kernel)) == 0);

    REQUIRE(pm_control_test_initialize_fixture(&context.objects, &context.kernel));
    context.kernel.reservation_origin = 9;
    REQUIRE(begin(table));
    REQUIRE(micros_pm_begin_spawn(table, init, 102, &child, &pid) == MICROS_PM_MODEL_OK
            && micros_pm_control_reserve_preflight(&context.kernel, &context.objects, &plan) == MICROS_PM_CONTROL_OK
            && child.slot == 2 && plan.process.slot == 9 && plan.process.generation == 1);
    micros_pm_control_reserve_commit_prevalidated(&context.kernel, &context.objects, &plan);
    REQUIRE(micros_pm_spawn_reserve_kernel(table, child, plan.transaction) == MICROS_PM_MODEL_OK
            && micros_pm_spawn_rollback_begin(table, child, MICROS_PM_SPAWN_KERNEL_PROCESS_RESERVED,
                102, false, &action) == MICROS_PM_MODEL_OK
            && action.resource == MICROS_PM_ROLLBACK_KERNEL_PROCESS
            && micros_pm_control_abort_preflight(&context.kernel, &context.objects, action.token, &abort)
                == MICROS_PM_CONTROL_OK);
    micros_pm_control_abort_commit_prevalidated(&context.kernel, &context.objects, &abort);
    result = micros_pm_spawn_rollback_ack(table, child, action.expected_stage, action.resource,
                                          action.token, action.secondary_token, action.endpoint, &action);
    REQUIRE(report(table, "rollback-both-histories", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(action.complete && table->allocation_origin == 3 && table->last_pid == 3
            && context.kernel.reservation_origin == 10 && context.kernel.active_transaction == 0
            && context.objects.processes[9].slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
            && context.objects.processes[9].generation == 1
            && micros_pm_control_state_validate_objects(&context.kernel, &context.objects) == MICROS_PM_CONTROL_OK);
    return true;
}

static bool cursor_and_dense_children_cases(void)
{
    struct micros_pm_table *table = &context.table;
    struct micros_pm_process_handle init, parent, child;
    struct micros_pm_exit_effects effects;
    uint64_t pid;
    uint32_t released;
    int result;

    REQUIRE(pm_test_initialize_running_init(table, &init));
    table->allocation_origin = 63;
    table->records[63].state = MICROS_PM_PROCESS_QUARANTINED;
    table->records[63].generation = UINT32_MAX;
    table->records[1].state = MICROS_PM_PROCESS_QUARANTINED;
    table->records[1].generation = UINT32_MAX;
    REQUIRE(begin(table));
    result = micros_pm_begin_spawn(table, init, 101, &child, &pid);
    REQUIRE(report(table, "cursor-wrap", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(child.slot == 2 && child.generation == 1 && table->allocation_origin == 3
            && pm_test_rollback_spawn(table, child, MICROS_PM_SPAWN_PM_RECORD_RESERVED, 101, false, &released)
            && table->allocation_origin == 3);

    REQUIRE(pm_test_initialize_running_init(table, &init)
            && pm_test_spawn_running_child(table, init, UINT32_C(0x1001), &parent, &pid));
    for (uint16_t index = 2; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        REQUIRE(pm_test_spawn_running_child(table, parent, UINT32_C(0x1000) + index, &child, &pid));
    }
    REQUIRE(begin(table));
    result = micros_pm_exit_begin(table, parent, 701, MICROS_PM_EXIT_NORMAL, 9, &effects);
    REQUIRE(report(table, "exit-dense-reparent", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(effects.reparented_count == 62);
    for (uint16_t index = 2; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        REQUIRE(pm_test_handles_equal(table->records[index].parent, init));
    }
    return true;
}

static bool wait_selector_cases(void)
{
    struct micros_pm_table *table = &context.table;
    struct micros_pm_process_handle init, older, child;
    struct micros_pm_wait_outcomes outcomes;
    struct micros_pm_wait_outcome wait;
    uint64_t pid;
    uint32_t released;
    int result;

    REQUIRE(pm_test_initialize_wrapped_children(table, &init, &older, &child, false)
            && pm_test_complete_exit(table, child, 801, 22, &outcomes) && outcomes.count == 0);
    REQUIRE(begin(table));
    result = micros_pm_wait_begin(table, init, 0, 0, 901, &wait);
    REQUIRE(report(table, "wait-early", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(wait.action == MICROS_PM_WAIT_ACTION_REPLY && wait.child_pid == 65 && wait.child.slot == 1
            && micros_pm_wait_reply_complete(table, init, 901, true) == MICROS_PM_MODEL_OK);

    REQUIRE(pm_test_initialize_running_init(table, &init));
    for (uint16_t slot = 1; slot < MICROS_PM_PROCESS_CAPACITY - 1; ++slot) {
        uint64_t reply = 700 + slot;

        REQUIRE(micros_pm_begin_spawn(table, init, reply, &child, &pid) == MICROS_PM_MODEL_OK
                && child.slot == slot && pid == (uint64_t)slot + 1
                && pm_test_rollback_spawn(table, child, MICROS_PM_SPAWN_PM_RECORD_RESERVED,
                                          reply, false, &released) && released == 0);
    }
    REQUIRE(pm_test_spawn_running_child(table, init, UINT32_C(0x1032), &child, &pid)
            && child.slot == 63 && pid == 64
            && pm_test_complete_exit(table, child, 802, 33, &outcomes) && outcomes.count == 0);
    REQUIRE(begin(table));
    result = micros_pm_wait_begin(table, init, 0, 0, 902, &wait);
    REQUIRE(report(table, "wait-last", result, MICROS_PM_MODEL_OK, true));
    REQUIRE(wait.action == MICROS_PM_WAIT_ACTION_REPLY && wait.child.slot == 63 && wait.child_pid == 64);
    return true;
}

static uint64_t execution_identity_digest(const struct pm_control_execution_test_context *fixture)
{
    const struct micros_pm_control_state *state = &fixture->control;
    const struct micros_process *child = &fixture->objects.processes[fixture->child.slot];
    const struct micros_vm_kernel_mapping_record *mapping = &fixture->vm.mappings[fixture->child.slot];
    const uint64_t values[] = {
        state->last_transaction, state->active_transaction, state->reservation_origin,
        state->reserved_process.slot, state->reserved_process.generation,
        state->last_prepared_token, state->prepared.token, state->prepared.reservation_token,
        state->prepared.load_token, state->prepared.mapping_generation,
        state->prepared.process.slot, state->prepared.process.generation,
        state->prepared.thread.slot, state->prepared.thread.generation,
        state->prepared.hart.slot, state->prepared.hart.generation, state->prepared.endpoint,
        state->prepared.initial_sstatus, state->last_exit_token, state->exit.phase, state->exit.token,
        state->exit.load_token, state->exit.mapping_generation,
        state->exit.process.slot, state->exit.process.generation,
        state->exit.thread.slot, state->exit.thread.generation, state->exit.endpoint,
        fixture->objects.live_process_count, fixture->objects.live_thread_count,
        child->slot_state, child->generation, child->live_thread_count,
        child->sole_thread.slot, child->sole_thread.generation, child->address_space_root,
        child->primary_endpoint, child->privilege_profile, child->endpoint_lifecycle_consumed,
        fixture->vm.load.phase, fixture->vm.load.load_token, fixture->vm.load.process_reservation_token,
        mapping->phase, mapping->root_physical_address, mapping->entry_count,
        mapping->mapping_generation, mapping->load_token, mapping->exit_token,
        fixture->ownership.owned_frame_count, fixture->ownership.process_frames[fixture->child.slot].head,
        fixture->ownership.process_frames[fixture->child.slot].count,
    };

    return digest(UINT64_C(14695981039346656037), values, sizeof(values));
}

static bool begin_execution(const struct pm_control_execution_test_context *fixture)
{
    context.before_execution = *fixture;
    context.before_grants = context.grants;
    return start_capture();
}

static bool report_execution(
    const struct pm_control_execution_test_context *fixture, const char *name, int result, int expected
)
{
    REQUIRE(finish_capture());
    REQUIRE(result == expected && memcmp(&context.before_execution, fixture, sizeof(*fixture)) == 0
            && memcmp(&context.before_grants, &context.grants, sizeof(context.grants)) == 0);
    REQUIRE(micros_pm_control_runtime_validate_reservation(
                &fixture->control, &fixture->objects, &fixture->ownership, &fixture->vm)
                == MICROS_PM_CONTROL_OK
            && micros_endpoint_registry_validate_objects(&fixture->endpoints, &fixture->objects)
                == MICROS_ENDPOINT_OK);
    /* Read-only captures preserve every byte locally; cross-product identities exclude native addresses. */
    return emit_capture(name, result, true, execution_identity_digest(&context.before_execution),
                        execution_identity_digest(fixture));
}

static bool kernel_prepare_cases(
    struct pm_control_execution_test_context *fixture, struct micros_pm_control_prepare_plan *prepare
)
{
    const struct micros_user_context initial = {
        .sp = MICROS_APPLICATION_STACK_TOP - 16, .sepc = MICROS_APPLICATION_ENTRY,
    };
    int result;

    REQUIRE(pm_control_execution_test_initialize_fixture(fixture)
            && micros_grant_registry_initialize(&context.grants) == MICROS_GRANT_OK);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_runtime_reserve_preflight(&fixture->control, &fixture->vm);
    REQUIRE(report_execution(fixture, "kernel-runtime-reserve-busy", result, MICROS_PM_CONTROL_ERROR_STATE));
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_runtime_abort_preflight(&fixture->control, &fixture->vm);
    REQUIRE(report_execution(fixture, "kernel-runtime-abort-busy", result, MICROS_PM_CONTROL_ERROR_STATE));
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_prepare_preflight(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm,
        fixture->reservation_token, fixture->load_token, fixture->mapping_generation, prepare);
    REQUIRE(report_execution(fixture, "kernel-prepare-plan", result, MICROS_PM_CONTROL_OK));
    const struct micros_pm_prepared_result expected = {
        .version = MICROS_PM_PREPARED_VERSION, .size = MICROS_PM_PREPARED_SIZE,
        .prepared_token = 1, .endpoint = pm_control_execution_test_process_endpoint(fixture->child),
    };
    REQUIRE(prepare->process.slot == fixture->child.slot && prepare->process.generation == fixture->child.generation
            && prepare->thread.slot == 1 && prepare->thread.generation == 1
            && prepare->reservation_token == fixture->reservation_token
            && prepare->load_token == fixture->load_token && prepare->mapping_generation == fixture->mapping_generation
            && prepare->prepared_token == 1 && prepare->endpoint == expected.endpoint && prepare->reserved == 0
            && memcmp(&prepare->initial_context, &initial, sizeof(initial)) == 0
            && memcmp(&prepare->result, &expected, sizeof(expected)) == 0);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_runtime_validate_reservation(
        &fixture->control, &fixture->objects, &fixture->ownership, &fixture->vm);
    REQUIRE(micros_endpoint_registry_validate_objects(&fixture->endpoints, &fixture->objects) == MICROS_ENDPOINT_OK
            && micros_grant_registry_validate(&context.grants, &fixture->endpoints, &fixture->objects)
                == MICROS_GRANT_OK);
    REQUIRE(report_execution(fixture, "kernel-diagnostic", result, MICROS_PM_CONTROL_OK));
    return true;
}

static bool kernel_prepared_cases(
    struct pm_control_execution_test_context *fixture, const struct micros_pm_control_prepare_plan *prepare
)
{
    struct micros_pm_control_execution_binding binding = pm_control_execution_test_binding(fixture, prepare);
    struct micros_pm_control_abort_prepared_plan abort;
    struct micros_pm_control_activate_plan activate;
    int result;

    micros_pm_control_prepare_commit_prevalidated(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm, prepare, &binding);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_abort_prepared_preflight(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm,
        fixture->reservation_token, fixture->load_token, fixture->mapping_generation, prepare->prepared_token, &abort);
    REQUIRE(report_execution(fixture, "kernel-abort-prepared-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(abort.process.slot == fixture->child.slot && abort.process.generation == fixture->child.generation
            && abort.thread.slot == prepare->thread.slot && abort.thread.generation == prepare->thread.generation
            && abort.endpoint == prepare->endpoint && !abort.quarantine_thread);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_activate_preflight(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm,
        fixture->reservation_token, fixture->load_token, fixture->mapping_generation, prepare->prepared_token, &activate);
    REQUIRE(report_execution(fixture, "kernel-activate-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(activate.process.slot == fixture->child.slot && activate.process.generation == fixture->child.generation
            && activate.thread.slot == prepare->thread.slot && activate.thread.generation == prepare->thread.generation
            && activate.hart.slot == fixture->hart.slot && activate.hart.generation == fixture->hart.generation
            && activate.endpoint == prepare->endpoint);
    micros_pm_control_activate_commit_prevalidated(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm, &activate);
    REQUIRE(micros_vm_load_commit_preflight(&fixture->vm, fixture->load_token, fixture->mapping_generation)
            == MICROS_VM_HANDOFF_OK);
    micros_vm_load_commit_commit_prevalidated(&fixture->vm);
    REQUIRE(pm_control_execution_test_block_child_in_exit_call(fixture, prepare->thread));
    return true;
}

static bool kernel_release_mapping(struct pm_control_execution_test_context *fixture)
{
    struct micros_vm_exit_release_action action;
    struct micros_frame_vm_process_release_plan release;
    uint64_t frames[MICROS_APPLICATION_RESIDENT_PAGE_MAX];

    REQUIRE(micros_vm_exit_release_preflight(
        &fixture->vm, fixture->control.exit.token, fixture->load_token, fixture->mapping_generation, &action)
        == MICROS_VM_HANDOFF_OK);
    for (size_t index = 0; index < action.entry_count; ++index) {
        frames[index] = action.entries[index].physical_address;
    }
    REQUIRE(micros_frame_ownership_vm_release_process_preflight(
        &fixture->ownership, fixture->child, frames, action.entry_count, action.table_frames, &release)
        == MICROS_FRAME_OWNERSHIP_OK);
    fixture->objects.processes[fixture->child.slot].address_space_root = 0;
    micros_frame_ownership_vm_release_process_commit_prevalidated(&fixture->ownership, &release);
    micros_vm_exit_release_commit_prevalidated(&fixture->vm, fixture->child);
    return true;
}

static bool kernel_exit_cases(struct pm_control_execution_test_context *fixture)
{
    struct micros_pm_control_exit_begin_plan begin_plan;
    struct micros_pm_control_exit_detach_plan detach;
    struct micros_pm_control_release_exited_plan release;
    struct micros_grant_cancel_plan grants = {0};
    uint32_t endpoint = pm_control_execution_test_process_endpoint(fixture->child);
    struct micros_frame_owner owner = fixture->ownership.owners[0];
    int result;

    ++fixture->ownership.owners[0].generation;
    REQUIRE(micros_pm_control_runtime_validate_active_mapping(
        &fixture->objects, &fixture->ownership, &fixture->vm, fixture->child
    ) == MICROS_PM_CONTROL_ERROR_INVARIANT);
    fixture->ownership.owners[0] = owner;
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_exit_begin_preflight(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm, endpoint, &begin_plan);
    if (result == MICROS_PM_CONTROL_OK) {
        result = micros_pm_control_runtime_validate_active_mapping(
            &fixture->objects, &fixture->ownership, &fixture->vm, begin_plan.process);
    }
    REQUIRE(report_execution(fixture, "kernel-exit-begin-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(begin_plan.process.slot == fixture->child.slot && begin_plan.process.generation == fixture->child.generation
            && begin_plan.thread.slot == 1 && begin_plan.thread.generation == 1
            && begin_plan.exit_token == 1 && begin_plan.endpoint == endpoint
            && begin_plan.load_token == fixture->load_token && begin_plan.mapping_generation == fixture->mapping_generation
            && begin_plan.result.exit_token == 1 && begin_plan.result.version == MICROS_PM_EXIT_BEGIN_VERSION
            && begin_plan.result.size == MICROS_PM_EXIT_BEGIN_SIZE);
    micros_pm_control_exit_begin_commit_prevalidated(
        &fixture->control, &fixture->objects, &fixture->endpoints, &begin_plan);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_exit_detach_preflight(
        &fixture->control, &fixture->objects, &fixture->endpoints, &fixture->vm, begin_plan.exit_token, endpoint, &detach);
    REQUIRE(report_execution(fixture, "kernel-exit-detach-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(detach.process.slot == fixture->child.slot && detach.process.generation == fixture->child.generation
            && detach.thread.slot == begin_plan.thread.slot && detach.thread.generation == begin_plan.thread.generation
            && detach.endpoint == endpoint && detach.exit_token == begin_plan.exit_token
            && detach.load_token == fixture->load_token && detach.mapping_generation == fixture->mapping_generation
            && !detach.quarantine_thread);
    REQUIRE(micros_grant_prepare_endpoint_cancel(
                &context.grants, &fixture->endpoints, &fixture->objects, endpoint, &grants) == MICROS_GRANT_OK
            && micros_ipc_endpoint_close(&fixture->endpoints, &fixture->objects, endpoint) == MICROS_IPC_OK
            && micros_grant_commit_endpoint_cancel(&context.grants, &grants) == MICROS_GRANT_OK);
    micros_pm_control_exit_detach_commit_prevalidated(&fixture->control, &fixture->objects, &fixture->vm, &detach);
    REQUIRE(kernel_release_mapping(fixture) && begin_execution(fixture));
    result = micros_pm_control_release_exited_preflight(
        &fixture->control, &fixture->objects, &fixture->vm, begin_plan.exit_token, &release);
    REQUIRE(report_execution(fixture, "kernel-release-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(release.process.slot == fixture->child.slot && release.process.generation == fixture->child.generation
            && !release.quarantine_process);
    micros_pm_control_release_exited_commit_prevalidated(&fixture->control, &fixture->objects, &release);
    return true;
}

static bool kernel_abort_reserved_case(struct pm_control_execution_test_context *fixture)
{
    struct micros_pm_control_reserve_plan reserve;
    struct micros_pm_control_abort_plan abort;
    int result;

    REQUIRE(micros_pm_control_runtime_reserve_preflight(&fixture->control, &fixture->vm) == MICROS_PM_CONTROL_OK
            && micros_pm_control_reserve_preflight(&fixture->control, &fixture->objects, &reserve)
                == MICROS_PM_CONTROL_OK);
    micros_pm_control_reserve_commit_prevalidated(&fixture->control, &fixture->objects, &reserve);
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_runtime_abort_preflight(&fixture->control, &fixture->vm);
    if (result == MICROS_PM_CONTROL_OK) {
        result = micros_pm_control_abort_preflight(&fixture->control, &fixture->objects, reserve.transaction, &abort);
    }
    REQUIRE(report_execution(fixture, "kernel-abort-reserved-plan", result, MICROS_PM_CONTROL_OK));
    REQUIRE(abort.process.slot == 4 && abort.process.generation == 1 && abort.transaction == 2 && !abort.quarantine);
    micros_pm_control_abort_commit_prevalidated(&fixture->control, &fixture->objects, &abort);
    return true;
}

static bool kernel_boundary_cases(struct pm_control_execution_test_context *fixture)
{
    struct micros_bootstrap_control_state bootstrap = {0};
    const struct micros_syscall_context caller = {
        .objects = &fixture->objects, .process = fixture->pm_process, .current = fixture->pm_thread,
    };
    struct pm_control_output_translation_fixture translation;
    struct micros_pm_control_output_plan output;
    int result;

    bootstrap.entry_count = 1;
    bootstrap.plan.pm_service_id = 3;
    bootstrap.binding_slots[3] = 1;
    bootstrap.bindings[0] = (struct micros_bootstrap_binding){
        .service_id = 3, .process = fixture->pm_process, .thread = fixture->pm_thread,
        .endpoint = fixture->pm_endpoint,
    };
    bootstrap.manifest.entries[0] = (struct micros_bootstrap_manifest_entry){
        .service_id = 3, .process_slot = 2, .profile_id = MICROS_PRIVILEGE_PROFILE_PM,
        .role_flags = MICROS_BOOTSTRAP_ROLE_PM,
    };
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_syscall_authority_resolve(
        &fixture->control, &bootstrap, &fixture->endpoints, &fixture->objects, &caller);
    REQUIRE(report_execution(fixture, "kernel-authority", result, MICROS_PM_CONTROL_AUTHORITY_AUTHORIZED));

    pm_control_test_initialize_output_fixture(&translation);
    translation.chunk_count = 2;
    translation.chunk_sizes[0] = 8;
    translation.chunk_sizes[1] = 24;
    REQUIRE(begin_execution(fixture));
    result = micros_pm_control_output_prepare(
        translation.base, pm_control_test_fake_output_translate, &translation, &output);
    REQUIRE(report_execution(fixture, "kernel-output-plan", result, MICROS_PM_CONTROL_OUTPUT_OK));
    REQUIRE(output.chunk_count == 2 && translation.call_count == 2
            && output.chunks[0].physical_address == (uintptr_t)translation.chunks[0] && output.chunks[0].size == 8
            && output.chunks[1].physical_address == (uintptr_t)translation.chunks[1] && output.chunks[1].size == 24
            && pm_control_test_output_chunks_are(&translation, 0xa5));
    return true;
}

static bool kernel_empty_slot_case(struct pm_control_execution_test_context *fixture)
{
    struct micros_pm_control_reserve_plan reserve;
    struct micros_frame_owner owner;
    micros_grant_t token;
    uint16_t slot;
    bool empty;

    REQUIRE(micros_pm_control_reserve_preflight(&fixture->control, &fixture->objects, &reserve)
                == MICROS_PM_CONTROL_OK
            && reserve.process.slot == 5 && reserve.process.generation == 1);
    slot = reserve.process.slot;
    REQUIRE(begin_execution(fixture));
    REQUIRE(micros_grant_preflight_context(&context.grants, &fixture->endpoints, &fixture->objects) == MICROS_GRANT_OK
            && micros_frame_ownership_validate_metadata(&fixture->ownership) == MICROS_FRAME_OWNERSHIP_OK
            && micros_vm_handoff_validate_selected(&fixture->vm) == MICROS_VM_HANDOFF_OK);
    empty = micros_pm_control_runtime_slot_is_empty(
        &fixture->vm, &fixture->ownership, &fixture->endpoints, &context.grants, slot);
    REQUIRE(report_execution(fixture, "kernel-empty-slot",
                             empty ? MICROS_PM_CONTROL_OK : MICROS_PM_CONTROL_ERROR_INVARIANT, MICROS_PM_CONTROL_OK));
    REQUIRE(micros_grant_pack(0, 1, &token) == MICROS_GRANT_OK);
    for (unsigned mutation = 0; mutation < 6; ++mutation) {
        if (mutation == 0) {
            fixture->endpoints.endpoints[slot].value = UINT32_C(0x1000) | slot;
        } else if (mutation == 1) {
            fixture->vm.mappings[slot].load_token = 1;
        } else if (mutation == 2) {
            fixture->ownership.process_frames[slot].head = 1;
        } else if (mutation == 3) {
            fixture->ownership.process_frames[slot].count = 1;
        } else if (mutation == 4) {
            context.grants.participants[slot].endpoint = UINT32_C(0x2000) | slot;
        } else {
            context.grants.participants[slot].head = token;
        }
        context.before_execution = *fixture;
        context.before_grants = context.grants;
        REQUIRE(!micros_pm_control_runtime_slot_is_empty(
                    &fixture->vm, &fixture->ownership, &fixture->endpoints, &context.grants, slot)
                && memcmp(fixture, &context.before_execution, sizeof(*fixture)) == 0
                && memcmp(&context.grants, &context.before_grants, sizeof(context.grants)) == 0);
        fixture->endpoints.endpoints[slot].value = 0;
        fixture->vm.mappings[slot].load_token = 0;
        fixture->ownership.process_frames[slot] = (struct micros_process_frame_index){0};
        context.grants.participants[slot] =
            (struct micros_grant_endpoint_index){MICROS_ENDPOINT_NONE, MICROS_GRANT_NONE};
    }
    owner = fixture->ownership.owners[0];
    fixture->ownership.owners[0] =
        (struct micros_frame_owner){reserve.process.generation, slot, MICROS_FRAME_OWNER_VM_WIRED, 0};
    REQUIRE(micros_pm_control_runtime_slot_is_empty(
                &fixture->vm, &fixture->ownership, &fixture->endpoints, &context.grants, slot)
            && micros_frame_ownership_validate_active(&fixture->ownership) != MICROS_FRAME_OWNERSHIP_OK);
    fixture->ownership.owners[0] = owner;
    return true;
}

static bool kernel_execution_cases(void)
{
    struct pm_control_execution_test_context *fixture = pm_control_execution_test_context_get();
    struct micros_pm_control_prepare_plan prepare;

    return kernel_prepare_cases(fixture, &prepare) && kernel_prepared_cases(fixture, &prepare)
        && kernel_exit_cases(fixture) && kernel_abort_reserved_case(fixture) && kernel_boundary_cases(fixture)
        && kernel_empty_slot_case(fixture);
}

static bool movement_span(
    const char *name, void (*transfer)(void *, const void *, size_t, uint8_t),
    bool copy, size_t size, size_t destination_offset, size_t source_offset, uint8_t value
)
{
    uint8_t *destination = &context.movement_target[8 + destination_offset];
    const uint8_t *source = &context.movement_source[8 + source_offset];
    uint64_t before, after;
    bool preserved = true;

    REQUIRE(size + destination_offset + 16 <= sizeof(context.movement_target)
            && size + source_offset + 16 <= sizeof(context.movement_source));
    memset(context.movement_target, 0x5a, sizeof(context.movement_target));
    memset(context.movement_expected, 0x5a, sizeof(context.movement_expected));
    for (size_t index = 0; index < sizeof(context.movement_source); ++index) {
        context.movement_source[index] = (uint8_t)(13 * index + 7);
    }
    for (size_t index = 0; index < size; ++index) {
        context.movement_expected[8 + destination_offset + index] = copy ? source[index] : value;
    }
    before = digest(UINT64_C(14695981039346656037), context.movement_target, sizeof(context.movement_target));
    REQUIRE(start_capture());
    transfer(size == 0 ? NULL : destination, size == 0 ? NULL : source, size, value);
    REQUIRE(finish_capture());
    REQUIRE(memcmp(context.movement_target, context.movement_expected, sizeof(context.movement_target)) == 0);
    for (size_t index = 0; index < sizeof(context.movement_source); ++index) {
        REQUIRE(context.movement_source[index] == (uint8_t)(13 * index + 7));
        preserved = preserved && context.movement_target[index] == 0x5a;
    }
    REQUIRE(preserved == (size == 0));
    after = digest(UINT64_C(14695981039346656037), context.movement_target, sizeof(context.movement_target));
    return emit_capture(name, 0, preserved, before, after);
}

static bool movement_helper_cases(void)
{
    const struct {
        const char *name;
        void (*transfer)(void *, const void *, size_t, uint8_t);
        bool copy;
        uint8_t value;
    } helpers[] = {
        {"core-copy", pm04_test_core_copy, true, 0},
        {"core-clear", pm04_test_core_clear, false, 0},
        {"output-copy", pm04_test_output_copy, true, 0},
        {"runtime-clear", pm04_test_runtime_clear, false, 0},
        {"common-clear", pm04_test_common_clear, false, 0},
        {"service-clear", pm04_test_service_clear, false, 0},
        {"service-copy", pm04_test_service_copy, true, 0},
        {"service-fill", pm04_test_service_fill, false, 0x3c},
    };

    for (size_t index = 0; index < sizeof(helpers) / sizeof(helpers[0]); ++index) {
        for (unsigned word = 0; word < 2; ++word) {
            char name[64];

            int length = snprintf(name, sizeof(name), "move-%s-%s", helpers[index].name, word ? "word" : "zero");
            REQUIRE(length > 0 && (size_t)length < sizeof(name));
            REQUIRE(movement_span(name, helpers[index].transfer, helpers[index].copy,
                                  word ? 64 : 0, 0, 0, helpers[index].value));
        }
    }
    REQUIRE(sizeof(struct micros_pm_table) == 12976 && sizeof(struct micros_pm_control_state) == 216
            && sizeof(context.objects.threads[0].user_context) == 264);
    return movement_span("move-core-context", pm04_test_core_copy, true, 264, 0, 0, 0)
        && movement_span("move-core-state", pm04_test_core_clear, false, 216, 0, 0, 0)
        && movement_span("move-core-page", pm04_test_core_copy, true, 4096, 0, 0, 0)
        && movement_span("move-common-table", pm04_test_common_clear, false, 12976, 0, 0, 0)
        && movement_span("move-service-table", pm04_test_service_copy, true, 12976, 0, 0, 0)
        && movement_span("move-service-page", pm04_test_service_clear, false, 4096, 0, 0, 0)
        && movement_span("move-copy-prefix", pm04_test_core_copy, true, 63, 1, 1, 0)
        && movement_span("move-copy-tail", pm04_test_core_copy, true, 65, 0, 0, 0)
        && movement_span("move-copy-different", pm04_test_core_copy, true, 63, 1, 2, 0)
        && movement_span("move-fill-short", pm04_test_service_fill, false, 11, 1, 0, 0x3c)
        && movement_span("move-fill-threshold", pm04_test_service_fill, false, 12, 1, 0, 0x3c)
        && movement_span("move-fill-tail", pm04_test_service_fill, false, 14, 1, 0, 0x3c);
}

static size_t oversized_snapshot_request(const struct coordinator_spawn_fixture *fixture)
{
    uint8_t *bytes = context.movement_source;
    const size_t size = 266 + 8 * 256;

    memset(bytes, 0, sizeof(context.movement_source));
    memcpy(bytes, fixture->request, 266);
    spawn_fixture_write_word(&bytes[8], size);
    bytes[24] = 8;
    for (size_t index = 0; index < 8; ++index) {
        const size_t offset = 266 + index * 256;

        spawn_fixture_write_word(&bytes[32 + index * 8], offset | (UINT64_C(256) << 16));
        memset(&bytes[offset], 'a', 255);
        bytes[offset + 255] = 0;
    }
    return size;
}

static bool movement_snapshot_case(unsigned variant)
{
    struct coordinator_spawn_fixture *fixture = &context.coordinator;
    struct micros_pm_coordinator *coordinator = &fixture->coordinator;
    struct micros_pm_coordinator before_coordinator;
    struct micros_spawn_stack_layout layout, sentinel;
    enum micros_pm_result rejection = MICROS_PM_RESULT_IO;
    enum pm_coordinator_step step;
    const char *const names[] = {
        "move-snapshot-external", "move-snapshot-self", "move-snapshot-malformed", "move-snapshot-too-big",
    };
    const uint8_t *input;
    size_t size;
    uint64_t before, after;
    bool preserved;

    REQUIRE(variant < 4 && coordinator_spawn_fixture_initialize(fixture) && fixture->request_size == 271);
    input = fixture->request;
    size = fixture->request_size;
    memset(coordinator->request_bytes, 0xa5, sizeof(coordinator->request_bytes));
    if (variant == 1) {
        memcpy(coordinator->request_bytes, input, size);
        input = coordinator->request_bytes;
    } else if (variant == 2) {
        fixture->request[0] = 2;
    } else if (variant == 3) {
        size = oversized_snapshot_request(fixture);
        input = context.movement_source;
    }
    REQUIRE(((uintptr_t)input & 7) == 0 && ((uintptr_t)coordinator->request_bytes & 7) == 0);
    before_coordinator = *coordinator;
    context.before_table = fixture->table;
    memcpy(context.movement_expected, coordinator->request_bytes, sizeof(coordinator->request_bytes));
    if (variant < 2) {
        memcpy(context.movement_expected, input, size);
        memset(&context.movement_expected[size], 0, sizeof(coordinator->request_bytes) - size);
    }
    memset(&sentinel, 0xa5, sizeof(sentinel));
    layout = sentinel;
    before = digest(UINT64_C(14695981039346656037), coordinator->request_bytes, sizeof(coordinator->request_bytes));
    REQUIRE(start_capture());
    step = pm_coordinator_prepare_snapshot(coordinator, input, size, true, &layout, &rejection);
    REQUIRE(finish_capture());
    REQUIRE(memcmp(coordinator, &before_coordinator, offsetof(struct micros_pm_coordinator, request_bytes)) == 0
            && memcmp(&fixture->table, &context.before_table, sizeof(fixture->table)) == 0
            && memcmp(coordinator->request_bytes, context.movement_expected, sizeof(coordinator->request_bytes)) == 0);
    if (variant < 2) {
        REQUIRE(step == PM_COORDINATOR_ADVANCED && rejection == MICROS_PM_RESULT_IO
                && layout.frame_size == 117 && layout.occupied_size == 128 && layout.environment_offset == 24
                && layout.auxiliary_offset == 32 && layout.strings_offset == 112);
    } else {
        REQUIRE(step == PM_COORDINATOR_REJECTED
                && rejection == (variant == 2 ? MICROS_PM_RESULT_MALFORMED : MICROS_PM_RESULT_TOO_BIG)
                && memcmp(&layout, &sentinel, sizeof(layout)) == 0);
    }
    preserved = memcmp(coordinator, &before_coordinator, sizeof(*coordinator)) == 0;
    REQUIRE(preserved == (variant >= 2));
    after = digest(UINT64_C(14695981039346656037), coordinator->request_bytes, sizeof(coordinator->request_bytes));
    return emit_capture(names[variant], 0, preserved, before, after);
}

static bool movement_output_case(void)
{
    struct pm_control_output_translation_fixture translation;
    struct micros_pm_control_output_plan plan, before_plan;
    const struct micros_pm_reservation_result result = {
        .version = MICROS_PM_RESERVATION_VERSION, .size = MICROS_PM_RESERVATION_SIZE, .transaction = 4711,
    };
    uint8_t expected[3][sizeof(result)];
    uint64_t before, after;

    pm_control_test_initialize_output_fixture(&translation);
    translation.chunk_count = 2;
    translation.chunk_sizes[0] = 8;
    translation.chunk_sizes[1] = 24;
    REQUIRE(micros_pm_control_output_prepare(
        translation.base, pm_control_test_fake_output_translate, &translation, &plan
    ) == MICROS_PM_CONTROL_OUTPUT_OK && translation.call_count == 2
            && ((uintptr_t)translation.chunks[0] & 7) == 0 && ((uintptr_t)&result & 7) == 0);
    before_plan = plan;
    memset(expected, 0xa5, sizeof(expected));
    memcpy(expected[0], &result, 8);
    memcpy(expected[1], (const uint8_t *)&result + 8, 24);
    before = digest(UINT64_C(14695981039346656037), translation.chunks, sizeof(translation.chunks));
    REQUIRE(start_capture());
    micros_pm_control_output_commit_prevalidated(&plan, &result);
    REQUIRE(finish_capture());
    REQUIRE(translation.call_count == 2 && memcmp(&plan, &before_plan, sizeof(plan)) == 0
            && memcmp(translation.chunks, expected, sizeof(expected)) == 0);
    after = digest(UINT64_C(14695981039346656037), translation.chunks, sizeof(translation.chunks));
    return emit_capture("move-output-chunks", 0, false, before, after);
}

static bool movement_cases(void)
{
    REQUIRE(movement_helper_cases());
    for (unsigned variant = 0; variant < 4; ++variant) {
        REQUIRE(movement_snapshot_case(variant));
    }
    return movement_output_case();
}

int main(int argc, char **argv)
{
#if defined(MICROS_SELECTED_PM_LAUNCHER)
    if (argc == 2) {
        const char *launcher = getenv("__PYVENV_LAUNCHER__");
        char *const arguments[] = {
            MICROS_SELECTED_PM_PYTHON, "-E", "-S", "-B", MICROS_SELECTED_PM_DRIVER,
            "--executable", argv[1], "--executable", argv[0], NULL,
        };

        if (launcher != NULL && launcher[0] != '\0') {
            fputs("__PYVENV_LAUNCHER__ is unsupported\n", stderr);
            return 2;
        }
        if (chdir(MICROS_SELECTED_PM_ROOT) != 0) {
            return 2;
        }
        execv(MICROS_SELECTED_PM_PYTHON, arguments);
        perror("PM01 launcher");
        return 2;
    }
#endif
    if (argc != 3 || strcmp(argv[1], "--run") != 0
#if defined(MICROS_TEST_WORK_COUNTS)
        || strcmp(argv[2], "work") != 0
#else
        || strcmp(argv[2], "ordinary") != 0
#endif
    ) {
        return 2;
    }
    if (!lookup_cases() || !lifecycle_cases() || !coordinator_cases() || !service_cases()
        || !kernel_cases() || !asymmetric_history_cases() || !cursor_and_dense_children_cases()
        || !wait_selector_cases() || !kernel_execution_cases() || !movement_cases()) {
        return 1;
    }
    printf("MICROS_PM01_NATIVE_PASS cases=%zu\n", context.cases);
    return 0;
}
