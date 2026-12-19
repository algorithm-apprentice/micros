#include "micros/ipc_abi.h"

#include <stdbool.h>
#include <stdint.h>

bool ipc_abi_test_run(void);

bool ipc_abi_test_run(void)
{
    static const struct {
        enum micros_ipc_error error;
        int64_t result;
    } mappings[] = {
        {IPC_OK, IPC_ABI_OK},
        {IPC_ERROR_ARGUMENT, IPC_ABI_ARGUMENT},
        {IPC_ERROR_DEAD_ENDPOINT, IPC_ABI_DEAD_ENDPOINT},
        {IPC_ERROR_UNAUTHORIZED, IPC_ABI_UNAUTHORIZED},
        {IPC_ERROR_STATE, IPC_ABI_STATE},
        {IPC_ERROR_DEADLOCK, IPC_ABI_DEADLOCK},
        {IPC_ERROR_MESSAGE_FAULT, IPC_ABI_MESSAGE_FAULT},
        {IPC_ERROR_REPLY_TOKEN, IPC_ABI_REPLY_TOKEN},
        {
            IPC_ERROR_REPLY_TOKEN_EXHAUSTED,
            IPC_ABI_REPLY_TOKEN_EXHAUSTED,
        },
        {
            IPC_ERROR_ENDPOINT_CLOSING,
            IPC_ABI_ENDPOINT_CLOSING,
        },
        {IPC_ERROR_CAPACITY, IPC_ABI_CAPACITY},
        {IPC_ERROR_WOULD_BLOCK, IPC_ABI_WOULD_BLOCK},
        {IPC_ERROR_TIMED_OUT, IPC_ABI_TIMED_OUT},
    };
    uint64_t output;
    size_t index;

    if (
        IPC_ABI_SEND != 1
        || IPC_ABI_RECEIVE != 2
        || IPC_ABI_CALL != 3
        || IPC_ABI_REPLY != 4
        || IPC_ABI_REPLY_RECEIVE != 5
        || IPC_ABI_NOTIFY != 6
        || IPC_ABI_SENDNB != 21
        || IPC_ABI_SENDA != 22
        || IPC_ABI_IPC_FILTER != 23
    ) {
        return false;
    }
    for (index = 0; index < sizeof(mappings) / sizeof(mappings[0]); ++index) {
        output = UINT64_C(0xa5a5a5a5a5a5a5a5);
        if (
            !ipc_abi_map_error(
                mappings[index].error,
                &output
            )
            || output != (uint64_t)mappings[index].result
        ) {
            return false;
        }
    }
    output = UINT64_C(0x5a5a5a5a5a5a5a5a);
    if (
        ipc_abi_map_error(
            IPC_ERROR_NOT_READY,
            &output
        )
        || output != UINT64_C(0x5a5a5a5a5a5a5a5a)
        || ipc_abi_map_error(
            IPC_ERROR_INVARIANT,
            &output
        )
        || output != UINT64_C(0x5a5a5a5a5a5a5a5a)
        || ipc_abi_map_error(
            IPC_OK,
            NULL
        )
    ) {
        return false;
    }
    return true;
}
