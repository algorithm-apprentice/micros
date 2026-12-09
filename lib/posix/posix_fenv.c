#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_softfp_core.h"

#include <fenv.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_FENV_SLOTS = 16,
};

struct fenv_thread_slot {
    uint64_t thread_key;
    bool used;
    struct micros_fenv_state state;
};

const fenv_t __micros_fe_dfl_env = {
    .__round = FE_TONEAREST,
    .__excepts = 0,
};

static struct fenv_thread_slot fenv_slots[MICROS_FENV_SLOTS];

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
    struct fenv_thread_slot *free_slot = NULL;
    struct fenv_thread_slot *reclaim_slot = NULL;

    for (size_t i = 0; i < MICROS_FENV_SLOTS; ++i) {
        if (fenv_slots[i].used && fenv_slots[i].thread_key == key) {
            return &fenv_slots[i].state;
        }
        if (!fenv_slots[i].used && free_slot == NULL) {
            free_slot = &fenv_slots[i];
        } else if (
            fenv_slots[i].used
            && fenv_slots[i].thread_key != 0
            && fenv_slots[i].state.round == FE_TONEAREST
            && fenv_slots[i].state.excepts == 0
            && reclaim_slot == NULL
        ) {
            reclaim_slot = &fenv_slots[i];
        }
    }
    struct fenv_thread_slot *chosen = free_slot != NULL
        ? free_slot
        : (reclaim_slot != NULL ? reclaim_slot : &fenv_slots[MICROS_FENV_SLOTS - 1]);

    chosen->used = true;
    chosen->thread_key = key;
    chosen->state.round = FE_TONEAREST;
    chosen->state.excepts = 0;
    return &chosen->state;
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
