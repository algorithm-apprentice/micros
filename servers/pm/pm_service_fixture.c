#include "servers/pm/pm_service_internal.h"
#include "lib/runtime/memory.h"

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct pm_service_context service_context = {
    .pm_service_data = UINT64_C(0x504d534552564943),
};

struct pm_service_context *pm_service_context_get(void)
{
    return &service_context;
}

void pm_service_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

#ifdef MICROS_PM_SERVICE_TEST
static uint64_t pm_service_initial_digest[4];

static void pm_service_compute_digest(const void *storage, size_t size, uint64_t out[4])
{
    const uint8_t *bytes = storage;
    uint64_t h0 = UINT64_C(0xcbf29ce484222325);
    uint64_t h1 = UINT64_C(0x100000001b3a5c79);
    uint64_t h2 = UINT64_C(0x9e3779b97f4a7c15);
    uint64_t h3 = UINT64_C(0xbf58476d1ce4e5b9);

    for (size_t i = 0; i < size; ++i) {
        uint64_t b = bytes[i];
        h0 = (h0 ^ b) * UINT64_C(0x100000001b3);
        h1 = (h1 ^ (b + (uint64_t)i)) * UINT64_C(0x9e3779b185ebca87);
        h2 = ((h2 << 7) | (h2 >> 57)) ^ (b * UINT64_C(0x94d049bb133111eb));
        h3 += (b + 1) * ((uint64_t)i + 1);
    }
    out[0] = h0;
    out[1] = h1;
    out[2] = h2;
    out[3] = h3;
}

void pm_service_record_initial_table(const struct micros_pm_table *table)
{
    pm_service_compute_digest(table, sizeof(*table), pm_service_initial_digest);
}

bool pm_service_matches_initial_table(const struct micros_pm_table *table)
{
    uint64_t current[4];

    pm_service_compute_digest(table, sizeof(*table), current);
    return current[0] == pm_service_initial_digest[0]
        && current[1] == pm_service_initial_digest[1]
        && current[2] == pm_service_initial_digest[2]
        && current[3] == pm_service_initial_digest[3];
}

void pm_service_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    (void)micros_runtime_memcpy(destination, source, size);
}
#endif

#ifdef MICROS_PM_SERVICE_TEST
bool pm_service_bytes_equal(
    const void *left,
    const void *right,
    size_t size
)
{
    const uint8_t *left_bytes = left;
    const uint8_t *right_bytes = right;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (left_bytes[index] != right_bytes[index]) {
            return false;
        }
    }
    return true;
}
#endif

#ifdef MICROS_PM_SERVICE_TEST
void pm_service_fill_bytes(
    void *storage,
    size_t size,
    uint8_t value
)
{
    (void)micros_runtime_memset(storage, value, size);
}
#endif

#ifdef MICROS_PM_SERVICE_TEST
bool pm_service_bytes_have_value(
    const void *storage,
    size_t size,
    uint8_t value
)
{
    const uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != value) {
            return false;
        }
    }
    return true;
}
#endif

bool pm_service_bytes_are_zero(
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

void pm_service_write_u32_le(
    uint8_t *bytes,
    uint32_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

#if defined(MICROS_VM_SCRATCH_PREEMPTION_TEST) \
    || defined(MICROS_PM_SERVICE_TEST)
void pm_service_write_u64_le(
    uint8_t *bytes,
    uint64_t value
)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}
#endif

#ifdef MICROS_PM_SERVICE_TEST
uint64_t pm_service_read_u64_le(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}
#endif

uint32_t pm_service_read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

bool pm_service_validate_configuration(void)
{
    size_t index;

    if (
        micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_PM_SERVICE_ID
        || micros_bootstrap_service_config.service_count < 3
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.self_endpoint
            != micros_bootstrap_service_config.services[2].endpoint
        || micros_bootstrap_service_config.launcher_endpoint
            != micros_bootstrap_service_config.services[0].endpoint
        || micros_bootstrap_service_config.manifest_view_address != 0
    ) {
        return false;
    }
#ifdef MICROS_PM_SERVICE_TEST
    if (
        micros_bootstrap_service_config.service_count
            != MICROS_PM_TEST_SERVICE_COUNT
    ) {
        return false;
    }
#endif
#ifdef MICROS_VM_SCRATCH_PREEMPTION_TEST
    if (
        micros_bootstrap_service_config.service_count
            != MICROS_VM_SCRATCH_PREEMPTION_SERVICE_COUNT
    ) {
        return false;
    }
#endif
    for (
        index = 0;
        index < micros_bootstrap_service_config.service_count;
        ++index
    ) {
        micros_endpoint_t endpoint =
            micros_bootstrap_service_config.services[index].endpoint;

        if (
            micros_bootstrap_service_config.services[index].service_id
                != index + 1
            || endpoint == MICROS_ENDPOINT_NONE
            || endpoint == MICROS_ENDPOINT_ANY
        ) {
            return false;
        }
    }
    for (
        index = 0;
        index < sizeof(micros_bootstrap_service_config.reserved)
                / sizeof(micros_bootstrap_service_config.reserved[0]);
        ++index
    ) {
        if (micros_bootstrap_service_config.reserved[index] != 0) {
            return false;
        }
    }
    return true;
}

void pm_service_configure_coordinator(struct pm_service_context *context)
{
    struct micros_pm_coordinator_bindings bindings;

    if (micros_bootstrap_service_config.service_count < 6) {
        context->coordinator_mode = PM_SERVICE_COORDINATOR_STATIC_ONLY;
        return;
    }
    bindings.self = micros_bootstrap_service_config.self_endpoint;
    bindings.vm = micros_bootstrap_service_config.services[1].endpoint;
    bindings.vfs = micros_bootstrap_service_config.services[5].endpoint;
    bindings.rs = 0U;
    bindings.blk = 0U;
    bindings.tty = 0U;
    bindings.mfs = 0U;
    bindings.net = 0U;
    bindings.sched = 0U;
    if (
        micros_bootstrap_service_config.service_count >= 11U
        && micros_bootstrap_service_config.services[10].service_id == 11U
    ) {
        bindings.rs = micros_bootstrap_service_config.services[10].endpoint;
        if (micros_bootstrap_service_config.services[3].service_id == 4U) {
            bindings.tty = micros_bootstrap_service_config.services[3].endpoint;
        }
        if (micros_bootstrap_service_config.services[4].service_id == 5U) {
            bindings.blk = micros_bootstrap_service_config.services[4].endpoint;
        }
        if (micros_bootstrap_service_config.services[6].service_id == 7U) {
            bindings.mfs = micros_bootstrap_service_config.services[6].endpoint;
        }
        if (micros_bootstrap_service_config.services[7].service_id == 8U) {
            bindings.net = micros_bootstrap_service_config.services[7].endpoint;
        }
        if (micros_bootstrap_service_config.services[9].service_id == 10U) {
            bindings.sched = micros_bootstrap_service_config.services[9].endpoint;
        }
    }
#ifdef MICROS_BUILD_NET_TEST
    else if (
        micros_bootstrap_service_config.service_count >= 7U
        && micros_bootstrap_service_config.services[6].service_id == 7U
    ) {
        bindings.net = micros_bootstrap_service_config.services[6].endpoint;
    }
#endif
    if (
        micros_bootstrap_service_config.services[1].service_id != 2
        || micros_bootstrap_service_config.services[5].service_id != 6
        || micros_pm_coordinator_initialize(
            &context->coordinator, &context->process_table, &bindings
        ) != MICROS_PM_COORDINATOR_OK
    ) {
        __builtin_trap();
    }
    context->coordinator_mode = PM_SERVICE_COORDINATOR_READY;
}
