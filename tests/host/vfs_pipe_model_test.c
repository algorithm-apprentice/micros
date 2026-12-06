#include "tests/host/vfs_core_test_fixture.h"
#include "tests/host/vfs_test_suites.h"

#include <stdio.h>
#include <string.h>

/* Two processes share one pipe. One request unit is half a buffer; at most
 * two writes are issued. Compare every reachable state's outgoing transitions
 * by replaying a representative trace against production and a stream model.
 */
enum {
    PROCESS_COUNT = 2,
    TEST_UNIT = MICROS_VFS_PIPE_BUF / 2,
    READ_FD = 3,
    WRITE_FD = 4,
    MAX_DEPTH = 32,
    PROCESS_STATES = 17, /* Exited, or four end masks times four I/O states. */
};

enum operation {
    READ,
    WRITE_ONE,
    WRITE_TWO,
    CLOSE_READ,
    CLOSE_WRITE,
    EXIT,
};

struct step {
    unsigned process;
    enum operation operation;
};

struct process {
    bool read_end;
    bool write_end;
    bool live;
    unsigned waiting; /* One-based step index. */
};

struct model {
    struct process processes[PROCESS_COUNT];
    uint8_t bytes[2];
    bool head_wrapped;
    unsigned buffered;
    unsigned writes;
};

struct expected_reply {
    enum micros_vfs_result result;
    unsigned units;
    uint8_t byte;
};

static struct vfs_core_test_context fixture;
static const micros_endpoint_t second_endpoint = UINT32_C(0x2008);
static struct step trace[MAX_DEPTH];
/* Process states, writes used, unit positions at head, queue order, unread bytes. */
static bool visited[PROCESS_STATES][PROCESS_STATES][3][2][2][7];

static bool fail(unsigned length, const char *reason)
{
    static const char *const names[] = {"read", "write-one", "write-two", "close-read", "close-write", "exit"};

    fprintf(stderr, "pipe model: %s; trace:", reason);
    for (unsigned i = 0; i < length; ++i) {
        fprintf(stderr, " %u:%s", trace[i].process, names[trace[i].operation]);
    }
    fputc('\n', stderr);
    return false;
}

static bool model_transfer(struct model *model, unsigned index, struct expected_reply *reply)
{
    const struct step *step = &trace[index];
    bool read = step->operation == READ;
    bool peer = read ? model->processes[0].write_end || model->processes[1].write_end
                     : model->processes[0].read_end || model->processes[1].read_end;

    *reply = (struct expected_reply){.result = MICROS_VFS_RESULT_OK};
    if (read) {
        if (model->buffered == 0) {
            return !peer;
        }
        reply->units = 1;
        reply->byte = model->bytes[0];
        model->bytes[0] = model->bytes[1];
        --model->buffered;
        model->head_wrapped = !model->head_wrapped;
        return true;
    }
    if (!peer) {
        reply->result = MICROS_VFS_RESULT_BROKEN_PIPE;
        return true;
    }
    unsigned units = step->operation == WRITE_ONE ? 1 : 2;

    if (units > 2 - model->buffered) {
        return false;
    }
    reply->units = units;
    for (unsigned i = 0; i < units; ++i) {
        model->bytes[model->buffered++] = (uint8_t)(step->process + 1);
    }
    return true;
}

static bool result_matches(
    const struct micros_vfs_result_action *action, struct expected_reply reply,
    unsigned index, micros_grant_t grant
)
{
    if (!action->active || action->reply_token != index + 1 || action->result != reply.result
        || action->transferred_count != reply.units * TEST_UNIT || action->position != 0) {
        return false;
    }
    if (trace[index].operation == READ && reply.units != 0) {
        const uint8_t *bytes = vfs_test_fixture_application_bytes(&fixture.fixture, grant);

        if (bytes == NULL) {
            return false;
        }
        for (unsigned i = 0; i < TEST_UNIT; ++i) {
            if (bytes[i] != reply.byte) {
                return false;
            }
        }
    }
    return true;
}

static bool start(void)
{
    struct micros_vfs_request request;
    struct micros_vfs_result_action action;
    enum micros_vfs_trusted_result trusted;

    if (!vfs_core_test_initialize_full(&fixture)) {
        return false;
    }
    request = vfs_core_test_request(&fixture, MICROS_VFS_MESSAGE_PIPE);
    if (micros_vfs_handle_request(&fixture.state, &request, &fixture.fixture.io, &action) != MICROS_VFS_CORE_OK
        || !action.active || action.result != MICROS_VFS_RESULT_OK || action.descriptor != READ_FD
        || action.mode != WRITE_FD
        || micros_vfs_attach_console(&fixture.state, second_endpoint, 0, &trusted) != MICROS_VFS_CORE_OK
        || trusted != MICROS_VFS_TRUSTED_OK) {
        return false;
    }
    for (uint32_t fd = READ_FD; fd <= WRITE_FD; ++fd) {
        if (micros_vfs_share_descriptor(&fixture.state, fixture.application_endpoint, fd,
                second_endpoint, fd, &trusted) != MICROS_VFS_CORE_OK || trusted != MICROS_VFS_TRUSTED_OK) {
            return false;
        }
    }
    fixture.snapshot = fixture.state;
    return true;
}

static bool replay(unsigned length, struct model *model)
{
    micros_grant_t grants[MAX_DEPTH] = {0};
    uint8_t bytes[MICROS_VFS_PIPE_BUF];

    fixture.state = fixture.snapshot;
    memset(fixture.fixture.application_grants, 0, sizeof(fixture.fixture.application_grants));
    *model = (struct model){.processes = {{true, true, true, 0}, {true, true, true, 0}}};
    for (unsigned i = 0; i < length; ++i) {
        const struct step *step = &trace[i];
        unsigned peer = step->process ^ 1U;
        struct process *process = &model->processes[step->process];
        micros_endpoint_t endpoint = step->process == 0 ? fixture.application_endpoint : second_endpoint;
        struct expected_reply reply = {.result = MICROS_VFS_RESULT_OK};

        fixture.fixture.async_reply_count = 0;
        if (step->operation == EXIT) {
            struct micros_vfs_control_request request = vfs_core_test_exit_request(&fixture, endpoint);
            struct micros_vfs_control_result_action action;

            if (micros_vfs_handle_control(&fixture.state, &request, &fixture.fixture.io, &action)
                    != MICROS_VFS_CORE_OK || !action.active || action.result != MICROS_VFS_CONTROL_RESULT_OK) {
                return fail(i + 1, "exit failed");
            }
            *process = (struct process){0};
        } else {
            struct micros_vfs_request request = vfs_core_test_request(&fixture, MICROS_VFS_MESSAGE_CLOSE);
            struct micros_vfs_result_action action;
            bool complete = true;

            request.source = endpoint;
            request.reply_token = i + 1;
            if (step->operation == CLOSE_READ || step->operation == CLOSE_WRITE) {
                request.descriptor = step->operation == CLOSE_READ ? READ_FD : WRITE_FD;
                if (step->operation == CLOSE_READ) {
                    process->read_end = false;
                } else {
                    process->write_end = false;
                }
            } else {
                bool read = step->operation == READ;
                unsigned waiting = model->processes[peer].waiting;

                request.type = read ? MICROS_VFS_MESSAGE_READ : MICROS_VFS_MESSAGE_WRITE;
                request.descriptor = read ? READ_FD : WRITE_FD;
                request.count = (step->operation == WRITE_TWO ? 2 : 1) * TEST_UNIT;
                memset(bytes, (int)(step->process + 1), request.count);
                request.grant = grants[i] = vfs_test_fixture_add_application_grant(&fixture.fixture,
                    endpoint, read ? MICROS_GRANT_PERMISSION_WRITE : MICROS_GRANT_PERMISSION_READ,
                    read ? NULL : bytes, request.count);
                model->writes += read ? 0 : 1;
                /* A new writer cannot overtake an older blocked writer. */
                complete = !(waiting != 0 && !read && trace[waiting - 1].operation != READ)
                    && model_transfer(model, i, &reply);
                process->waiting = complete ? 0 : i + 1;
            }
            if (micros_vfs_handle_request(&fixture.state, &request, &fixture.fixture.io, &action)
                    != MICROS_VFS_CORE_OK || action.active != complete
                || (complete && !result_matches(&action, reply, i, grants[i]))) {
                return fail(i + 1, "immediate result differs");
            }
        }
        unsigned waiting = model->processes[peer].waiting;
        bool wake = waiting != 0 && model_transfer(model, waiting - 1, &reply);

        if (fixture.fixture.async_reply_count != (wake ? 1U : 0U)
            || (wake && !result_matches(&fixture.fixture.async_replies[0], reply, waiting - 1, grants[waiting - 1]))) {
            return fail(i + 1, "deferred result differs");
        }
        if (wake) {
            model->processes[peer].waiting = 0;
        }
        if (micros_vfs_state_validate(&fixture.state) != MICROS_VFS_CORE_OK) {
            return fail(i + 1, "core state invariant failed");
        }
    }
    return true;
}

static unsigned process_state(const struct process *process)
{
    if (!process->live) {
        return 0;
    }
    unsigned ends = (process->read_end ? 1U : 0U) + (process->write_end ? 2U : 0U);
    unsigned waiting = process->waiting == 0 ? 0 : 1U + trace[process->waiting - 1].operation;

    return 1 + 4 * ends + waiting;
}

static bool explore(unsigned depth)
{
    struct model model;

    if (!replay(depth, &model)) {
        return false;
    }
    unsigned unread = 0;
    if (model.buffered == 1) {
        unread = model.bytes[0];
    } else if (model.buffered == 2) {
        unread = 3 + 2 * (model.bytes[0] - 1) + (model.bytes[1] - 1);
    }
    bool second_first = model.processes[0].waiting != 0 && model.processes[1].waiting != 0
        && model.processes[1].waiting < model.processes[0].waiting;
    bool *seen = &visited[process_state(&model.processes[0])][process_state(&model.processes[1])]
                         [model.writes][model.head_wrapped][second_first][unread];
    if (*seen) {
        return true;
    }
    if (depth == MAX_DEPTH) {
        return fail(depth, "trace capacity exhausted");
    }
    *seen = true;
    for (unsigned i = 0; i < PROCESS_COUNT; ++i) {
        const struct process *process = &model.processes[i];

        if (!process->live) {
            continue;
        }
        for (enum operation op = READ; op <= EXIT; ++op) {
            if ((process->waiting != 0 && op != EXIT)
                || ((op == READ || op == CLOSE_READ) && !process->read_end)
                || ((op == WRITE_ONE || op == WRITE_TWO) && (!process->write_end || model.writes == 2))
                || (op == CLOSE_WRITE && !process->write_end)) {
                continue;
            }
            trace[depth] = (struct step){.process = i, .operation = op};
            if (!explore(depth + 1)) {
                return false;
            }
        }
    }
    return true;
}

bool vfs_pipe_model_run(void)
{
    return start() ? explore(0) : fail(0, "setup failed");
}
