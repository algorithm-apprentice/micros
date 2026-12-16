#ifndef MICROS_POSIX_C17_CORE_H
#define MICROS_POSIX_C17_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---------- Binary format constants (shared by compiler, linker, crt0) ---------- */

#define C17_OBJ_MAGIC UINT32_C(0x4F373143) /* "C17O" */
#define C17_OBJ_VERSION UINT32_C(1)
#define C17_OBJ_FLAG_DEBUG_LINE UINT32_C(1)
#define C17_BIN_MAGIC "MICROS_C17_BIN01"
#define C17_BIN_VERSION UINT32_C(1)
#define C17_ANCHOR_MAGIC "MICROS_C17_ANCH"

enum {
    C17_PAGE_SIZE = 4096U,
    C17_SEC_TEXT = 0U,
    C17_SEC_RODATA = 1U,
    C17_SEC_DATA = 2U,
    C17_SEC_BSS = 3U,
    C17_SEC_UNDEF = 0xFFU,

    C17_BIND_LOCAL = 0U,
    C17_BIND_GLOBAL = 1U,

    C17_REL_ADDR_PAIR = 1U, /* auipc rd, hi20; addi/ld rd, lo12(rd) */
    C17_REL_CALL_PAIR = 2U, /* auipc t1, hi20; jalr ra, lo12(t1) */
    C17_REL_ABS64 = 3U,     /* 64-bit pointer in rodata/data */
};

/* ---------- Dynamic byte buffer ---------- */

struct c17_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
};

bool c17_buf_reserve(struct c17_buf *b, size_t extra);
bool c17_buf_append(struct c17_buf *b, const void *src, size_t n);
bool c17_buf_puts(struct c17_buf *b, const char *s);
bool c17_buf_putc(struct c17_buf *b, uint8_t ch);
bool c17_buf_put_u16(struct c17_buf *b, uint16_t v);
bool c17_buf_put_u32(struct c17_buf *b, uint32_t v);
bool c17_buf_put_u64(struct c17_buf *b, uint64_t v);
bool c17_buf_align(struct c17_buf *b, size_t align);
void c17_buf_free(struct c17_buf *b);

char *c17_strdup(const char *s);
char *c17_strndup(const char *s, size_t n);
uint16_t c17_read_u16(const uint8_t *p);
uint32_t c17_read_u32(const uint8_t *p);
uint64_t c17_read_u64(const uint8_t *p);
void c17_write_u16(uint8_t *p, uint16_t v);
void c17_write_u32(uint8_t *p, uint32_t v);
void c17_write_u64(uint8_t *p, uint64_t v);
uint8_t *c17_read_file(const char *path, size_t *size_out);
bool c17_write_file(const char *path, const uint8_t *data, size_t size, int mode);

/* ---------- Preprocessor ---------- */

struct c17_pp_defop {
    bool is_undef;
    const char *arg;
};

struct c17_pp_opt {
    const char **inc_dirs;
    size_t inc_count;
    const struct c17_pp_defop *ops;
    size_t op_count;
};

char *c17_preprocess(
    const char *src_path,
    const char *src_text,
    const struct c17_pp_opt *opt,
    char *err_buf,
    size_t err_cap
);

/* ---------- Compiler IR: Types & AST ---------- */

enum c17_type_kind {
    TY_VOID = 0,
    TY_BOOL,
    TY_CHAR,
    TY_SHORT,
    TY_INT,
    TY_LONG,
    TY_FLOAT,
    TY_DOUBLE,
    TY_PTR,
    TY_ARRAY,
    TY_FUNC,
    TY_STRUCT,
    TY_UNION,
};

struct c17_type;
struct c17_member;
struct c17_param;

struct c17_member {
    char *name;
    struct c17_type *type;
    size_t offset;
    bool is_bitfield;
    uint8_t bit_offset;
    uint8_t bit_width;
    struct c17_member *next;
};

struct c17_param {
    char *name;
    struct c17_type *type;
    struct c17_param *next;
};

struct c17_type {
    enum c17_type_kind kind;
    bool is_unsigned;
    bool is_const;
    size_t size;
    size_t align;
    struct c17_type *base; /* PTR, ARRAY element, FUNC return */
    size_t array_len;
    bool array_incomplete;
    bool is_variadic;
    struct c17_param *params;
    struct c17_member *members;
    char *tag;
    bool is_complete;
    struct c17_type *arena_next;
};

enum c17_node_kind {
    ND_NUM = 1,
    ND_STR,
    ND_VAR,
    ND_ADDR,
    ND_DEREF,
    ND_MEMBER,
    ND_CAST,
    ND_NEG,
    ND_BITNOT,
    ND_LOGNOT,
    ND_PRE_INC,
    ND_PRE_DEC,
    ND_POST_INC,
    ND_POST_DEC,
    ND_ADD,
    ND_SUB,
    ND_MUL,
    ND_DIV,
    ND_MOD,
    ND_SHL,
    ND_SHR,
    ND_LT,
    ND_LE,
    ND_EQ,
    ND_NE,
    ND_BITAND,
    ND_BITXOR,
    ND_BITOR,
    ND_LOGAND,
    ND_LOGOR,
    ND_TERNARY,
    ND_ASSIGN,
    ND_COMMA,
    ND_CALL,
    ND_VA_START,
    ND_VA_ARG,
    ND_STMT_EXPR,
    ND_INIT_ZERO,
    ND_INIT_COPY,

    /* Statements */
    ND_EXPR_STMT,
    ND_BLOCK,
    ND_IF,
    ND_WHILE,
    ND_DO_WHILE,
    ND_FOR,
    ND_SWITCH,
    ND_CASE,
    ND_DEFAULT,
    ND_BREAK,
    ND_CONTINUE,
    ND_GOTO,
    ND_LABEL,
    ND_RETURN,
};

struct c17_var {
    char *name;
    struct c17_type *type;
    bool is_local;
    bool is_global;
    bool is_static;
    bool is_extern;
    bool is_defined;
    bool is_func;
    int stack_off;          /* negative offset from s0 for locals */
    size_t explicit_align;  /* _Alignas(...) override, 0 if none */
    uint8_t *init_data;     /* for globals/statics */
    size_t init_size;
    bool has_init;
    struct c17_grel *init_relocs;
    struct c17_var *next;
    struct c17_var *all_next;
};

struct c17_grel {
    size_t offset;
    char *sym_name;
    int64_t addend;
    struct c17_grel *next;
};

struct c17_node {
    uint8_t kind;       /* enum c17_node_kind */
    uint8_t is_lvalue;
    uint16_t file_id;
    int32_t line;
    struct c17_type *type;
    struct c17_node *lhs;
    struct c17_node *rhs;
    struct c17_node *next;
    struct c17_node *body;
    union {
        struct c17_node *cond;
        struct c17_var *ret_var; /* anonymous local temp for struct/union-returning ND_CALL */
        char *str_label;
    };
    union {
        struct c17_node *then_b;
        struct c17_node *init_b;
        struct c17_node *args;
        struct c17_node *cases;
    };
    union {
        struct c17_node *else_b;
        struct c17_node *inc_b;
        struct c17_node *case_next;
        struct c17_node *default_case;
    };
    union {
        int64_t val;
        struct c17_var *var;
        struct c17_member *member;
        char *label_name;
    };
    int32_t case_label_id;
};

struct c17_node_slab {
    struct c17_node_slab *next;
    size_t used;
    struct c17_node nodes[256];
};

struct c17_func {
    char *name;
    struct c17_type *type;
    int line;
    uint16_t file_id;
    bool is_static;
    bool is_variadic;
    struct c17_var *params[32];
    size_t param_count;
    struct c17_var *locals;
    int stack_size;
    int va_area_off; /* offset from s0 where a0..a7 are saved for variadic funcs */
    size_t va_start_slots; /* number of fixed 8-byte arg slots (incl. sret & 2-slot structs) */
    int sret_off; /* offset from s0 holding hidden return pointer for >16B struct/union returns */
    struct c17_node *body;
    struct c17_func *next;
};

struct c17_rodata_item {
    char *label;
    uint8_t *bytes;
    size_t len;
    struct c17_rodata_item *next;
};

struct c17_tu {
    struct c17_func *funcs;
    struct c17_var *globals;
    struct c17_rodata_item *rodata;
    char **files;
    size_t file_count;
    size_t file_cap;
    struct c17_type *type_arena;
    struct c17_node_slab *node_slabs;
    struct c17_var *var_arena;
};

/* ---------- Object representation (C17O) ---------- */

struct c17_obj_line {
    uint64_t offset;
    uint32_t file_idx; /* 1-based index into obj->debug_files */
    uint32_t line;
    uint8_t is_stmt;
};

struct c17_obj_sym {
    char *name;
    uint8_t section;
    uint8_t binding;
    uint64_t value;
};

struct c17_obj_reloc {
    uint8_t section;
    uint8_t kind;
    uint32_t sym_idx;
    uint64_t offset;
    int64_t addend;
};

struct c17_obj {
    struct c17_buf text;
    struct c17_buf rodata;
    struct c17_buf data;
    uint32_t bss_size;
    struct c17_obj_sym *syms;
    size_t sym_count;
    size_t sym_cap;
    struct c17_obj_reloc *relocs;
    size_t reloc_count;
    size_t reloc_cap;
    char **debug_files;
    size_t debug_file_count;
    size_t debug_file_cap;
    struct c17_obj_line *lines;
    size_t line_count;
    size_t line_cap;
};

/* ---------- Pipeline entry points ---------- */

struct c17_tu *c17_parse(const char *pp_text, char *err_buf, size_t err_cap);
void c17_tu_free(struct c17_tu *tu);

bool c17_codegen(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out, /* optional: non-NULL to emit RV64 assembly text */
    char *err_buf,
    size_t err_cap
);

bool c17_codegen_opt(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out, /* optional: non-NULL to emit RV64 assembly text */
    int opt_level,           /* 0 = unoptimized (-O0), >=1 = direct-operand + peephole (-O1+) */
    char *err_buf,
    size_t err_cap
);

bool c17_codegen_ex(
    const struct c17_tu *tu,
    struct c17_obj *obj_out,
    struct c17_buf *asm_out, /* optional: non-NULL to emit RV64 assembly text */
    int opt_level,           /* 0 = unoptimized (-O0), >=1 = direct-operand + peephole (-O1+) */
    bool emit_debug,         /* true under -g: record DWARF line table entries */
    char *err_buf,
    size_t err_cap
);

void c17_obj_free(struct c17_obj *obj);
bool c17_obj_serialize(const struct c17_obj *obj, struct c17_buf *out);
bool c17_obj_deserialize(const uint8_t *bytes, size_t size, struct c17_obj *out, char *err_buf, size_t err_cap);

struct c17_link_dyn_opts {
    bool is_pie;
    const char *interp_path;
    const char *soname;
    const char *const *needed;
    size_t needed_count;
    const char *runpath;
    bool use_rpath;
};

bool c17_link_payload(
    const struct c17_obj *objs,
    size_t obj_count,
    struct c17_buf *payload_out,
    char *err_buf,
    size_t err_cap
);

bool c17_link_shared(
    const struct c17_obj *objs,
    size_t obj_count,
    struct c17_buf *elf_out,
    char *err_buf,
    size_t err_cap
);

bool c17_link_dyn(
    const struct c17_obj *objs,
    size_t obj_count,
    const struct c17_link_dyn_opts *opts,
    struct c17_buf *elf_out,
    char *err_buf,
    size_t err_cap
);

bool c17_ar_extract_needed(
    const uint8_t *ar_bytes,
    size_t ar_size,
    struct c17_obj **objs_io,
    size_t *obj_count_io,
    size_t *obj_cap_io,
    char *err_buf,
    size_t err_cap
);

bool c17_package_elf(
    const uint8_t *crt0_bytes,
    size_t crt0_size,
    const uint8_t *payload_bytes,
    size_t payload_size,
    struct c17_buf *elf_out,
    char *err_buf,
    size_t err_cap
);

int c17_cmd_main(int argc, char **argv);

#endif
