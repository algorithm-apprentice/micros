#ifndef PLIBC_LIB_POSIX_XSI_EXT_CORE_H
#define PLIBC_LIB_POSIX_XSI_EXT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ---- 48-bit LCG (*rand48) ---- */
struct plibc_rand48_state {
    uint16_t x[3];
    uint16_t a[3];
    uint16_t c;
    uint16_t prev[3];
};

void plibc_rand48_init(struct plibc_rand48_state *st);
double plibc_erand48_core(struct plibc_rand48_state *st, unsigned short xsubi[3]);
long plibc_nrand48_core(struct plibc_rand48_state *st, unsigned short xsubi[3]);
long plibc_jrand48_core(struct plibc_rand48_state *st, unsigned short xsubi[3]);
void plibc_srand48_core(struct plibc_rand48_state *st, long seedval);
unsigned short *plibc_seed48_core(struct plibc_rand48_state *st, unsigned short seed16v[3]);
void plibc_lcong48_core(struct plibc_rand48_state *st, unsigned short param[7]);

/* ---- Additive feedback random() ---- */
struct plibc_random_state {
    uint8_t *buf;
    size_t size;
    int deg;
    int sep;
    int fptr;
    int rptr;
    uint8_t default_buf[128];
    bool initialized;
};

void plibc_srandom_core(struct plibc_random_state *rs, unsigned int seed);
long plibc_random_core(struct plibc_random_state *rs);
char *plibc_initstate_core(struct plibc_random_state *rs, unsigned int seed, char *state, size_t size);
char *plibc_setstate_core(struct plibc_random_state *rs, char *state);

/* ---- Radix-64 ---- */
long plibc_a64l_core(const char *s);
char *plibc_l64a_core(long value, char out[8]);

/* ---- Salted SHA-256 crypt ---- */
int plibc_crypt_core(const char *key, const char *salt, char *out, size_t out_cap);

/* ---- <libgen.h> ---- */
char *plibc_basename_core(char *path);
char *plibc_dirname_core(char *path);

/* ---- <search.h> ---- */
struct plibc_hsearch_entry {
    char *key;
    void *data;
};

struct plibc_hsearch_table {
    struct plibc_hsearch_entry *slots;
    size_t cap;
    size_t used;
};

int plibc_hcreate_core(struct plibc_hsearch_table *ht, size_t nel);
void plibc_hdestroy_core(struct plibc_hsearch_table *ht);
struct plibc_hsearch_entry *plibc_hsearch_core(
    struct plibc_hsearch_table *ht,
    struct plibc_hsearch_entry item,
    bool enter
);

void plibc_insque_core(void *element, void *pred);
void plibc_remque_core(void *element);
void *plibc_lfind_core(
    const void *key,
    const void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
);
void *plibc_lsearch_core(
    const void *key,
    void *base,
    size_t *nelp,
    size_t width,
    int (*compar)(const void *, const void *)
);
void *plibc_tsearch_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
);
void *plibc_tfind_core(
    const void *key,
    void *const *rootp,
    int (*compar)(const void *, const void *)
);
void *plibc_tdelete_core(
    const void *key,
    void **rootp,
    int (*compar)(const void *, const void *)
);
void plibc_twalk_core(
    const void *root,
    void (*action)(const void *, int, int, void *),
    void *ctx
);

/* ---- <fmtmsg.h> ---- */
int plibc_fmtmsg_format(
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
char *plibc_strptime_core(const char *buf, const char *format, struct tm *tm);

/* ---- <math.h> Bessel ---- */
double plibc_j0_core(double x);
double plibc_j1_core(double x);
double plibc_jn_core(int n, double x);
double plibc_y0_core(double x);
double plibc_y1_core(double x);
double plibc_yn_core(int n, double x);

/* ---- Misc XSI ---- */
void plibc_swab_core(const void *src, void *dest, ptrdiff_t nbytes);
int plibc_ffsl_core(long value);
int plibc_ffsll_core(long long value);

#endif
