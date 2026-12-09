#include <stddef.h>

int libb_base = 100;
static volatile int libb_ctor_val = 0;
static void (*libb_fini_cb)(int tag) = NULL;

__attribute__((constructor, used)) static void libb_ctor(void)
{
    libb_ctor_val = 7;
}

__attribute__((destructor, used)) static void libb_dtor(void)
{
    if (libb_fini_cb != NULL) {
        libb_fini_cb(2);
    }
}

void libb_set_fini_cb(void (*cb)(int tag))
{
    libb_fini_cb = cb;
}

int libb_get_ctor_val(void)
{
    return libb_ctor_val;
}

int libb_add(int x)
{
    return x + libb_base + libb_ctor_val;
}

int shared_order_tag(void)
{
    return 2;
}
