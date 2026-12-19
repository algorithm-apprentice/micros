#ifndef USER_CONTEXT_H
#define USER_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

struct micros_user_context {
    uint64_t ra;
    uint64_t sp;
    uint64_t gp;
    uint64_t tp;
    uint64_t t0;
    uint64_t t1;
    uint64_t t2;
    uint64_t s0;
    uint64_t s1;
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
    uint64_t a4;
    uint64_t a5;
    uint64_t a6;
    uint64_t a7;
    uint64_t s2;
    uint64_t s3;
    uint64_t s4;
    uint64_t s5;
    uint64_t s6;
    uint64_t s7;
    uint64_t s8;
    uint64_t s9;
    uint64_t s10;
    uint64_t s11;
    uint64_t t3;
    uint64_t t4;
    uint64_t t5;
    uint64_t t6;
    uint64_t sstatus;
    uint64_t sepc;
};

#define USER_CONTEXT_ASSERT_OFFSET(field, offset) \
    _Static_assert( \
        offsetof(struct micros_user_context, field) == (offset), \
        "user context " #field " offset mismatch" \
    )

USER_CONTEXT_ASSERT_OFFSET(ra, 0);
USER_CONTEXT_ASSERT_OFFSET(sp, 8);
USER_CONTEXT_ASSERT_OFFSET(gp, 16);
USER_CONTEXT_ASSERT_OFFSET(tp, 24);
USER_CONTEXT_ASSERT_OFFSET(t0, 32);
USER_CONTEXT_ASSERT_OFFSET(t1, 40);
USER_CONTEXT_ASSERT_OFFSET(t2, 48);
USER_CONTEXT_ASSERT_OFFSET(s0, 56);
USER_CONTEXT_ASSERT_OFFSET(s1, 64);
USER_CONTEXT_ASSERT_OFFSET(a0, 72);
USER_CONTEXT_ASSERT_OFFSET(a1, 80);
USER_CONTEXT_ASSERT_OFFSET(a2, 88);
USER_CONTEXT_ASSERT_OFFSET(a3, 96);
USER_CONTEXT_ASSERT_OFFSET(a4, 104);
USER_CONTEXT_ASSERT_OFFSET(a5, 112);
USER_CONTEXT_ASSERT_OFFSET(a6, 120);
USER_CONTEXT_ASSERT_OFFSET(a7, 128);
USER_CONTEXT_ASSERT_OFFSET(s2, 136);
USER_CONTEXT_ASSERT_OFFSET(s3, 144);
USER_CONTEXT_ASSERT_OFFSET(s4, 152);
USER_CONTEXT_ASSERT_OFFSET(s5, 160);
USER_CONTEXT_ASSERT_OFFSET(s6, 168);
USER_CONTEXT_ASSERT_OFFSET(s7, 176);
USER_CONTEXT_ASSERT_OFFSET(s8, 184);
USER_CONTEXT_ASSERT_OFFSET(s9, 192);
USER_CONTEXT_ASSERT_OFFSET(s10, 200);
USER_CONTEXT_ASSERT_OFFSET(s11, 208);
USER_CONTEXT_ASSERT_OFFSET(t3, 216);
USER_CONTEXT_ASSERT_OFFSET(t4, 224);
USER_CONTEXT_ASSERT_OFFSET(t5, 232);
USER_CONTEXT_ASSERT_OFFSET(t6, 240);
USER_CONTEXT_ASSERT_OFFSET(sstatus, 248);
USER_CONTEXT_ASSERT_OFFSET(sepc, 256);

_Static_assert(
    sizeof(struct micros_user_context) == 264,
    "user context size mismatch"
);

#undef USER_CONTEXT_ASSERT_OFFSET

#endif
