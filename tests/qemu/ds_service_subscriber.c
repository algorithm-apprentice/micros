#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/ds_service_protocol.h"

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client sub_client;
static micros_endpoint_t controller_endpoint;
static volatile uint64_t subscriber_data_magic = UINT64_C(0x4453535542000001);

static micros_endpoint_t make_ep(uint16_t slot, uint32_t gen)
{
    return (gen << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

static bool sync_controller(uint32_t phase_type)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = phase_type;
    return micros_runtime_call(controller_endpoint, &msg)
            == MICROS_SYSCALL_ABI_OK
        && msg.source == controller_endpoint
        && msg.type == MICROS_DS_TEST_SYNC_ACK;
}

void micros_service_main(void)
{
    micros_endpoint_t worker_v1 = make_ep(12, 1);
    micros_endpoint_t worker_v2 = make_ep(12, 2);
    struct ds_test_reply reply;
    uint32_t sub_service = 0;
    uint32_t sub_private = 0;
    uint64_t worker_rev = 0;

    if (
        subscriber_data_magic != UINT64_C(0x4453535542000001)
        || micros_bootstrap_service_config.service_id
            != MICROS_DS_TEST_SUBSCRIBER_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_DS_TEST_SERVICE_COUNT
        || !ds_test_send_ready(MICROS_DS_TEST_SUBSCRIBER_SERVICE_ID)
    ) {
        __builtin_trap();
    }
    sub_client.ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_DS_TEST_DS_SERVICE_ID - 1].endpoint;
    controller_endpoint = micros_bootstrap_service_config
        .services[MICROS_DS_TEST_CONTROLLER_SERVICE_ID - 1].endpoint;

    /* Phase 1: controller publishes service.boot -> subscribe with INITIAL|NOTIFY */
    if (
        !sync_controller(MICROS_DS_TEST_SYNC_PHASE_1)
        || !ds_test_subscribe(
            &sub_client,
            "service.*",
            MICROS_DS_SUB_INITIAL | MICROS_DS_SUB_NOTIFY,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux1 != 1
    ) {
        __builtin_trap();
    }
    sub_service = reply.aux0;

    if (
        !ds_test_subscribe(
            &sub_client,
            "private.*",
            MICROS_DS_SUB_NOTIFY,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
    ) {
        __builtin_trap();
    }
    sub_private = reply.aux0;

    /* Undersized CHECK must fail TOO_BIG atomically, then full CHECK succeeds */
    if (
        !ds_test_check(&sub_client, 3, &reply)
        || reply.result != MICROS_DS_RESULT_TOO_BIG
        || reply.aux2 != 12
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_PUBLISHED
        || reply.aux2 != 12
        || !ds_test_bytes_equal(
            sub_client.key_page,
            (const uint8_t *)"service.boot",
            12
        )
        || reply.aux3 != 0
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_EMPTY
    ) {
        __builtin_trap();
    }

    /* Phase 2: controller publishes ramfs ENDPOINT, meta MEM, private secret */
    if (
        !sync_controller(MICROS_DS_TEST_SYNC_PHASE_2)
        || !ds_test_wait_notify(&sub_client)
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_PUBLISHED
        || reply.aux2 != 13
        || !ds_test_bytes_equal(
            sub_client.key_page,
            (const uint8_t *)"service.ramfs",
            13
        )
        || reply.aux3 != 1
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_PUBLISHED
        || reply.aux2 != 12
        || !ds_test_bytes_equal(
            sub_client.key_page,
            (const uint8_t *)"service.meta",
            12
        )
        || reply.aux3 != 0
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_EMPTY
    ) {
        __builtin_trap();
    }

    /* Retrieve ENDPOINT, MEM (TOO_BIG then exact), and verify private secret ACCESS */
    if (
        !ds_test_retrieve(&sub_client, "service.ramfs", 0, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_TYPE_ENDPOINT
        || reply.scalar_value != worker_v1
        || !ds_test_retrieve(&sub_client, "service.meta", 4, &reply)
        || reply.result != MICROS_DS_RESULT_TOO_BIG
        || reply.aux2 != 10
        || !ds_test_retrieve(&sub_client, "service.meta", 64, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_TYPE_MEM
        || reply.aux2 != 10
        || !ds_test_bytes_equal(
            sub_client.value_page,
            (const uint8_t *)"ds-blob-v1",
            10
        )
        || !ds_test_retrieve(&sub_client, "private.secret", 0, &reply)
        || reply.result != MICROS_DS_RESULT_ACCESS
    ) {
        __builtin_trap();
    }

    /* Negative ownership & authority checks */
    if (
        !ds_test_publish(
            &sub_client,
            "service.ramfs",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE,
            MICROS_ENDPOINT_NONE,
            worker_v2,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_ACCESS
        || !ds_test_publish(
            &sub_client,
            "service.ramfs",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_REPLACE_OWNER,
            worker_v2,
            worker_v2,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_ACCESS
        || !ds_test_unpublish(&sub_client, "service.ramfs", 0, &reply)
        || reply.result != MICROS_DS_RESULT_ACCESS
        || !ds_test_purge_owner(&sub_client, controller_endpoint, &reply)
        || reply.result != MICROS_DS_RESULT_ACCESS
    ) {
        __builtin_trap();
    }

    /* Publish own worker endpoint, drain self-triggered notification */
    if (
        !ds_test_publish(
            &sub_client,
            "service.worker",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_OK
        || !ds_test_wait_notify(&sub_client)
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_PUBLISHED
    ) {
        __builtin_trap();
    }
    worker_rev = reply.revision;

    /* Phase 3: controller replaces service.worker -> worker_v2 (stale invalidated) */
    if (
        !sync_controller(MICROS_DS_TEST_SYNC_PHASE_3)
        || !ds_test_wait_notify(&sub_client)
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_OWNER_REPLACED
        || reply.owner != worker_v2
        || reply.revision <= worker_rev
        || !ds_test_retrieve(&sub_client, "service.worker", 0, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.scalar_value != worker_v2
        || reply.owner != worker_v2
        /* Old owner can no longer mutate replaced entry */
        || !ds_test_publish(
            &sub_client,
            "service.worker",
            MICROS_DS_TYPE_ENDPOINT,
            MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE,
            MICROS_ENDPOINT_NONE,
            worker_v1,
            NULL,
            0,
            &reply
        )
        || reply.result != MICROS_DS_RESULT_ACCESS
    ) {
        __builtin_trap();
    }

    /* Phase 4: controller purges worker_v2 -> UNPUBLISHED notification + NOT_FOUND */
    if (
        !sync_controller(MICROS_DS_TEST_SYNC_PHASE_4)
        || !ds_test_wait_notify(&sub_client)
        || !ds_test_check(&sub_client, MICROS_DS_KEY_BUFFER_SIZE, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || reply.aux0 != MICROS_DS_EVENT_UNPUBLISHED
        || reply.aux2 != 14
        || !ds_test_bytes_equal(
            sub_client.key_page,
            (const uint8_t *)"service.worker",
            14
        )
        || !ds_test_retrieve(&sub_client, "service.worker", 0, &reply)
        || reply.result != MICROS_DS_RESULT_NOT_FOUND
    ) {
        __builtin_trap();
    }

    /* Phase 5: unsubscribe cleanly, verify stale handle rejected, notify controller */
    if (
        !ds_test_unsubscribe(&sub_client, sub_service, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || !ds_test_unsubscribe(&sub_client, sub_service, &reply)
        || reply.result != MICROS_DS_RESULT_NOT_FOUND
        || !ds_test_unsubscribe(&sub_client, sub_private, &reply)
        || reply.result != MICROS_DS_RESULT_OK
        || !sync_controller(MICROS_DS_TEST_SYNC_DONE)
    ) {
        __builtin_trap();
    }

    /* Park cleanly until kernel shuts down after controller report */
    for (;;) {
        struct micros_ipc_message parked;

        ds_test_clear(&parked, sizeof(parked));
        (void)micros_runtime_receive(MICROS_ENDPOINT_ANY, &parked);
    }
}
