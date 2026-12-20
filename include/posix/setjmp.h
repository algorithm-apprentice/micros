#ifndef _MICROS_POSIX_SETJMP_H
#define _MICROS_POSIX_SETJMP_H

typedef struct __micros_jmp_buf_storage {
    __UINT64_TYPE__ __regs[14];
    __UINT64_TYPE__ __saved_mask;
    __UINT64_TYPE__ __has_mask;
} __micros_jmp_buf_storage;

typedef __micros_jmp_buf_storage jmp_buf[1];
typedef __micros_jmp_buf_storage sigjmp_buf[1];

__attribute__((returns_twice)) int setjmp(jmp_buf env);
_Noreturn void longjmp(jmp_buf env, int val);

__attribute__((returns_twice)) int _setjmp(jmp_buf env);
_Noreturn void _longjmp(jmp_buf env, int val);

__attribute__((returns_twice)) int sigsetjmp(sigjmp_buf env, int savemask);
_Noreturn void siglongjmp(sigjmp_buf env, int val);

#define setjmp(env) setjmp(env)

#endif
