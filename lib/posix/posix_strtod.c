#include "lib/posix/posix_fpfmt_core.h"
#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

double strtod(const char *restrict nptr, char **restrict endptr)
{
    const char *end = NULL;
    bool erange = false;
    uint64_t bits = micros_fpfmt_strtod_bits(nptr, &end, &erange, micros_posix_fenv_current());
    double out;

    if (endptr != NULL) {
        *endptr = (char *)end;
    }
    if (erange) {
        errno = ERANGE;
    }
    memcpy(&out, &bits, sizeof(out));
    return out;
}

float strtof(const char *restrict nptr, char **restrict endptr)
{
    const char *end = NULL;
    bool erange = false;
    uint32_t bits = micros_fpfmt_strtof_bits(nptr, &end, &erange, micros_posix_fenv_current());
    float out;

    if (endptr != NULL) {
        *endptr = (char *)end;
    }
    if (erange) {
        errno = ERANGE;
    }
    memcpy(&out, &bits, sizeof(out));
    return out;
}

long double strtold(const char *restrict nptr, char **restrict endptr)
{
    return (long double)strtod(nptr, endptr);
}

double atof(const char *nptr)
{
    return strtod(nptr, NULL);
}
