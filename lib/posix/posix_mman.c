#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <sys/mman.h>

static uint32_t mmn_translate_prot(int prot, bool *ok)
{
    uint32_t out = 0;

    if ((prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) != 0) {
        *ok = false;
        return 0;
    }
    if ((prot & PROT_READ) != 0) {
        out |= MICROS_VM_PROT_READ;
    }
    if ((prot & PROT_WRITE) != 0) {
        out |= MICROS_VM_PROT_WRITE;
    }
    if ((prot & PROT_EXEC) != 0) {
        out |= MICROS_VM_PROT_EXEC;
    }
    *ok = true;
    return out;
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    bool prot_ok = false;
    uint32_t vm_prot = mmn_translate_prot(prot, &prot_ok);
    uint32_t vm_flags = 0;
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;

    if (!prot_ok || length == 0 || offset < 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if ((flags & ~(MAP_PRIVATE | MAP_SHARED | MAP_FIXED | MAP_ANONYMOUS)) != 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if ((flags & MAP_SHARED) != 0) {
        errno = (flags & MAP_PRIVATE) != 0 ? EINVAL : ENOTSUP;
        return MAP_FAILED;
    }
    if ((flags & MAP_PRIVATE) == 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if ((flags & MAP_ANONYMOUS) == 0) {
        errno = ENOTSUP;
        return MAP_FAILED;
    }
    if (fd != -1 || offset != 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    vm_flags = MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS;
    if ((flags & MAP_FIXED) != 0) {
        vm_flags |= MICROS_VM_MAP_FIXED;
    }
    if (length > SIZE_MAX - 4095U) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    err = micros_application_mmap((uint64_t)(uintptr_t)addr, aligned, vm_prot, vm_flags, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        (void)micros_posix_fail_vm(err, res.result);
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)res.address;
}

int munmap(void *addr, size_t length)
{
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;

    if (addr == NULL || ((uintptr_t)addr % 4096U) != 0 || length == 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (length > SIZE_MAX - 4095U) {
        return micros_posix_set_errno(EINVAL);
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    err = micros_application_munmap((uint64_t)(uintptr_t)addr, aligned, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    return 0;
}

int mprotect(void *addr, size_t length, int prot)
{
    bool prot_ok = false;
    uint32_t vm_prot = mmn_translate_prot(prot, &prot_ok);
    struct micros_application_vm_result res = {0};
    enum micros_application_client_error err;
    size_t aligned;

    if (!prot_ok || addr == NULL || ((uintptr_t)addr % 4096U) != 0 || length == 0) {
        return micros_posix_set_errno(EINVAL);
    }
    if (length > SIZE_MAX - 4095U) {
        return micros_posix_set_errno(EINVAL);
    }
    aligned = (length + 4095U) & ~(size_t)4095U;
    err = micros_application_mprotect((uint64_t)(uintptr_t)addr, aligned, vm_prot, &res);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VM_USER_RESULT_OK) {
        return micros_posix_fail_vm(err, res.result);
    }
    return 0;
}
