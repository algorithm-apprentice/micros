#include "user_address_space_core_test_suites.h"

bool user_address_space_core_test_run(void) {
    return (user_address_space_owner_test_run() &&
            user_address_space_vm_plan_test_run());
}
