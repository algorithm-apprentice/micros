#include "tests/host/pm_test_internal.h"
#include "tests/host/pm_control_test_internal.h"
#include "tests/host/pm_coordinator_spawn_fixture.h"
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

static bool begin(struct micros_pm_table *table)
{
    if (table != NULL) {
        context.before_table = *table;
    } else {
        context.before_kernel = context.kernel;
        context.before_objects = context.objects;
    }
#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_begin(
        UINT64_C(0x504d30314e000001), context.cases + 1,
        (UINT32_C(1) << MICROS_WORK_OWNER_PM_SERVICE)
            | (UINT32_C(1) << MICROS_WORK_OWNER_KERNEL_PM)
            | (UINT32_C(1) << MICROS_WORK_OWNER_LIB_SPAWN)
    ) == MICROS_TEST_WORK_OK);
#endif
    return true;
}

static bool report(
    struct micros_pm_table *table, const char *name, int result, int expected, bool full_valid
)
{
    uint64_t before = UINT64_C(14695981039346656037);
    uint64_t after = before;
    bool preserved;

#if defined(MICROS_TEST_WORK_COUNTS)
    REQUIRE(micros_test_work_finish(&context.snapshot) == MICROS_TEST_WORK_OK);
#endif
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
        || !wait_selector_cases()) {
        return 1;
    }
    printf("MICROS_PM01_NATIVE_PASS cases=%zu\n", context.cases);
    return 0;
}
