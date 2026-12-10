#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_softfp_core.h"

#include <fenv.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

enum {
    MICROS_FENV_SLOTS = PTHREAD_THREADS_MAX,
};

_Static_assert(
    MICROS_FENV_SLOTS >= PTHREAD_THREADS_MAX,
    "fenv slot table must cover all pthread slots"
);

struct fenv_thread_slot {
    uint64_t thread_key;
    bool used;
    struct micros_fenv_state state;
};

const fenv_t __micros_fe_dfl_env = {
    .__round = FE_TONEAREST,
    .__excepts = 0,
};

static struct fenv_thread_slot fenv_slot0;
static struct fenv_thread_slot *fenv_extra_slots;

static uint64_t fenv_thread_key(void)
{
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->thread_key_hook != NULL) {
        return micros_posix_pthread_hooks->thread_key_hook();
    }
    return 0;
}

struct micros_fenv_state *micros_posix_fenv_current(void)
{
    uint64_t key = fenv_thread_key();
    size_t slot = (size_t)(key & 0xffU);
    struct fenv_thread_slot *entry = &fenv_slot0;

    if (slot > 0U && slot < MICROS_FENV_SLOTS) {
        struct fenv_thread_slot *table = __atomic_load_n(&fenv_extra_slots, __ATOMIC_ACQUIRE);

        if (table == NULL) {
            struct fenv_thread_slot *fresh = (struct fenv_thread_slot *)calloc(
                MICROS_FENV_SLOTS, sizeof(*fresh)
            );

            if (fresh != NULL) {
                struct fenv_thread_slot *expected = NULL;

                if (__atomic_compare_exchange_n(
                        &fenv_extra_slots, &expected, fresh, false,
                        __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
                    table = fresh;
                } else {
                    free(fresh);
                    table = expected;
                }
            }
        }
        if (table != NULL) {
            entry = &table[slot];
        }
    }
    if (!entry->used || entry->thread_key != key) {
        entry->used = true;
        entry->thread_key = key;
        entry->state.round = FE_TONEAREST;
        entry->state.excepts = 0;
    }
    return &entry->state;
}

int feclearexcept(int excepts)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if ((excepts & ~FE_ALL_EXCEPT) != 0) {
        return -1;
    }
    st->excepts &= ~(uint32_t)excepts;
    return 0;
}

int fegetexceptflag(fexcept_t *flagp, int excepts)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if (flagp == NULL || (excepts & ~FE_ALL_EXCEPT) != 0) {
        return -1;
    }
    *flagp = st->excepts & (uint32_t)excepts;
    return 0;
}

int feraiseexcept(int excepts)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if ((excepts & ~FE_ALL_EXCEPT) != 0) {
        return -1;
    }
    st->excepts |= (uint32_t)excepts;
    return 0;
}

int fesetexceptflag(const fexcept_t *flagp, int excepts)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if (flagp == NULL || (excepts & ~FE_ALL_EXCEPT) != 0) {
        return -1;
    }
    uint32_t mask = (uint32_t)excepts;

    st->excepts = (st->excepts & ~mask) | (*flagp & mask);
    return 0;
}

int fetestexcept(int excepts)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    return (int)(st->excepts & (uint32_t)(excepts & FE_ALL_EXCEPT));
}

int fegetround(void)
{
    return (int)micros_posix_fenv_current()->round;
}

int fesetround(int round)
{
    if (
        round != FE_TONEAREST
        && round != FE_TOWARDZERO
        && round != FE_DOWNWARD
        && round != FE_UPWARD
    ) {
        return -1;
    }
    micros_posix_fenv_current()->round = (uint32_t)round;
    return 0;
}

int fegetenv(fenv_t *envp)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if (envp == NULL) {
        return -1;
    }
    envp->__round = st->round;
    envp->__excepts = st->excepts;
    return 0;
}

int feholdexcept(fenv_t *envp)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if (envp == NULL) {
        return -1;
    }
    envp->__round = st->round;
    envp->__excepts = st->excepts;
    st->excepts = 0;
    return 0;
}

int fesetenv(const fenv_t *envp)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();

    if (envp == NULL) {
        return -1;
    }
    if (envp == FE_DFL_ENV) {
        st->round = FE_TONEAREST;
        st->excepts = 0;
        return 0;
    }
    if (
        envp->__round != FE_TONEAREST
        && envp->__round != FE_TOWARDZERO
        && envp->__round != FE_DOWNWARD
        && envp->__round != FE_UPWARD
    ) {
        return -1;
    }
    st->round = envp->__round;
    st->excepts = envp->__excepts & FE_ALL_EXCEPT;
    return 0;
}

int feupdateenv(const fenv_t *envp)
{
    struct micros_fenv_state *st = micros_posix_fenv_current();
    uint32_t saved;

    if (envp == NULL) {
        return -1;
    }
    saved = st->excepts;
    if (fesetenv(envp) != 0) {
        return -1;
    }
    st->excepts |= saved;
    return 0;
}
