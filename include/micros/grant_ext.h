#ifndef MICROS_GRANT_EXT_H
#define MICROS_GRANT_EXT_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"

typedef uint64_t micros_grant_ext_t;

enum {
    MICROS_GRANT_EXT_ABI_VERSION = 1,
    MICROS_GRANT_EXT_CAPACITY = 64,
    MICROS_GRANT_EXT_SLOT_BITS = 6,
    MICROS_GRANT_EXT_MAX_DEPTH = 5,
    MICROS_GRANT_EXT_VECT_MAX = 8,
};

#define MICROS_GRANT_EXT_TAG (UINT64_C(1) << 32)
#define MICROS_GRANT_EXT_GENERATION_MAX UINT32_C(0x03ffffff)
#define MICROS_GRANT_EXT_NONE UINT64_C(0)

enum micros_grant_ext_command {
    MICROS_GRANT_EXT_CREATE = 1,
    MICROS_GRANT_EXT_REVOKE = 2,
    MICROS_GRANT_EXT_INSPECT = 3,
    MICROS_GRANT_EXT_VSAFECOPY = 4,
    MICROS_GRANT_EXT_VALIDATE = 5,
};

enum micros_grant_ext_kind {
    MICROS_GRANT_EXT_KIND_DIRECT = 1,
    MICROS_GRANT_EXT_KIND_INDIRECT = 2,
    MICROS_GRANT_EXT_KIND_MAGIC = 3,
};

enum micros_grant_vec_direction {
    MICROS_GRANT_VEC_COPY_FROM = 1,
    MICROS_GRANT_VEC_COPY_TO = 2,
};

enum {
    MICROS_GRANT_EXT_REVOKE_OK = 0,
    MICROS_GRANT_EXT_REVOKE_FAULTED = 1,
};

#define MICROS_GRANT_EXT_FLAG_TRY UINT32_C(0x00000001)
#define MICROS_GRANT_EXT_FLAG_FAULTED UINT32_C(0x00000002)
#define MICROS_GRANT_EXT_INPUT_FLAGS_MASK MICROS_GRANT_EXT_FLAG_TRY
#define MICROS_GRANT_EXT_COPY_FLAG_TRY UINT32_C(0x00000001)

struct micros_grant_ext_create {
    uint32_t kind;
    uint32_t permissions;
    uint32_t flags;
    micros_endpoint_t grantee;
    micros_endpoint_t target_endpoint;
    uint32_t reserved;
    uint64_t parent_grant;
    uint64_t base_or_offset;
    uint64_t length;
};

_Static_assert(
    sizeof(struct micros_grant_ext_create) == 48,
    "extended grant create descriptor must be 48 bytes"
);
_Static_assert(
    _Alignof(struct micros_grant_ext_create) == 8,
    "extended grant create descriptor must be 8-byte aligned"
);

struct micros_grant_ext_info {
    uint32_t version;
    uint32_t kind;
    uint32_t permissions;
    uint32_t flags;
    micros_endpoint_t grantee;
    micros_endpoint_t target_endpoint;
    uint64_t parent_grant;
    uint64_t base_or_offset;
    uint64_t length;
};

_Static_assert(
    sizeof(struct micros_grant_ext_info) == 48,
    "extended grant info descriptor must be 48 bytes"
);
_Static_assert(
    _Alignof(struct micros_grant_ext_info) == 8,
    "extended grant info descriptor must be 8-byte aligned"
);

struct micros_grant_vec_entry {
    micros_endpoint_t remote_endpoint;
    uint32_t direction;
    uint32_t flags;
    uint32_t reserved;
    uint64_t grant;
    uint64_t grant_offset;
    uint64_t local_address;
    uint64_t length;
    int64_t result;
};

_Static_assert(
    sizeof(struct micros_grant_vec_entry) == 56,
    "vectored grant copy entry must be 56 bytes"
);
_Static_assert(
    _Alignof(struct micros_grant_vec_entry) == 8,
    "vectored grant copy entry must be 8-byte aligned"
);

#endif
