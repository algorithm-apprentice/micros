#include <stdint.h>
#include <string.h>

#include "micros/sef.h"

/*
 * Test-image-only SEF Live Update failure candidate (/usr/libexec/osfull/lufail).
 * Exercises post-handoff automatic rollback and hardware policy restoration (ADR-0269):
 *   - "reject": receives live state from S_old, verifies non-empty payload, calls sef_lu_commit(false).
 *   - "crash":  receives live state from S_old, verifies non-empty payload, traps with Sv39 page fault.
 */
int main(int argc, char **argv)
{
    uint8_t buf[256];
    size_t got_len = 0U;
    uint32_t got_ver = 0U;
    bool do_crash = (argc >= 2 && strcmp(argv[1], "crash") == 0);

    if (!sef_lu_is_candidate()) {
        return 2;
    }
    memset(buf, 0, sizeof(buf));
    if (!sef_lu_receive_state(buf, sizeof(buf), &got_len, &got_ver)) {
        return 3;
    }
    if (got_len == 0U || got_ver == 0U) {
        (void)sef_lu_commit(false, 10U);
        return 4;
    }
    if (do_crash) {
        volatile uint32_t *bad = (volatile uint32_t *)0;

        *bad = UINT32_C(0xdeadbeef);
        return 5;
    }
    (void)sef_lu_commit(false, 99U);
    return 1;
}
