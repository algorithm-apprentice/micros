#include "servers/vfs/vfs_elf_interp.h"

#include "micros/spawn.h"

enum {
    ELF_HDR_SIZE = 64,
    ELF_PHDR_SIZE = 56,
    ELF_CLASS_64 = 2,
    ELF_DATA_LSB = 1,
    ELF_VERSION_CUR = 1,
    ELF_TYPE_DYN = 3,
    ELF_MACHINE_RISCV = 243,
    ELF_FLAG_RISCV_RVC = 1,
    ELF_PT_INTERP = 3,
    ELF_MAX_PHNUM = 32,
};

static uint16_t rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_le(const uint8_t *p)
{
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static bool env_starts_with(const char *s, const char *prefix)
{
    size_t i = 0;

    while (prefix[i] != '\0') {
        if (s[i] != prefix[i]) {
            return false;
        }
        ++i;
    }
    return true;
}

static bool env_is_restricted_for_secure(const char *entry)
{
    return env_starts_with(entry, "LD_LIBRARY_PATH=")
        || env_starts_with(entry, "LD_PRELOAD=")
        || env_starts_with(entry, "LD_DEBUG=");
}

static void format_u32_dec(uint32_t v, char buf[16])
{
    char rev[16];
    size_t n = 0;
    size_t i;

    if (v == 0U) {
        buf[0] = '0';
        buf[1] = '\0';
        return;
    }
    while (v != 0U && n < sizeof(rev)) {
        rev[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    }
    for (i = 0; i < n; ++i) {
        buf[i] = rev[n - 1U - i];
    }
    buf[n] = '\0';
}

enum vfs_elf_interp_status vfs_elf_parse_interp(
    const uint8_t *bytes,
    size_t size,
    char *interp_out,
    size_t interp_cap
)
{
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_flags;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    bool found_interp = false;

    if (bytes == NULL || interp_out == NULL || interp_cap < 2U) {
        return VFS_ELF_INTERP_NONE;
    }
    interp_out[0] = '\0';
    if (size < ELF_HDR_SIZE
        || bytes[0] != 0x7fU || bytes[1] != 'E' || bytes[2] != 'L' || bytes[3] != 'F') {
        return VFS_ELF_INTERP_NONE;
    }
    if (bytes[4] != ELF_CLASS_64 || bytes[5] != ELF_DATA_LSB || bytes[6] != ELF_VERSION_CUR) {
        return VFS_ELF_INTERP_NONE;
    }
    e_type = rd_u16_le(&bytes[16]);
    if (e_type != ELF_TYPE_DYN) {
        return VFS_ELF_INTERP_NONE;
    }
    e_machine = rd_u16_le(&bytes[18]);
    e_version = rd_u32_le(&bytes[20]);
    e_entry = rd_u64_le(&bytes[24]);
    e_phoff = rd_u64_le(&bytes[32]);
    e_flags = rd_u32_le(&bytes[48]);
    e_ehsize = rd_u16_le(&bytes[52]);
    e_phentsize = rd_u16_le(&bytes[54]);
    e_phnum = rd_u16_le(&bytes[56]);

    if (
        e_machine != ELF_MACHINE_RISCV
        || e_version != ELF_VERSION_CUR
        || (e_flags & ~(uint32_t)ELF_FLAG_RISCV_RVC) != 0U
        || e_ehsize != ELF_HDR_SIZE
        || e_phentsize != ELF_PHDR_SIZE
        || e_phnum == 0U
        || e_phnum > ELF_MAX_PHNUM
        || e_phoff < ELF_HDR_SIZE
        || e_phoff > size
        || (uint64_t)e_phnum * ELF_PHDR_SIZE > size - e_phoff
    ) {
        return VFS_ELF_INTERP_INVALID;
    }

    for (uint16_t i = 0; i < e_phnum; ++i) {
        const uint8_t *ph = &bytes[e_phoff + (size_t)i * ELF_PHDR_SIZE];
        uint32_t p_type = rd_u32_le(ph);

        if (p_type != ELF_PT_INTERP) {
            continue;
        }
        if (found_interp) {
            interp_out[0] = '\0';
            return VFS_ELF_INTERP_INVALID;
        }
        uint64_t p_offset = rd_u64_le(ph + 8);
        uint64_t p_filesz = rd_u64_le(ph + 32);

        if (
            p_filesz < 2U
            || p_filesz > interp_cap
            || p_offset > size
            || p_filesz > size - p_offset
            || bytes[p_offset] != '/'
            || bytes[p_offset + p_filesz - 1U] != '\0'
        ) {
            return VFS_ELF_INTERP_INVALID;
        }
        for (size_t j = 0; j + 1U < (size_t)p_filesz; ++j) {
            if (bytes[p_offset + j] == '\0') {
                return VFS_ELF_INTERP_INVALID;
            }
            interp_out[j] = (char)bytes[p_offset + j];
        }
        interp_out[p_filesz - 1U] = '\0';
        found_interp = true;
    }

    if (!found_interp) {
        return VFS_ELF_INTERP_NONE;
    }
    if (e_entry == 0U) {
        interp_out[0] = '\0';
        return VFS_ELF_INTERP_INVALID;
    }
    return VFS_ELF_INTERP_OK;
}

enum micros_vfs_control_result vfs_elf_rewrite_interp_request(
    const uint8_t *orig_request_bytes,
    const struct micros_spawn_request *orig_decoded,
    const char *interp_path,
    bool by_fd,
    uint32_t exec_fd,
    bool secure_mode,
    uint8_t *out_bytes,
    size_t out_cap,
    uint32_t *out_size,
    uint64_t *expected_stack_out
)
{
    const char *new_argv[MICROS_SPAWN_ARGUMENT_CAPACITY];
    const char *new_envp[MICROS_SPAWN_ENVIRONMENT_CAPACITY];
    char fd_buf[16];
    size_t new_argc = 0U;
    size_t new_envc = 0U;
    size_t built_size = 0U;
    struct micros_spawn_request re_decoded;
    struct micros_spawn_stack_layout layout;

    if (
        orig_request_bytes == NULL
        || orig_decoded == NULL
        || interp_path == NULL
        || interp_path[0] != '/'
        || out_bytes == NULL
        || out_cap < MICROS_SPAWN_REQUEST_SIZE_MIN
        || out_size == NULL
        || expected_stack_out == NULL
    ) {
        return MICROS_VFS_CONTROL_RESULT_STATE;
    }

    if ((size_t)orig_decoded->argument_count + 4U > MICROS_SPAWN_ARGUMENT_CAPACITY) {
        return MICROS_VFS_CONTROL_RESULT_TOO_BIG;
    }

    new_argv[new_argc++] = interp_path;
    if (by_fd) {
        format_u32_dec(exec_fd, fd_buf);
        new_argv[new_argc++] = secure_mode ? "--exec-fd-secure" : "--exec-fd";
        new_argv[new_argc++] = fd_buf;
    } else {
        new_argv[new_argc++] = secure_mode ? "--exec-secure" : "--exec";
        new_argv[new_argc++] = (const char *)&orig_request_bytes[orig_decoded->path.offset];
    }
    new_argv[new_argc++] = "--";
    for (uint16_t i = 0; i < orig_decoded->argument_count; ++i) {
        new_argv[new_argc++] =
            (const char *)&orig_request_bytes[orig_decoded->arguments[i].offset];
    }

    for (uint16_t i = 0; i < orig_decoded->environment_count; ++i) {
        const char *env =
            (const char *)&orig_request_bytes[orig_decoded->environment[i].offset];

        if (secure_mode && env_is_restricted_for_secure(env)) {
            continue;
        }
        new_envp[new_envc++] = env;
    }

    enum micros_spawn_request_build_error build_err = micros_spawn_request_build(
        out_bytes,
        out_cap,
        interp_path,
        new_argv,
        new_argc,
        new_envp,
        new_envc,
        orig_decoded->descriptor_action_count > 0U ? orig_decoded->descriptor_actions : NULL,
        orig_decoded->descriptor_action_count,
        &built_size
    );
    if (build_err == MICROS_SPAWN_REQUEST_BUILD_ERROR_TOO_BIG) {
        return MICROS_VFS_CONTROL_RESULT_TOO_BIG;
    }
    if (build_err != MICROS_SPAWN_REQUEST_BUILD_OK) {
        return MICROS_VFS_CONTROL_RESULT_STATE;
    }
    if (
        micros_spawn_request_decode(out_bytes, built_size, &re_decoded) != MICROS_SPAWN_REQUEST_OK
        || micros_spawn_stack_layout_plan(&re_decoded, &layout) != MICROS_SPAWN_STACK_LAYOUT_OK
    ) {
        return MICROS_VFS_CONTROL_RESULT_TOO_BIG;
    }
    *out_size = (uint32_t)built_size;
    *expected_stack_out = MICROS_APPLICATION_STACK_TOP - layout.occupied_size;
    return MICROS_VFS_CONTROL_RESULT_OK;
}
