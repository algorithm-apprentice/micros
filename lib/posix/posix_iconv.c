#include "lib/posix/posix_iconv_core.h"
#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <iconv.h>
#include <langinfo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

enum {
    MICROS_ICONV_SLOTS = 32,
};

struct micros_iconv_slot {
    bool in_use;
    uint32_t generation;
    struct micros_iconv_state state;
};

static struct micros_iconv_slot *ic_slots;

static iconv_t ic_encode_handle(size_t index, uint32_t gen)
{
    return (iconv_t)(((uintptr_t)gen << 8) | (uintptr_t)0x80U | (uintptr_t)(index + 1U));
}

static struct micros_iconv_slot *ic_lookup(iconv_t cd)
{
    uintptr_t raw = (uintptr_t)cd;
    size_t idx;

    if (ic_slots == NULL || cd == NULL || cd == (iconv_t)-1) {
        return NULL;
    }
    if ((raw & (uintptr_t)0x80U) == 0) {
        return NULL;
    }
    idx = (size_t)(raw & (uintptr_t)0x3fU);
    if (idx == 0 || idx > MICROS_ICONV_SLOTS) {
        return NULL;
    }
    --idx;
    if (!ic_slots[idx].in_use || ic_encode_handle(idx, ic_slots[idx].generation) != cd) {
        return NULL;
    }
    return &ic_slots[idx];
}

iconv_t iconv_open(const char *tocode, const char *fromcode)
{
    struct micros_iconv_state st;
    int rc;

    if (tocode != NULL && tocode[0] == '\0') {
        tocode = nl_langinfo(CODESET);
    }
    if (fromcode != NULL && fromcode[0] == '\0') {
        fromcode = nl_langinfo(CODESET);
    }
    rc = micros_iconv_open_core(tocode, fromcode, &st);

    if (rc != 0) {
        errno = rc;
        return (iconv_t)-1;
    }
    if (ic_slots == NULL) {
        ic_slots = (struct micros_iconv_slot *)calloc(
            MICROS_ICONV_SLOTS, sizeof(*ic_slots)
        );
        if (ic_slots == NULL) {
            errno = ENOMEM;
            return (iconv_t)-1;
        }
    }
    for (size_t i = 0; i < MICROS_ICONV_SLOTS; ++i) {
        if (!ic_slots[i].in_use) {
            ++ic_slots[i].generation;
            if (ic_slots[i].generation == 0) {
                ic_slots[i].generation = 1U;
            }
            ic_slots[i].in_use = true;
            ic_slots[i].state = st;
            return ic_encode_handle(i, ic_slots[i].generation);
        }
    }
    errno = EMFILE;
    return (iconv_t)-1;
}

size_t iconv(
    iconv_t cd,
    char **restrict inbuf,
    size_t *restrict inbytesleft,
    char **restrict outbuf,
    size_t *restrict outbytesleft
)
{
    struct micros_iconv_slot *slot = ic_lookup(cd);
    int err = 0;
    size_t rc;

    if (slot == NULL) {
        errno = EBADF;
        return (size_t)-1;
    }
    rc = micros_iconv_core(&slot->state, inbuf, inbytesleft, outbuf, outbytesleft, &err);
    if (rc == (size_t)-1 && err != 0) {
        errno = err;
    }
    return rc;
}

int iconv_close(iconv_t cd)
{
    struct micros_iconv_slot *slot = ic_lookup(cd);

    if (slot == NULL) {
        errno = EBADF;
        return -1;
    }
    slot->in_use = false;
    slot->state = (struct micros_iconv_state){0};
    return 0;
}
