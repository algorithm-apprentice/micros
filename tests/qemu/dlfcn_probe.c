#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef size_t (*strlen_fn_t)(const char *);
typedef int (*int_void_fn_t)(void);
typedef int (*int_int_fn_t)(int);
typedef void (*set_cb_fn_t)(void (*)(int));

static int g_dtor_log[4];
static int g_dtor_len = 0;
static void *g_reentrant_close_handle = NULL;
static int_int_fn_t g_reentrant_b_add = NULL;
static int g_reentrant_b_result = 0;
static int_int_fn_t g_reentrant_a_compute = NULL;
static int g_dtor_dladdr_ok = 0;

static void record_dtor(int tag)
{
    if (tag == 1 && g_reentrant_close_handle != NULL) {
        void *h = g_reentrant_close_handle;

        g_reentrant_close_handle = NULL;
        /* dladdr() inside libdl_a's destructor (DL_OBJ_UNLOADING) must still resolve liba_compute! */
        if (g_reentrant_a_compute != NULL) {
            Dl_info_t dinfo;

            if (dladdr((void *)(uintptr_t)g_reentrant_a_compute, &dinfo) != 0
                && dinfo.dli_sname != NULL && strcmp(dinfo.dli_sname, "liba_compute") == 0) {
                g_dtor_dladdr_ok = 1;
            }
        }
        /* Re-entrant dlclose() inside libdl_a's destructor must NOT unmap its dep libdl_b! */
        (void)dlclose(h);
        if (g_reentrant_b_add != NULL) {
            g_reentrant_b_result = g_reentrant_b_add(1);
        }
    }
    if (g_dtor_len < 4) {
        g_dtor_log[g_dtor_len++] = tag;
    }
}

static void *err_worker_thread(void *arg)
{
    int *ok = (int *)arg;
    void *h;
    char *e1;
    char *e2;

    *ok = 0;
    if (dlerror() != NULL) {
        return NULL;
    }
    h = dlopen("/lib/no_such_thread_lib.so", RTLD_NOW);
    e1 = dlerror();
    e2 = dlerror();
    if (h == NULL && e1 != NULL && e1[0] != '\0' && e2 == NULL) {
        *ok = 1;
    }
    return NULL;
}

static int check_errors_and_main_handle(void)
{
    void *h;
    char *err;
    strlen_fn_t sl;

    if (dlerror() != NULL) return 1;
    if (dlopen("/lib/libdl_a.so", 0) != NULL) return 2;
    err = dlerror();
    if (err == NULL || err[0] == '\0' || dlerror() != NULL) return 3;

    if (dlopen("/lib/libdl_a.so", RTLD_LAZY | RTLD_NOW) != NULL || dlerror() == NULL) return 4;
    if (dlopen("/lib/does_not_exist.so", RTLD_NOW) != NULL || dlerror() == NULL) return 5;
    if (dlopen("", RTLD_NOW) != NULL || dlerror() == NULL) return 6;
    if (dlopen("/etc/motd", RTLD_NOW) != NULL || dlerror() == NULL) return 11;

    h = dlopen(NULL, RTLD_NOW);
    if (h == NULL || dlerror() != NULL) return 7;
    sl = (strlen_fn_t)dlsym(h, "strlen");
    if (sl == NULL || sl("posix2024") != 9U) return 8;
    if (dlsym(RTLD_DEFAULT, "snprintf") == NULL) return 9;
    if (dlclose(h) != 0) return 10;
    return 0;
}

static int check_deps_ctors_dtors_and_promotion(void)
{
    void *ha;
    void *ha2;
    int_void_fn_t saw_b;
    int_int_fn_t compute;
    int_int_fn_t fmt_sum;
    int_int_fn_t b_add;
    set_cb_fn_t set_a_cb;
    set_cb_fn_t set_b_cb;

    g_dtor_len = 0;
    memset(g_dtor_log, 0, sizeof(g_dtor_log));

    ha = dlopen("/lib/libdl_a.so", RTLD_NOW | RTLD_LOCAL);
    if (ha == NULL) return 20;

    /* RTLD_LOCAL must not leak symbols into RTLD_DEFAULT. */
    if (dlsym(RTLD_DEFAULT, "liba_compute") != NULL || dlerror() == NULL) return 21;

    saw_b = (int_void_fn_t)dlsym(ha, "liba_get_saw_b");
    compute = (int_int_fn_t)dlsym(ha, "liba_compute");
    fmt_sum = (int_int_fn_t)dlsym(ha, "liba_format_sum");
    b_add = (int_int_fn_t)dlsym(ha, "libb_add");
    set_a_cb = (set_cb_fn_t)dlsym(ha, "liba_set_fini_cb");
    set_b_cb = (set_cb_fn_t)dlsym(ha, "libb_set_fini_cb");
    if (!saw_b || !compute || !fmt_sum || !b_add || !set_a_cb || !set_b_cb) return 22;

    /* libdl_b ctor (=7) must have run before libdl_a ctor. */
    if (saw_b() != 7) return 23;
    /* libb_add(5) = 5+100+7 = 112; liba_compute(5) = 112 + 100 + 3 = 215. */
    if (b_add(5) != 112 || compute(5) != 215) return 24;
    /* liba_format_sum(12): "sum=119" -> length 7, exercising malloc/snprintf/strlen/free in .so. */
    if (fmt_sum(12) != 7) return 25;

    /* Deduplicate via /lib search path and promote RTLD_LOCAL -> RTLD_GLOBAL. */
    ha2 = dlopen("libdl_a.so", RTLD_LAZY | RTLD_GLOBAL);
    if (ha2 != ha) return 26;
    if (dlsym(RTLD_DEFAULT, "liba_compute") != (void *)compute) return 27;

    /* Verify dladdr() on .so function, interior offset, base header, libc export, NULL/stack,
     * and non-mutation of dlerror(). */
    {
        Dl_info_t info;
        Dl_info_t info_base;
        int local_var = 0;

        if (dladdr((void *)(uintptr_t)compute, &info) == 0
            || info.dli_fname == NULL || strstr(info.dli_fname, "libdl_a.so") == NULL
            || info.dli_fbase == NULL
            || info.dli_sname == NULL || strcmp(info.dli_sname, "liba_compute") != 0
            || info.dli_saddr != (void *)(uintptr_t)compute) {
            return 270;
        }
        if (dladdr((const void *)((uintptr_t)compute + 4U), &info) == 0
            || info.dli_sname == NULL || strcmp(info.dli_sname, "liba_compute") != 0
            || info.dli_saddr != (void *)(uintptr_t)compute) {
            return 271;
        }
        if (dladdr(info.dli_fbase, &info_base) == 0
            || info_base.dli_fbase != info.dli_fbase
            || info_base.dli_sname != NULL || info_base.dli_saddr != NULL) {
            return 272;
        }
        if (dladdr((void *)(uintptr_t)strlen, &info) == 0
            || info.dli_sname == NULL || strcmp(info.dli_sname, "strlen") != 0
            || info.dli_saddr != (void *)(uintptr_t)strlen) {
            return 273;
        }
        if (dladdr(NULL, &info) != 0 || dladdr(&local_var, &info) != 0
            || dladdr((void *)(uintptr_t)0x4001e000ULL, &info) != 0) {
            return 274;
        }
        /* dladdr() must NOT clear or overwrite pending dlerror(). */
        if (dlsym(ha, "no_such_dladdr_sym") != NULL) return 275;
        if (dladdr(NULL, &info) != 0) return 276;
        if (dlerror() == NULL || dlerror() != NULL) return 277;
    }

    /* Verify BFS global search_order: libdl_a (1) precedes DT_NEEDED libdl_b (2) in RTLD_DEFAULT & RTLD_NEXT. */
    {
        int_void_fn_t def_tag = (int_void_fn_t)dlsym(RTLD_DEFAULT, "shared_order_tag");
        int_void_fn_t next_tag = (int_void_fn_t)dlsym(ha, "liba_next_order_tag");

        if (def_tag == NULL || next_tag == NULL || def_tag() != 1 || next_tag() != 2) {
            return 33;
        }
    }

    /* Verify forged 64-bit handles with high/extra bits are rejected cleanly. */
    {
        void *forged_hi = (void *)((uintptr_t)ha | ((uintptr_t)0xdeadU << 40));
        void *forged_lo = (void *)((uintptr_t)ha | (uintptr_t)0x80U);

        if (dlsym(forged_hi, "liba_compute") != NULL || dlerror() == NULL) return 34;
        if (dlclose(forged_lo) != -1 || dlerror() == NULL) return 35;
    }

    /* Verify fork() child can call into already-loaded shared object cleanly. */
    {
        pid_t pid;

        fflush(stdout);
        fflush(stderr);
        pid = fork();
        if (pid < 0) return 36;
        if (pid == 0) {
            _exit(compute(5) == 215 ? 0 : 77);
        }
        {
            int st = 0;

            while (waitpid(pid, &st, 0) < 0) {}
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return 37;
        }
    }

    /* Open an unrelated helper library to test re-entrant dlclose() inside libdl_a's destructor. */
    g_reentrant_close_handle = dlopen("libdl_override.so", RTLD_NOW | RTLD_LOCAL);
    if (g_reentrant_close_handle == NULL) return 38;
    g_reentrant_b_add = b_add;
    g_reentrant_b_result = 0;
    g_reentrant_a_compute = compute;
    g_dtor_dladdr_ok = 0;

    set_a_cb(record_dtor);
    set_b_cb(record_dtor);

    /* First dlclose drops refcount 2->1: destructors must not run yet. */
    if (dlclose(ha2) != 0 || g_dtor_len != 0) return 28;
    /* Second dlclose drops refcount 1->0: libdl_a dtor (1, calling re-entrant dlclose + libb_add) then libdl_b dtor (2). */
    if (dlclose(ha) != 0) return 29;
    if (g_dtor_len != 2 || g_dtor_log[0] != 1 || g_dtor_log[1] != 2
        || g_reentrant_b_result != 108 || g_dtor_dladdr_ok != 1) return 30;

    /* Stale handle must be rejected cleanly and unmapped symbol no longer resolves via dladdr(). */
    {
        Dl_info_t gone;

        if (dladdr((void *)(uintptr_t)compute, &gone) != 0) return 320;
    }
    if (dlsym(ha, "liba_compute") != NULL || dlerror() == NULL) return 31;
    if (dlclose(ha) != -1 || dlerror() == NULL) return 32;
    return 0;
}

static int check_rtld_next_and_thread_dlerror(void)
{
    void *ho;
    void *ha;
    int_int_fn_t poly;
    strlen_fn_t ov_sl;
    pthread_t th;
    int worker_ok = 0;

    /* Load override FIRST (RTLD_GLOBAL), then libdl_a SECOND (RTLD_GLOBAL). */
    ho = dlopen("libdl_override.so", RTLD_NOW | RTLD_GLOBAL);
    ha = dlopen("libdl_a.so", RTLD_NOW | RTLD_GLOBAL);
    if (ho == NULL || ha == NULL) return 40;

    poly = (int_int_fn_t)dlsym(RTLD_DEFAULT, "poly_value");
    ov_sl = (strlen_fn_t)dlsym(ho, "override_strlen");
    if (poly == NULL || ov_sl == NULL) return 41;
    /* poly_value(7) -> override delegates via RTLD_NEXT to libdl_a (7*2) + 10 = 24. */
    if (poly(7) != 24) return 42;
    /* override_strlen delegates via RTLD_NEXT to libc strlen. */
    if (ov_sl("micros") != 6U) return 43;

    /* Thread-local dlerror isolation AND continuity across first pthread_create(). */
    (void)dlerror();
    if (dlopen("/lib/pre_thread_missing.so", RTLD_NOW) != NULL) return 44;
    if (pthread_create(&th, NULL, err_worker_thread, &worker_ok) != 0) return 44;
    if (pthread_join(th, NULL) != 0 || worker_ok != 1) return 45;
    {
        char *main_err = dlerror();

        if (main_err == NULL || strstr(main_err, "pre_thread_missing.so") == NULL || dlerror() != NULL) {
            return 46;
        }
    }

    if (dlclose(ha) != 0 || dlclose(ho) != 0) return 47;
    return 0;
}

int main(void)
{
    int rc;

    rc = check_errors_and_main_handle();
    if (rc != 0) {
        fprintf(stderr, "dlfcn_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_deps_ctors_dtors_and_promotion();
    if (rc != 0) {
        fprintf(stderr, "dlfcn_probe step %d failed\n", rc);
        return 1;
    }
    rc = check_rtld_next_and_thread_dlerror();
    if (rc != 0) {
        fprintf(stderr, "dlfcn_probe step %d failed\n", rc);
        return 1;
    }
    printf("MICROS_POSIX_DLFCN_PROBE_PASS\n");
    fflush(stdout);
    return 0;
}
