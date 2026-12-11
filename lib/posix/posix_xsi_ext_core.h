#ifndef MICROS_LIB_POSIX_XSI_EXT_CORE_H
#define MICROS_LIB_POSIX_XSI_EXT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ---- 48-bit LCG (*rand48) ---- */
struct micros_rand48_state {
    uint16_t x[3];
    uint16_t a[3];
    uint16_t c;
    uint16_t prev[3];
};

void micros_rand48_init(struct micros_rand48_state *st);
double micros_erand48_core(struct micros_rand48_state *st, unsigned short xsubi[3]);
long micros_nrand48_core(struct micros_rand48_state *st, unsigned short xsubi[3]);
long micros_jrand48_core(struct micros_rand48_state *st, unsigned short xsubi[3]);
void micros_srand48_core(struct micros_rand48_state *st, long seedval);
unsigned short *micros_seed48_core(struct micros_rand48_state *st, unsigned short seed16v[3]);
void micros_lcong48_core(struct micros_rand48_state *st, unsigned short param[7]);

/* ---- Additive feedback random() ---- */
struct micros_random_state {
    uint8_t *buf;
    size_t size;
    int deg;
    int sep;
    int fptr;
    int rptr;
    uint8_t default_buf[128];
    bool initialized;
};

void micros_srandom_core(struct micros_random_state *rs, unsigned int seed);
long micros_random_core(struct micros_random_state *rs);
char *micros_initstate_core(struct micros_random_state *rs, unsigned int seed, char *state, size_t size);
char *micros_setstate_core(struct micros_random_state *rs, char *state);

/* ---- Radix-64 ---- */
long micros_a64l_core(const char *s);
char *micros_l64a_core(long value, char out[8]);

/* ---- Salted SHA-256 crypt ---- */
int micros_crypt_core(const char *key, const char *salt, char *out, size_t out_cap);

/* ---- <libgen.h> ---- */
char *micros_basename_core(char *path);
char *micros_dirname_core(char *path);

/* ---- <search.h> ---- */
struct micros_hsearch_entry {
    char *key;
    void *data;
};

struct micros_hsearch_table {
    struct micros_hsearch_entry *slots;
    size_t cap;
    size_t used;
};

int micros_hcreate_core(struct micros_hsearch_table *ht, size_t nel);
void micros_hdestroy_core(struct micros_hsearch_table *ht);
struct micros_hsearch_entry *micros_hsearch_core(
    struct micros_hsearch_table *ht,
    struct micros_hsearch_entry item,
    bool enter
);

void micros_insque_core(void *element, void *pred);
void micros_remque_core(void *element);
void *micros_lfind_core(
    const void *key,
    const void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
);
void *micros_lsearch_core(
    const void *key,
    void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
);
void *micros_tsearch_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
);
void *micros_tfind_core(
    const void *key,
    void *const *rootp,
    int (*compar)(const void *, const void *)
);
void *micros_tdelete_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
);
void micros_twalk_core(
    const void *root,
    void (*action)(const void *, int, int, void *),
    void *ctx
);

/* ---- <fmtmsg.h> ---- */
int micros_fmtmsg_format(
    const char *label,
    int severity,
    const char *text,
    const char *action,
    const char *tag,
    const char *msgverb_env,
    const char *sev_level_env,
    char *out,
    size_t out_cap
);

/* ---- <time.h> strptime ---- */
char *micros_strptime_core(const char *buf, const char *format, struct tm *tm);

/* ---- <math.h> Bessel ---- */
double micros_j0_core(double x);
double micros_j1_core(double x);
double micros_jn_core(int n, double x);
double micros_y0_core(double x);
double micros_y1_core(double x);
double micros_yn_core(int n, double x);

/* ---- Misc XSI ---- */
void micros_swab_core(const void *src, void *dest, ptrdiff_t nbytes);
int micros_ffsl_core(long value);
int micros_ffsll_core(long long value);

#endif
