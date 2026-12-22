#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/device/device_core.h"
#include "micros/bootstrap.h"
#include "micros/sv39.h"

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            return false;                                                     \
        }                                                                     \
    } while (0)

struct mock_detach_log {
    size_t quiesce_count;
    size_t unmap_count;
    uint64_t last_quiesce_pa;
    uint32_t last_quiesce_off;
    uint32_t last_quiesce_val;
    uint64_t last_unmap_va;
    uint64_t last_unmap_pa;
    size_t last_unmap_pages;
    bool quiesce_before_unmap;
};

static void mock_quiesce(void *ctx, uint64_t pa, uint32_t off, uint32_t val)
{
    struct mock_detach_log *log = (struct mock_detach_log *)ctx;

    log->last_quiesce_pa = pa;
    log->last_quiesce_off = off;
    log->last_quiesce_val = val;
    if (log->unmap_count == log->quiesce_count) {
        log->quiesce_before_unmap = true;
    }
    ++log->quiesce_count;
}

static void mock_unmap(
    void *ctx,
    struct process_handle proc,
    uint64_t va,
    uint64_t pa,
    size_t pages
)
{
    struct mock_detach_log *log = (struct mock_detach_log *)ctx;

    (void)proc;
    log->last_unmap_va = va;
    log->last_unmap_pa = pa;
    log->last_unmap_pages = pages;
    ++log->unmap_count;
}

static bool test_static_driver_mmio_and_dma(void)
{
    struct device_core_state state;
    struct privilege_profile blk_prof = {
        .id = PRIVILEGE_PROFILE_BLK,
        .kernel_operations = KERNEL_OPERATION_DEVICE_CONTROL,
    };
    struct privilege_profile app_prof = {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .kernel_operations = 0U,
    };
    struct process_handle blk_proc = {.slot = 4, .generation = 1};
    struct process_handle app_proc = {.slot = 12, .generation = 1};
    endpoint_t blk_ep = UINT32_C(0x1004);
    endpoint_t app_ep = UINT32_C(0x100c);
    struct device_slot_snapshot snap;
    struct device_mmio_map_request req;
    size_t slot = 0U;
    uint64_t va = 0U;
    uint64_t pas[2] = {UINT64_C(0x88000000), UINT64_C(0x100200000)};
    struct mock_detach_log log = {0};
    struct device_detach_ops ops = {&log, mock_quiesce, mock_unmap, NULL, NULL};

    device_core_init(&state);
    device_core_set_timebase(&state, UINT64_C(10000000));
    CHECK(device_core_register_slot(&state, UINT64_C(0x10001000), 4096U, 1U, DEVICE_BUS_VIRTIO_MMIO));
    CHECK(device_core_register_slot(&state, UINT64_C(0x10002000), 4096U, 2U, DEVICE_BUS_VIRTIO_MMIO));
    CHECK(!device_core_register_slot(&state, UINT64_C(0x10001000), 4096U, 1U, DEVICE_BUS_VIRTIO_MMIO));

    CHECK(device_core_caller_has_access(&state, &blk_prof, blk_ep));
    CHECK(!device_core_caller_has_access(&state, &app_prof, app_ep));

    /* Unauthorized app cannot map MMIO or pin DMA */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x10001000),
        .length = 4096U,
        .quiesce_offset = 0x70U,
        .quiesce_value = 0U,
    };
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, app_proc, app_ep, &req, &slot, &va
    ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(device_core_dma_pin_batch(
        &state, &app_prof, app_proc, app_ep, UINT64_C(0x40010000), 2U, pas
    ) == SYSCALL_ABI_UNAUTHORIZED);

    /* Static driver maps slot 0 -> deterministic first-fit VA == DEVICE_MMIO_VA_BASE */
    CHECK(device_core_prepare_mmio_map(
        &state, &blk_prof, blk_proc, blk_ep, &req, &slot, &va
    ) == SYSCALL_ABI_OK);
    CHECK(va == DEVICE_MMIO_VA_BASE);
    device_core_commit_mmio_map(&state, slot, blk_proc, blk_ep, va, &req);

    /* Exclusive MMIO ownership prevents double-mapping the same physical slot */
    CHECK(device_core_prepare_mmio_map(
        &state, &blk_prof, blk_proc, blk_ep, &req, &slot, &va
    ) == SYSCALL_ABI_STATE);

    /* Unregistered PA is rejected with RANGE */
    req.physical_base = UINT64_C(0x10009000);
    CHECK(device_core_prepare_mmio_map(
        &state, &blk_prof, blk_proc, blk_ep, &req, &slot, &va
    ) == SYSCALL_ABI_RANGE);

    /* Leaf classifier accepts exact (proc, va, pa, RWU) and rejects X or wrong PA/proc */
    CHECK(device_core_classify_mmio_leaf(
        &state, blk_proc, DEVICE_MMIO_VA_BASE, UINT64_C(0x10001000),
        SV39_PERMISSION_READ | SV39_PERMISSION_WRITE | SV39_PERMISSION_USER
    ));
    CHECK(!device_core_classify_mmio_leaf(
        &state, blk_proc, DEVICE_MMIO_VA_BASE, UINT64_C(0x10001000),
        SV39_PERMISSION_READ | SV39_PERMISSION_WRITE
            | SV39_PERMISSION_EXECUTE | SV39_PERMISSION_USER
    ));
    CHECK(!device_core_classify_mmio_leaf(
        &state, app_proc, DEVICE_MMIO_VA_BASE, UINT64_C(0x10001000),
        SV39_PERMISSION_READ | SV39_PERMISSION_WRITE | SV39_PERMISSION_USER
    ));

    device_core_query_slots(&state, &snap);
    CHECK(snap.slot_count == 2U);
    CHECK((snap.slots[0].flags & DEVICE_SLOT_FLAG_CLAIMED) != 0U);
    CHECK((snap.slots[1].flags & DEVICE_SLOT_FLAG_CLAIMED) == 0U);

    /* DMA pin (including >4 GiB PA) + duplicate rejection + pin lookup */
    CHECK(device_core_dma_pin_batch(
        &state, &blk_prof, blk_proc, blk_ep, UINT64_C(0x40010000), 2U, pas
    ) == SYSCALL_ABI_OK);
    CHECK(device_core_page_is_dma_pinned(&state, blk_proc, UINT64_C(0x40010000)));
    CHECK(device_core_page_is_dma_pinned(&state, blk_proc, UINT64_C(0x40011000)));
    CHECK(!device_core_page_is_dma_pinned(&state, blk_proc, UINT64_C(0x40012000)));
    CHECK(device_core_dma_pin_batch(
        &state, &blk_prof, blk_proc, blk_ep, UINT64_C(0x40011000), 1U, pas
    ) == SYSCALL_ABI_STATE);

    /* Detach executes quiesce BEFORE unmap and clears both MMIO and DMA pins */
    device_core_detach_endpoint(&state, blk_ep, &ops);
    CHECK(log.quiesce_count == 1U && log.unmap_count == 1U);
    CHECK(log.quiesce_before_unmap);
    CHECK(log.last_quiesce_pa == UINT64_C(0x10001000));
    CHECK(log.last_quiesce_off == 0x70U && log.last_quiesce_val == 0U);
    CHECK(log.last_unmap_va == DEVICE_MMIO_VA_BASE && log.last_unmap_pages == 1U);
    CHECK(state.active_mmio_count == 0U && state.active_dma_pin_count == 0U);
    CHECK(!device_core_page_is_dma_pinned(&state, blk_proc, UINT64_C(0x40010000)));
    return true;
}

static bool test_dynamic_rs_policy_delegation_and_revocation(void)
{
    struct device_core_state state;
    struct privilege_profile rs_prof = {
        .id = PRIVILEGE_PROFILE_RS,
        .kernel_operations = KERNEL_OPERATION_DEVICE_POLICY,
    };
    struct privilege_profile app_prof = {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .kernel_operations = 0U,
    };
    struct process_handle drv_proc = {.slot = 15, .generation = 3};
    endpoint_t drv_ep = UINT32_C(0x300f);
    struct device_policy_spec spec = {0};
    struct device_policy_spec queried = {0};
    struct device_mmio_map_request req = {0};
    size_t slot = 0U;
    uint64_t va = 0U;
    uint64_t pas[4] = {
        UINT64_C(0x88100000), UINT64_C(0x88101000),
        UINT64_C(0x88102000), UINT64_C(0x88103000),
    };
    struct mock_detach_log log = {0};
    struct device_detach_ops ops = {&log, mock_quiesce, mock_unmap, NULL, NULL};

    device_core_init(&state);
    CHECK(device_core_register_slot(&state, UINT64_C(0x10003000), 4096U, 3U, DEVICE_BUS_VIRTIO_MMIO));
    CHECK(device_core_register_slot(&state, UINT64_C(0x10004000), 4096U, 4U, DEVICE_BUS_VIRTIO_MMIO));
    CHECK(device_core_caller_has_policy_authority(&rs_prof));
    CHECK(!device_core_caller_has_policy_authority(&app_prof));

    /* RS grants only slot 0 (0x10003000) with mandatory quiesce 0x70=0 and max 2 DMA pages */
    spec.version = DEVICE_CONTROL_VERSION;
    spec.window_count = 1U;
    spec.max_dma_pages = 2U;
    spec.windows[0] = (struct device_mmio_window){
        .physical_base = UINT64_C(0x10003000),
        .length = 4096U,
        .quiesce_offset = 0x70U,
        .quiesce_value = 0U,
        .irq_source = 3U,
    };
    CHECK(device_core_set_policy(&state, drv_ep, &spec, &ops) == SYSCALL_ABI_OK);
    CHECK(device_core_caller_has_access(&state, &app_prof, drv_ep));

    /* Dynamic driver queries its own policy */
    CHECK(device_core_query_policy(&state, &app_prof, drv_ep, &queried) == SYSCALL_ABI_OK);
    CHECK(queried.window_count == 1U && queried.max_dma_pages == 2U);
    CHECK(queried.windows[0].physical_base == UINT64_C(0x10003000));
    CHECK(queried.windows[0].irq_source == 3U);

    /* Driver cannot bypass RS's mandatory quiesce rule or map ungranted slot 0x10004000 */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x10003000),
        .length = 4096U,
        .quiesce_offset = DEVICE_QUIESCE_NONE,
        .quiesce_value = 0U,
    };
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, drv_proc, drv_ep, &req, &slot, &va
    ) == SYSCALL_ABI_UNAUTHORIZED);

    req.physical_base = UINT64_C(0x10004000);
    req.quiesce_offset = 0x70U;
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, drv_proc, drv_ep, &req, &slot, &va
    ) == SYSCALL_ABI_UNAUTHORIZED);

    /* Matching quiesce + granted window succeeds */
    req.physical_base = UINT64_C(0x10003000);
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, drv_proc, drv_ep, &req, &slot, &va
    ) == SYSCALL_ABI_OK);
    device_core_commit_mmio_map(&state, slot, drv_proc, drv_ep, va, &req);

    /* DMA budget of 2 pages is strictly enforced */
    CHECK(device_core_dma_pin_batch(
        &state, &app_prof, drv_proc, drv_ep, UINT64_C(0x40020000), 3U, pas
    ) == SYSCALL_ABI_CAPACITY);
    CHECK(device_core_dma_pin_batch(
        &state, &app_prof, drv_proc, drv_ep, UINT64_C(0x40020000), 2U, pas
    ) == SYSCALL_ABI_OK);

    /* Narrowing max_dma_pages to 1 while 2 are pinned is rejected cleanly */
    spec.max_dma_pages = 1U;
    CHECK(device_core_set_policy(&state, drv_ep, &spec, &ops) == SYSCALL_ABI_STATE);

    /* Full revocation (window_count=0, max_dma_pages=0) quiesces, unmaps, unpins, removes policy */
    memset(&spec, 0, sizeof(spec));
    spec.version = DEVICE_CONTROL_VERSION;
    CHECK(device_core_set_policy(&state, drv_ep, &spec, &ops) == SYSCALL_ABI_OK);
    CHECK(log.quiesce_count == 1U && log.unmap_count == 1U && log.quiesce_before_unmap);
    CHECK(state.active_mmio_count == 0U && state.active_dma_pin_count == 0U && state.active_policy_count == 0U);
    CHECK(!device_core_caller_has_access(&state, &app_prof, drv_ep));

    /* Multi-page policy sub-window must not shift the physical quiesce register address. */
    device_core_init(&state);
    CHECK(device_core_register_slot(&state, UINT64_C(0x30000000), 8192U, 9U, DEVICE_BUS_VIRTIO_MMIO));
    memset(&spec, 0, sizeof(spec));
    spec.version = DEVICE_CONTROL_VERSION;
    spec.window_count = 1U;
    spec.max_dma_pages = 1U;
    spec.windows[0] = (struct device_mmio_window){
        .physical_base = UINT64_C(0x30000000),
        .length = 8192U,
        .quiesce_offset = 0x14U,
        .quiesce_value = 0U,
        .irq_source = 9U,
    };
    CHECK(device_core_set_policy(&state, drv_ep, &spec, &ops) == SYSCALL_ABI_OK);
    /* Mapping page 1 (0x30001000) with offset 0x14 would write 0x30001014 != 0x30000014 -> rejected! */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x30001000),
        .length = 4096U,
        .quiesce_offset = 0x14U,
        .quiesce_value = 0U,
    };
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, drv_proc, drv_ep, &req, &slot, &va
    ) == SYSCALL_ABI_UNAUTHORIZED);
    /* Mapping page 0 (0x30000000) with offset 0x14 targets exact 0x30000014 -> accepted! */
    req.physical_base = UINT64_C(0x30000000);
    CHECK(device_core_prepare_mmio_map(
        &state, &app_prof, drv_proc, drv_ep, &req, &slot, &va
    ) == SYSCALL_ABI_OK);
    return true;
}

static bool test_bus_windows_pcie_spi_gem(void)
{
    struct device_core_state state;
    struct privilege_profile drv_prof = {
        .id = PRIVILEGE_PROFILE_BLK,
        .kernel_operations = KERNEL_OPERATION_DEVICE_CONTROL,
    };
    struct privilege_profile dyn_prof = {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .kernel_operations = 0U,
    };
    struct process_handle proc = {.slot = 6U, .generation = 1U};
    endpoint_t drv_ep = (UINT32_C(1) << ENDPOINT_SLOT_BITS) | 6U;
    endpoint_t dyn_ep = (UINT32_C(1) << ENDPOINT_SLOT_BITS) | 7U;
    struct device_slot_snapshot snap;
    struct device_mmio_map_request req;
    struct device_policy_spec spec;
    const uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    size_t slot = 0U;
    uint64_t va = 0U;

    device_core_init(&state);
    device_core_set_timebase(&state, UINT64_C(10000000));
    /* Register 8 VirtIO slots + PCIe ECAM (256 MiB) + PCIe MMIO32 (1 GiB) + SPI + GEM = 12 slots */
    for (uint32_t i = 0U; i < 8U; ++i) {
        CHECK(device_core_register_slot_ex(
            &state, UINT64_C(0x10001000) + (uint64_t)i * 0x1000U, 0x1000U,
            i + 1U, DEVICE_BUS_VIRTIO_MMIO, 0U
        ));
    }
    uint32_t intx_aux = 32U | (33U << 8) | (34U << 16) | (35U << 24);
    CHECK(device_core_register_slot_ex(
        &state, UINT64_C(0x30000000), UINT64_C(0x10000000), 32U, DEVICE_BUS_PCIE_ECAM, intx_aux
    ));
    CHECK(device_core_register_slot_ex(
        &state, UINT64_C(0x40000000), UINT64_C(0x40000000), 32U, DEVICE_BUS_PCIE_MMIO, 0xff00U
    ));
    CHECK(device_core_register_slot_ex(
        &state, UINT64_C(0x10050000), 0x1000U, 6U, DEVICE_BUS_SPI, 0U
    ));
    CHECK(device_core_register_slot_ex(
        &state, UINT64_C(0x10090000), 0x2000U, 53U, DEVICE_BUS_GEM, 0U
    ));
    device_core_set_gem_mac(&state, mac);

    device_core_query_slots(&state, &snap);
    CHECK(snap.slot_count == 12U);
    CHECK(snap.slots[8].bus_kind == DEVICE_BUS_PCIE_ECAM && snap.slots[8].aux == intx_aux);
    CHECK(snap.slots[9].bus_kind == DEVICE_BUS_PCIE_MMIO && snap.slots[9].length == UINT64_C(0x40000000));
    CHECK(snap.slots[10].bus_kind == DEVICE_BUS_SPI && snap.slots[10].irq_source == 6U);
    CHECK(snap.slots[11].bus_kind == DEVICE_BUS_GEM && snap.slots[11].irq_source == 53U);
    CHECK(snap.gem_mac_valid == 1U && memcmp(snap.gem_mac, mac, 6U) == 0);

    /* Mapping > 1 MiB sub-window of PCIe ECAM must be rejected by aperture bound. */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x30000000),
        .length = UINT64_C(0x00200000),
        .quiesce_offset = DEVICE_QUIESCE_NONE,
    };
    CHECK(device_core_prepare_mmio_map(&state, &drv_prof, proc, drv_ep, &req, &slot, &va)
          == SYSCALL_ABI_ARGUMENT);

    /* Requesting kernel quiesce on PCIe ECAM (not in kernel physmap) must be rejected. */
    req.length = 4096U;
    req.quiesce_offset = 0x4U;
    CHECK(device_core_prepare_mmio_map(&state, &drv_prof, proc, drv_ep, &req, &slot, &va)
          == SYSCALL_ABI_ARGUMENT);

    /* Bounded 4 KiB ECAM mapping with DEVICE_QUIESCE_NONE succeeds! */
    req.quiesce_offset = DEVICE_QUIESCE_NONE;
    CHECK(device_core_prepare_mmio_map(&state, &drv_prof, proc, drv_ep, &req, &slot, &va)
          == SYSCALL_ABI_OK);
    device_core_commit_mmio_map(&state, slot, proc, drv_ep, va, &req);

    /* Bounded 16 KiB NVMe BAR0 inside 1 GiB PCIe MMIO32 WITH quiesce_offset=0x14 succeeds! */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x40000000),
        .length = 16384U,
        .quiesce_offset = 0x14U,
        .quiesce_value = 0U,
    };
    CHECK(device_core_prepare_mmio_map(&state, &drv_prof, proc, drv_ep, &req, &slot, &va)
          == SYSCALL_ABI_OK);
    device_core_commit_mmio_map(&state, slot, proc, drv_ep, va, &req);

    /* RS policy delegation of a 256 MiB ECAM window fails with quiesce, succeeds without. */
    memset(&spec, 0, sizeof(spec));
    spec.version = DEVICE_CONTROL_VERSION;
    spec.window_count = 1U;
    spec.max_dma_pages = 4U;
    spec.windows[0] = (struct device_mmio_window){
        .physical_base = UINT64_C(0x30000000),
        .length = UINT64_C(0x10000000),
        .quiesce_offset = 0x4U,
        .irq_source = 32U,
    };
    CHECK(device_core_set_policy(&state, dyn_ep, &spec, NULL) == SYSCALL_ABI_RANGE);
    spec.windows[0].quiesce_offset = DEVICE_QUIESCE_NONE;
    CHECK(device_core_set_policy(&state, dyn_ep, &spec, NULL) == SYSCALL_ABI_OK);

    /* Delegated driver maps a disjoint 4 KiB ECAM function page cleanly. */
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x30008000),
        .length = 4096U,
        .quiesce_offset = DEVICE_QUIESCE_NONE,
    };
    CHECK(device_core_prepare_mmio_map(&state, &dyn_prof, proc, dyn_ep, &req, &slot, &va)
          == SYSCALL_ABI_OK);

    /* Register google,goldfish-rtc as DEVICE_BUS_RTC and verify RS policy delegation. */
    CHECK(device_core_register_slot_ex(
        &state, UINT64_C(0x00101000), 4096U, 11U, DEVICE_BUS_RTC, 0U
    ));
    device_core_query_slots(&state, &snap);
    CHECK(snap.slot_count == 13U);
    CHECK(snap.slots[12].bus_kind == DEVICE_BUS_RTC && snap.slots[12].irq_source == 11U);
    memset(&spec, 0, sizeof(spec));
    spec.version = DEVICE_CONTROL_VERSION;
    spec.window_count = 1U;
    spec.max_dma_pages = 0U;
    spec.windows[0] = (struct device_mmio_window){
        .physical_base = UINT64_C(0x00101000),
        .length = 4096U,
        .quiesce_offset = DEVICE_QUIESCE_NONE,
        .irq_source = 11U,
    };
    CHECK(device_core_set_policy(&state, dyn_ep, &spec, NULL) == SYSCALL_ABI_OK);
    req = (struct device_mmio_map_request){
        .version = DEVICE_CONTROL_VERSION,
        .physical_base = UINT64_C(0x00101000),
        .length = 4096U,
        .quiesce_offset = DEVICE_QUIESCE_NONE,
    };
    CHECK(device_core_prepare_mmio_map(&state, &dyn_prof, proc, dyn_ep, &req, &slot, &va)
          == SYSCALL_ABI_OK);
    return true;
}

static bool test_dma_sync_and_cbom_block_size(void)
{
    struct device_core_state state;
    struct device_slot_snapshot snap;
    struct device_dma_sync_span spans[DEVICE_DMA_SYNC_MAX_SPANS];
    size_t span_count = 0U;
    struct privilege_profile drv_prof = {
        .id = PRIVILEGE_PROFILE_BLK,
        .kernel_operations = KERNEL_OPERATION_DEVICE_CONTROL,
    };
    struct privilege_profile unauth_prof = {
        .id = PRIVILEGE_PROFILE_APPLICATION,
        .kernel_operations = 0U,
    };
    struct process_handle proc_a = {.slot = 3U, .generation = 1U};
    struct process_handle proc_b = {.slot = 4U, .generation = 1U};
    const endpoint_t ep_a = 10U;
    const endpoint_t ep_b = 11U;
    const uint64_t pas[2] = {UINT64_C(0x82001000), UINT64_C(0x82009000)};

    device_core_init(&state);
    device_core_set_cbom_block_size(&state, 64U);
    device_core_query_slots(&state, &snap);
    CHECK(device_slot_cbom_block_size(&snap) == 64U);

    /* Non-power-of-two or out-of-range CBOM block sizes fail closed to 0. */
    device_core_set_cbom_block_size(&state, 48U);
    device_core_query_slots(&state, &snap);
    CHECK(device_slot_cbom_block_size(&snap) == 0U);
    device_core_set_cbom_block_size(&state, 64U);

    CHECK(device_core_dma_pin_batch(
        &state, &drv_prof, proc_a, ep_a, UINT64_C(0x40200000), 2U, pas
    ) == SYSCALL_ABI_OK);

    /* Multi-page unaligned sub-range spanning two discontiguous pinned pages resolves cleanly. */
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_a, ep_a,
        UINT64_C(0x40200fc0), 192U, DEVICE_DMA_SYNC_FROM_DEVICE,
        spans, &span_count
    ) == SYSCALL_ABI_OK);
    CHECK(span_count == 2U);
    CHECK(spans[0].physical_address == UINT64_C(0x82001fc0) && spans[0].length == 64U);
    CHECK(spans[1].physical_address == UINT64_C(0x82009000) && spans[1].length == 128U);

    /* Unpinned trailing page or another process/endpoint must be rejected! */
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_a, ep_a,
        UINT64_C(0x40201f00), 512U, DEVICE_DMA_SYNC_TO_DEVICE,
        spans, &span_count
    ) == SYSCALL_ABI_MEMORY_FAULT);
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_b, ep_b,
        UINT64_C(0x40200000), 64U, DEVICE_DMA_SYNC_BIDIRECTIONAL,
        spans, &span_count
    ) == SYSCALL_ABI_MEMORY_FAULT);
    CHECK(device_core_resolve_dma_sync(
        &state, &unauth_prof, proc_a, ep_a,
        UINT64_C(0x40200000), 64U, DEVICE_DMA_SYNC_TO_DEVICE,
        spans, &span_count
    ) == SYSCALL_ABI_UNAUTHORIZED);

    /* Invalid direction, zero length, and > DEVICE_DMA_SYNC_MAX_BYTES rejected cleanly. */
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_a, ep_a,
        UINT64_C(0x40200000), 0U, DEVICE_DMA_SYNC_TO_DEVICE,
        spans, &span_count
    ) == SYSCALL_ABI_ARGUMENT);
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_a, ep_a,
        UINT64_C(0x40200000), 64U, 99U,
        spans, &span_count
    ) == SYSCALL_ABI_ARGUMENT);
    CHECK(device_core_resolve_dma_sync(
        &state, &drv_prof, proc_a, ep_a,
        UINT64_C(0x40200000), DEVICE_DMA_SYNC_MAX_BYTES + 1U, DEVICE_DMA_SYNC_TO_DEVICE,
        spans, &span_count
    ) == SYSCALL_ABI_ARGUMENT);
    return true;
}

int main(void)
{
    if (!test_static_driver_mmio_and_dma()
        || !test_dynamic_rs_policy_delegation_and_revocation()
        || !test_bus_windows_pcie_spi_gem()
        || !test_dma_sync_and_cbom_block_size()) {
        return 1;
    }
    printf("device_control_test: PASS\n");
    return 0;
}
