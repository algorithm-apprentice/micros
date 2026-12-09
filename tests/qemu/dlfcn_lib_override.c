#include <dlfcn.h>
#include <stddef.h>

typedef int (*poly_fn_t)(int);
typedef size_t (*strlen_fn_t)(const char *);

int poly_value(int x)
{
    poly_fn_t next_fn = (poly_fn_t)dlsym(RTLD_NEXT, "poly_value");

    if (next_fn == NULL) {
        return -1;
    }
    return next_fn(x) + 10;
}

size_t override_strlen(const char *s)
{
    strlen_fn_t next_strlen = (strlen_fn_t)dlsym(RTLD_NEXT, "strlen");

    if (next_strlen == NULL) {
        return 0;
    }
    return next_strlen(s);
}
