#include "kernel/tty/tty_handoff_runtime_internal.h"

#include "lib/runtime/memory.h"

#include <stddef.h>
#include <stdint.h>

static struct tty_handoff_context context_state;

struct tty_handoff_context *tty_handoff_context(void)
{
    return &context_state;
}

void tty_handoff_clear_bytes(void *storage, size_t size)
{
    micros_runtime_memset(storage, 0, size);
}

void tty_handoff_copy_bytes(void *destination, const void *source, size_t size)
{
    micros_runtime_memcpy(destination, source, size);
}
