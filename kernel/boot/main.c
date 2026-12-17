#include "kernel/boot/boot_internal.h"

#ifdef MICROS_BUILD_INIT_SHELL
#include "kernel/boot/init_shell_bootstrap.h"
#endif

void kernel_main(uintptr_t hart_id, uintptr_t fdt_address);

void kernel_main(uintptr_t hart_id, uintptr_t fdt_address)
{
    struct boot_context boot;

    boot.hart_id = hart_id;
    boot_discover_platform(&boot, fdt_address);
    boot_initialize_objects(&boot);
    boot_discover_memory(&boot, fdt_address);
    boot_initialize_memory(&boot);
    boot_test_foundation(&boot);
    boot_test_address_spaces(&boot);
    boot_test_execution(&boot);
#ifdef MICROS_BUILD_INIT_SHELL
    micros_bootstrap_runtime_launch(&micros_init_shell_boot_config);
#endif
    boot_test_services(&boot);
    boot_test_objects_and_ipc(&boot);
    boot_test_nested_trap(&boot);
    boot_shutdown();
}
