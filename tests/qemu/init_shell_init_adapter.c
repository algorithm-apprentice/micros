#include "user/init/init_internal.h"

#include "micros/application_runtime.h"
#include "micros/runtime.h"
#include "tests/qemu/init_shell_protocol.h"

static uint32_t init_shell_read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24;
}

static void init_shell_write_u32(
    uint8_t *bytes,
    uint32_t value
)
{
    size_t index;

    for (index = 0; index < 4; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static bool init_shell_bytes_zero(
    const uint8_t *bytes,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

void micros_init_checkpoint_baseline(
    struct micros_application_client *client
)
{
    enum micros_vfs_result result;

    micros_init_shell_report(
        MICROS_INIT_SHELL_REPORT_BASELINE,
        micros_application_pid
    );
    if (
        micros_application_write_all(
            client,
            1,
            (const uint8_t *)MICROS_INIT_SHELL_READY,
            sizeof(MICROS_INIT_SHELL_READY) - 1,
            &result
        ) != MICROS_APPLICATION_CLIENT_OK
        || result != MICROS_VFS_RESULT_OK
    ) {
        micros_init_shell_report(
            MICROS_INIT_SHELL_REPORT_FAILURE,
            1
        );
        __builtin_trap();
    }
}

void micros_init_checkpoint_reaped(
    struct micros_application_client *client
)
{
    struct micros_ipc_message message = {0};

    (void)client;
    message.type = MICROS_INIT_SHELL_VFS_DRAIN_TYPE;
    init_shell_write_u32(
        &message.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    if (
        micros_runtime_call(
            micros_application_vfs_endpoint,
            &message
        ) != MICROS_SYSCALL_ABI_OK
        || message.source != micros_application_vfs_endpoint
        || message.type != MICROS_VFS_MESSAGE_RESULT
        || message.reply_token != 0
        || init_shell_read_u32(&message.payload[0])
            != MICROS_VFS_PROTOCOL_VERSION
        || init_shell_read_u32(&message.payload[4])
            != MICROS_INIT_SHELL_VFS_DRAIN_TYPE
        || (int32_t)init_shell_read_u32(&message.payload[8])
            != MICROS_VFS_RESULT_OK
        || !init_shell_bytes_zero(&message.payload[12], 36)
    ) {
        micros_init_shell_report(
            MICROS_INIT_SHELL_REPORT_FAILURE,
            2
        );
        __builtin_trap();
    }
    micros_init_shell_report(
        MICROS_INIT_SHELL_REPORT_FINAL,
        micros_application_pid
    );
    __builtin_trap();
}
