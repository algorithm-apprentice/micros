#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int libb_base;
extern int libb_get_ctor_val(void);
extern int libb_add(int x);

static volatile int liba_saw_b = 0;
static volatile int liba_ctor_val = 0;
static void (*liba_fini_cb)(int tag) = NULL;

__attribute__((constructor, used)) static void liba_ctor(void)
{
    liba_saw_b = libb_get_ctor_val();
    liba_ctor_val = 3;
}

__attribute__((destructor, used)) static void liba_dtor(void)
{
    if (liba_fini_cb != NULL) {
        liba_fini_cb(1);
    }
}

void liba_set_fini_cb(void (*cb)(int tag))
{
    liba_fini_cb = cb;
}

int liba_get_saw_b(void)
{
    return liba_saw_b;
}

int liba_compute(int x)
{
    return libb_add(x) + libb_base + liba_ctor_val;
}

int liba_format_sum(int x)
{
    char *buf = (char *)malloc(64);
    int n;

    if (buf == NULL) {
        return -1;
    }
    n = snprintf(buf, 64, "sum=%d", libb_add(x));
    if (n <= 0 || (size_t)n != strlen(buf)) {
        free(buf);
        return -2;
    }
    free(buf);
    return n;
}

int poly_value(int x)
{
    return x * 2;
}

int shared_order_tag(void)
{
    return 1;
}

int liba_next_order_tag(void)
{
    int (*next_fn)(void) = (int (*)(void))dlsym(RTLD_NEXT, "shared_order_tag");

    return next_fn != NULL ? next_fn() : -1;
}
