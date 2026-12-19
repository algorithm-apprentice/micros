#ifndef VM_FILE_H
#define VM_FILE_H

#include <stdint.h>

#define VM_FILE_ADDRESS UINT64_C(0x401ff000)
#define VM_FILE_PAGE_SIZE 4096
#define VM_FILE_NOTIFY_VFS (UINT64_C(1) << 0)

#define VM_FILE_MESSAGE_CONTROL UINT32_C(0x00050003)
#define VM_FILE_MESSAGE_RESULT UINT32_C(0x00050004)

enum vm_file_operation {
    VM_FILE_INSTALL_PAGE = 1,
    VM_FILE_REMOVE_PAGE,
    VM_FILE_RELEASE_EXIT_PAGE,
};

enum vm_file_command {
    VM_FILE_PREPARE = 1,
    VM_FILE_COMPLETE,
    VM_FILE_UNMAP,
    VM_FILE_EXIT,
};

enum vm_file_result {
    VM_FILE_OK = 0,
    VM_FILE_MALFORMED = -1,
    VM_FILE_CALLER = -2,
    VM_FILE_STATE = -3,
    VM_FILE_BUSY = -4,
    VM_FILE_NO_SPACE = -5,
    VM_FILE_IO = -6,
};

#endif
