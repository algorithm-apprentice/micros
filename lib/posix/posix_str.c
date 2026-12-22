#include "lib/posix/posix_core.h"

static bool ps_isspace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int ps_digit_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'z') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'Z') {
        return 10 + (c - 'A');
    }
    return -1;
}

static unsigned long long ps_parse_uint(
    const char *nptr,
    char **endptr,
    int base,
    bool is_signed,
    bool *neg_out,
    bool *overflow_out,
    int *err_out
)
{
    const char *p = nptr;
    bool neg = false;
    bool any = false;
    bool overflow = false;
    unsigned long long acc = 0;
    unsigned long long cutoff;
    unsigned long long cutlim;

    *neg_out = false;
    *overflow_out = false;
    if (err_out != NULL) {
        *err_out = 0;
    }
    if (base != 0 && (base < 2 || base > 36)) {
        if (endptr != NULL) {
            *endptr = (char *)nptr;
        }
        if (err_out != NULL) {
            *err_out = PLIBC_EINVAL;
        }
        return 0;
    }
    while (ps_isspace(*p)) {
        ++p;
    }
    if (*p == '-') {
        neg = true;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        if (ps_digit_value(p[2]) >= 0 && ps_digit_value(p[2]) < 16) {
            p += 2;
            base = 16;
        }
    }
    if (base == 0) {
        base = (*p == '0') ? 8 : 10;
    }
    if (is_signed) {
        unsigned long long lim = neg
            ? ((unsigned long long)INT64_MAX + 1ULL)
            : (unsigned long long)INT64_MAX;
        cutoff = lim / (unsigned long long)base;
        cutlim = lim % (unsigned long long)base;
    } else {
        cutoff = UINT64_MAX / (unsigned long long)base;
        cutlim = UINT64_MAX % (unsigned long long)base;
    }
    for (;;) {
        int d = ps_digit_value(*p);

        if (d < 0 || d >= base) {
            break;
        }
        any = true;
        if (!overflow) {
            if (acc > cutoff || (acc == cutoff && (unsigned long long)d > cutlim)) {
                overflow = true;
            } else {
                acc = acc * (unsigned long long)base + (unsigned long long)d;
            }
        }
        ++p;
    }
    if (endptr != NULL) {
        *endptr = (char *)(any ? p : nptr);
    }
    *neg_out = neg;
    *overflow_out = overflow;
    if (overflow && err_out != NULL) {
        *err_out = PLIBC_ERANGE;
    }
    return acc;
}

long long plibc_strtoll(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
)
{
    bool neg = false;
    bool overflow = false;
    unsigned long long val = ps_parse_uint(nptr, endptr, base, true, &neg, &overflow, err_out);

    if (overflow) {
        return neg ? INT64_MIN : INT64_MAX;
    }
    if (neg) {
        if (val == (unsigned long long)INT64_MAX + 1ULL) {
            return INT64_MIN;
        }
        return -(long long)val;
    }
    return (long long)val;
}

unsigned long long plibc_strtoull(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
)
{
    bool neg = false;
    bool overflow = false;
    unsigned long long val = ps_parse_uint(nptr, endptr, base, false, &neg, &overflow, err_out);

    if (overflow) {
        return UINT64_MAX;
    }
    return neg ? (0ULL - val) : val;
}

long plibc_strtol(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
)
{
    return (long)plibc_strtoll(nptr, endptr, base, err_out);
}

unsigned long plibc_strtoul(
    const char *restrict nptr,
    char **restrict endptr,
    int base,
    int *err_out
)
{
    return (unsigned long)plibc_strtoull(nptr, endptr, base, err_out);
}

static void ps_swap_bytes(uint8_t *a, uint8_t *b, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        uint8_t tmp = a[i];

        a[i] = b[i];
        b[i] = tmp;
    }
}

static void ps_sift_down_r(
    uint8_t *arr,
    size_t start,
    size_t end,
    size_t size,
    int (*compar)(const void *, const void *, void *),
    void *arg
)
{
    size_t root = start;

    while (root * 2U + 1U <= end) {
        size_t child = root * 2U + 1U;
        size_t swap_idx = root;

        if (compar(arr + swap_idx * size, arr + child * size, arg) < 0) {
            swap_idx = child;
        }
        if (child + 1U <= end && compar(arr + swap_idx * size, arr + (child + 1U) * size, arg) < 0) {
            swap_idx = child + 1U;
        }
        if (swap_idx == root) {
            return;
        }
        ps_swap_bytes(arr + root * size, arr + swap_idx * size, size);
        root = swap_idx;
    }
}

/* Iterative O(n log n) heapsort with O(1) stack space and user context. */
void plibc_qsort_r(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *, void *),
    void *arg
)
{
    uint8_t *arr = (uint8_t *)base;

    if (arr == NULL || compar == NULL || nmemb < 2U || size == 0) {
        return;
    }
    for (size_t i = nmemb / 2U; i > 0; --i) {
        ps_sift_down_r(arr, i - 1U, nmemb - 1U, size, compar, arg);
    }
    for (size_t end = nmemb - 1U; end > 0; --end) {
        ps_swap_bytes(arr, arr + end * size, size);
        ps_sift_down_r(arr, 0, end - 1U, size, compar, arg);
    }
}

static int ps_qsort_adapt(const void *a, const void *b, void *ctx)
{
    int (*compar)(const void *, const void *) = *(int (**)(const void *, const void *))ctx;

    return compar(a, b);
}

/* Iterative O(n log n) heapsort with O(1) stack space. */
void plibc_qsort(
    void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
)
{
    if (compar == NULL) {
        return;
    }
    plibc_qsort_r(base, nmemb, size, ps_qsort_adapt, (void *)&compar);
}

void *plibc_bsearch(
    const void *key,
    const void *base,
    size_t nmemb,
    size_t size,
    int (*compar)(const void *, const void *)
)
{
    const uint8_t *arr = (const uint8_t *)base;
    size_t lo = 0;
    size_t hi = nmemb;

    if (key == NULL || arr == NULL || compar == NULL || size == 0) {
        return NULL;
    }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        const void *elem = arr + mid * size;
        int cmp = compar(key, elem);

        if (cmp == 0) {
            return (void *)elem;
        }
        if (cmp < 0) {
            hi = mid;
        } else {
            lo = mid + 1U;
        }
    }
    return NULL;
}

static int ps_ascii_tolower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (int)(c + ('a' - 'A')) : (int)c;
}

char *plibc_strcasestr(const char *haystack, const char *needle)
{
    if (haystack == NULL || needle == NULL) {
        return NULL;
    }
    if (needle[0] == '\0') {
        return (char *)(uintptr_t)haystack;
    }
    for (const char *h = haystack; *h != '\0'; ++h) {
        size_t i = 0U;

        while (
            needle[i] != '\0'
            && h[i] != '\0'
            && ps_ascii_tolower((unsigned char)h[i]) == ps_ascii_tolower((unsigned char)needle[i])
        ) {
            ++i;
        }
        if (needle[i] == '\0') {
            return (char *)(uintptr_t)h;
        }
    }
    return NULL;
}

int plibc_getopt(
    int argc,
    char *const argv[],
    const char *optstring,
    struct plibc_getopt_state *state
)
{
    const char *arg;
    char opt;
    const char *spec;

    if (state == NULL || optstring == NULL || argv == NULL) {
        return -1;
    }
    state->optarg = NULL;
    if (state->optind <= 0) {
        state->optind = 1;
        state->subind = 0;
        state->last_optind = 0;
        state->last_arg = NULL;
    }
    if (state->optind >= argc || argv[state->optind] == NULL) {
        state->subind = 0;
        state->last_optind = 0;
        state->last_arg = NULL;
        return -1;
    }
    arg = argv[state->optind];
    if (state->subind != 0 && (state->optind != state->last_optind || arg != state->last_arg)) {
        state->subind = 0;
    }
    if (state->subind == 0) {
        if (arg[0] != '-' || arg[1] == '\0') {
            return -1;
        }
        if (arg[1] == '-' && arg[2] == '\0') {
            ++state->optind;
            return -1;
        }
        state->subind = 1;
    }
    opt = arg[state->subind++];
    if (arg[state->subind] == '\0') {
        ++state->optind;
        state->subind = 0;
        state->last_optind = 0;
        state->last_arg = NULL;
    } else {
        state->last_optind = state->optind;
        state->last_arg = arg;
    }
    if (opt == ':') {
        state->optopt = (int)(unsigned char)opt;
        return '?';
    }
    spec = optstring;
    if (*spec == ':') {
        ++spec;
    }
    while (*spec != '\0' && *spec != opt) {
        ++spec;
    }
    if (*spec == '\0') {
        state->optopt = (int)(unsigned char)opt;
        return '?';
    }
    if (spec[1] == ':') {
        if (state->subind != 0) {
            state->optarg = (char *)(arg + state->subind);
            ++state->optind;
            state->subind = 0;
            state->last_optind = 0;
            state->last_arg = NULL;
        } else if (state->optind < argc && argv[state->optind] != NULL) {
            state->optarg = argv[state->optind++];
        } else {
            state->optopt = (int)(unsigned char)opt;
            return optstring[0] == ':' ? ':' : '?';
        }
    }
    return (int)(unsigned char)opt;
}

static bool ps_append_component(
    char *out,
    size_t out_size,
    size_t *len,
    const char *comp,
    size_t comp_len
)
{
    if (comp_len == 0 || (comp_len == 1 && comp[0] == '.')) {
        return true;
    }
    if (comp_len == 2 && comp[0] == '.' && comp[1] == '.') {
        if (*len > 1) {
            while (*len > 1 && out[*len - 1] != '/') {
                --(*len);
            }
            if (*len > 1) {
                --(*len);
            }
            out[*len] = '\0';
        }
        return true;
    }
    if (*len > 1) {
        if (*len + 1 >= out_size) {
            return false;
        }
        out[(*len)++] = '/';
    }
    if (*len + comp_len >= out_size) {
        return false;
    }
    for (size_t i = 0; i < comp_len; ++i) {
        out[(*len)++] = comp[i];
    }
    out[*len] = '\0';
    return true;
}

bool plibc_normalize_path(
    const char *base_cwd,
    const char *path,
    char *out,
    size_t out_size
)
{
    size_t len = 1;
    const char *p;

    if (path == NULL || out == NULL || out_size < 2 || path[0] == '\0') {
        return false;
    }
    out[0] = '/';
    out[1] = '\0';
    if (path[0] != '/' && base_cwd != NULL && base_cwd[0] == '/') {
        const char *b = base_cwd;

        while (*b != '\0') {
            const char *start;

            while (*b == '/') {
                ++b;
            }
            start = b;
            while (*b != '\0' && *b != '/') {
                ++b;
            }
            if (!ps_append_component(out, out_size, &len, start, (size_t)(b - start))) {
                return false;
            }
        }
    }
    p = path;
    while (*p != '\0') {
        const char *start;

        while (*p == '/') {
            ++p;
        }
        start = p;
        while (*p != '\0' && *p != '/') {
            ++p;
        }
        if (!ps_append_component(out, out_size, &len, start, (size_t)(p - start))) {
            return false;
        }
    }
    return true;
}

bool plibc_parse_shebang(
    const char *buf,
    size_t len,
    bool truncated,
    char *interp,
    size_t interp_cap,
    char *arg,
    size_t arg_cap,
    bool *has_arg
)
{
    size_t line_end = 0;
    bool found_nl = false;
    size_t pos = 2;
    size_t interp_start;
    size_t interp_len;
    size_t arg_start;
    size_t arg_end;
    size_t arg_len;

    if (
        buf == NULL || interp == NULL || interp_cap < 2U
        || arg == NULL || arg_cap < 1U || has_arg == NULL
    ) {
        return false;
    }
    *has_arg = false;
    interp[0] = '\0';
    arg[0] = '\0';
    if (len < 3U || buf[0] != '#' || buf[1] != '!') {
        return false;
    }
    for (size_t i = 2U; i < len; ++i) {
        if (buf[i] == '\0') {
            return false;
        }
        if (buf[i] == '\n') {
            line_end = i;
            found_nl = true;
            break;
        }
    }
    if (!found_nl) {
        if (truncated) {
            return false;
        }
        line_end = len;
    }
    if (line_end > 2U && buf[line_end - 1U] == '\r') {
        --line_end;
    }
    while (pos < line_end && (buf[pos] == ' ' || buf[pos] == '\t')) {
        ++pos;
    }
    interp_start = pos;
    while (pos < line_end && buf[pos] != ' ' && buf[pos] != '\t') {
        ++pos;
    }
    interp_len = pos - interp_start;
    if (interp_len == 0U || interp_len >= interp_cap) {
        return false;
    }
    for (size_t i = 0U; i < interp_len; ++i) {
        interp[i] = buf[interp_start + i];
    }
    interp[interp_len] = '\0';

    while (pos < line_end && (buf[pos] == ' ' || buf[pos] == '\t')) {
        ++pos;
    }
    arg_start = pos;
    arg_end = line_end;
    while (arg_end > arg_start && (buf[arg_end - 1U] == ' ' || buf[arg_end - 1U] == '\t')) {
        --arg_end;
    }
    arg_len = arg_end - arg_start;
    if (arg_len > 0U) {
        if (arg_len >= arg_cap) {
            return false;
        }
        for (size_t i = 0U; i < arg_len; ++i) {
            arg[i] = buf[arg_start + i];
        }
        arg[arg_len] = '\0';
        *has_arg = true;
    }
    return true;
}

uint64_t plibc_q16_to_f64_bits(uint32_t fixed)
{
    unsigned int msb;
    uint64_t exp;
    uint64_t frac;

    if (fixed == 0) {
        return 0;
    }
    msb = 31U;
    while ((fixed & (UINT32_C(1) << msb)) == 0) {
        --msb;
    }
    exp = (uint64_t)(1007U + msb);
    frac = ((uint64_t)(fixed & ((UINT32_C(1) << msb) - 1U))) << (52U - msb);
    return (exp << 52) | frac;
}
