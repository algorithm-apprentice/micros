#include "kernel/tests/irq/irq_routing_test_internal.h"

void micros_irq_routing_test_run(uint64_t hart_id)
{
    (void)hart_id;
    micros_bootstrap_runtime_launch(&irq_routing_test_runtime_config);
}
