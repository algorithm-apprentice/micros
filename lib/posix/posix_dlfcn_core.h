#ifndef MICROS_LIB_POSIX_DLFCN_CORE_H
#define MICROS_LIB_POSIX_DLFCN_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_DL_PAGE_SIZE = 4096,
    MICROS_DL_MAX_LOAD_SEGMENTS = 16,
    MICROS_DL_MAX_NEEDED = 16,
    MICROS_DL_MAX_PROTECT_RUNS = 32,
    MICROS_DL_MAX_IMAGE_SIZE = 32 * 1024 * 1024,
    MICROS_DL_MAX_HASH_STEPS = 65536,
};

enum {
    MICROS_DL_PROT_NONE = 0,
    MICROS_DL_PROT_READ = 1,
    MICROS_DL_PROT_WRITE = 2,
    MICROS_DL_PROT_EXEC = 4,
};

/* ELF64 symbol bindings (st_info >> 4). */
enum {
    MICROS_DL_STB_LOCAL = 0,
    MICROS_DL_STB_GLOBAL = 1,
    MICROS_DL_STB_WEAK = 2,
};

struct micros_dl_segment {
    uint64_t vaddr;
    uint64_t file_offset;
    uint64_t file_size;
    uint64_t mem_size;
    uint32_t prot;
};

struct micros_dl_image_plan {
    uint64_t min_vaddr;
    uint64_t max_vaddr;
    uint64_t map_size;
    uint64_t entry_vaddr;
    struct micros_dl_segment loads[MICROS_DL_MAX_LOAD_SEGMENTS];
    size_t load_count;
    bool has_dynamic;
    uint64_t dynamic_vaddr;
    uint64_t dynamic_size;
    bool has_relro;
    uint64_t relro_vaddr;
    uint64_t relro_size;
    bool has_interp;
    char interp_path[128];
};

struct micros_dl_dynamic_info {
    uint64_t symtab_va;
    uint64_t strtab_va;
    uint64_t strsz;
    uint64_t syment;
    uint64_t hash_va;
    uint64_t gnu_hash_va;
    uint64_t rela_va;
    uint64_t relasz;
    uint64_t relaent;
    uint64_t jmprel_va;
    uint64_t pltrelsz;
    uint64_t pltrel_type;
    uint64_t init_va;
    uint64_t fini_va;
    uint64_t init_array_va;
    uint64_t init_arraysz;
    uint64_t fini_array_va;
    uint64_t fini_arraysz;
    uint64_t soname_off;
    uint64_t rpath_off;
    uint64_t runpath_off;
    bool has_symtab;
    bool has_strtab;
    bool has_hash;
    bool has_gnu_hash;
    bool has_rela;
    bool has_jmprel;
    bool has_init;
    bool has_fini;
    bool has_init_array;
    bool has_fini_array;
    bool has_soname;
    bool has_rpath;
    bool has_runpath;
    bool symbolic;
    bool bind_now;
    bool is_pie;
    uint64_t needed_offs[MICROS_DL_MAX_NEEDED];
    size_t needed_count;
    uint32_t sym_count;
};

struct micros_dl_protect_run {
    uint64_t offset;
    uint64_t length;
    uint32_t prot;
};

typedef bool (*micros_dl_resolve_fn)(
    void *ctx,
    const char *name,
    bool is_copy_reloc,
    uintptr_t *addr_out,
    uint64_t *size_out
);

uint32_t micros_dl_elf_hash(const char *name);
uint32_t micros_dl_gnu_hash(const char *name);

typedef bool (*micros_dl_read_at_fn)(
    void *ctx,
    uint64_t offset,
    uint8_t *dst,
    size_t length
);

bool micros_dl_parse_elf_stream(
    size_t file_size,
    micros_dl_read_at_fn read_at,
    void *read_ctx,
    struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
);

bool micros_dl_load_segments_stream(
    size_t file_size,
    micros_dl_read_at_fn read_at,
    void *read_ctx,
    const struct micros_dl_image_plan *plan,
    uint8_t *mapped,
    size_t mapped_size,
    bool mapped_is_zeroed,
    char *err,
    size_t err_cap
);

bool micros_dl_parse_elf(
    const uint8_t *file_bytes,
    size_t file_size,
    struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
);

bool micros_dl_load_segments(
    const uint8_t *file_bytes,
    size_t file_size,
    const struct micros_dl_image_plan *plan,
    uint8_t *mapped,
    size_t mapped_size,
    char *err,
    size_t err_cap
);

bool micros_dl_parse_dynamic(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    struct micros_dl_dynamic_info *dyn,
    char *err,
    size_t err_cap
);

const char *micros_dl_dyn_string(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uint64_t offset
);

bool micros_dl_lookup_symbol(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    const char *name,
    uintptr_t *addr_out,
    uint64_t *size_out,
    uint8_t *bind_out
);

bool micros_dl_lookup_addr(
    const uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    uintptr_t target_addr,
    const char **name_out,
    uintptr_t *addr_out
);

bool micros_dl_apply_relocations(
    uint8_t *mapped,
    const struct micros_dl_image_plan *plan,
    const struct micros_dl_dynamic_info *dyn,
    uintptr_t load_bias,
    micros_dl_resolve_fn resolver,
    void *resolver_ctx,
    char *err,
    size_t err_cap
);

bool micros_dl_build_protect_plan(
    const struct micros_dl_image_plan *plan,
    struct micros_dl_protect_run *runs,
    size_t max_runs,
    size_t *run_count_out,
    char *err,
    size_t err_cap
);

bool micros_dl_validate_pie_entry(
    const struct micros_dl_image_plan *plan,
    char *err,
    size_t err_cap
);

bool micros_dl_expand_rpath_entry(
    const char *entry,
    size_t entry_len,
    const char *origin_dir,
    bool secure_mode,
    char *out,
    size_t out_cap
);

#endif
