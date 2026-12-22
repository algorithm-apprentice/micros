#ifndef MICROS_INPUT_H
#define MICROS_INPUT_H

#include <stdint.h>

/*
 * Linux evdev-compatible Input (/dev/input/event0, /proc/input_driver,
 * /var/run/input.sock) ABI (ADR-0272).
 */
#define INPUT_SOCKET_PATH "/var/run/input.sock"
#define INPUT_DRIVER_PROC_PATH "/proc/input_driver"
#define INPUT_PROTO_MAGIC UINT32_C(0x494e5056)
#define INPUT_PROTO_VERSION UINT32_C(1)
#define INPUT_LU_MAGIC UINT32_C(0x494e4c55)
#define INPUT_LU_VERSION UINT32_C(1)

#define EVIOCGNAME_64 0x80404506UL

enum {
    INPUT_DEV_NAME_MAX = 64,

    /* Event types */
    EV_SYN = 0x00,
    EV_KEY = 0x01,
    EV_REL = 0x02,
    EV_ABS = 0x03,

    /* Synchronization codes */
    SYN_REPORT = 0,

    /* Standard Linux KEY_* codes */
    KEY_RESERVED = 0,
    KEY_ESC = 1,
    KEY_1 = 2,
    KEY_2 = 3,
    KEY_3 = 4,
    KEY_4 = 5,
    KEY_5 = 6,
    KEY_6 = 7,
    KEY_7 = 8,
    KEY_8 = 9,
    KEY_9 = 10,
    KEY_0 = 11,
    KEY_MINUS = 12,
    KEY_EQUAL = 13,
    KEY_BACKSPACE = 14,
    KEY_TAB = 15,
    KEY_Q = 16,
    KEY_W = 17,
    KEY_E = 18,
    KEY_R = 19,
    KEY_T = 20,
    KEY_Y = 21,
    KEY_U = 22,
    KEY_I = 23,
    KEY_O = 24,
    KEY_P = 25,
    KEY_LEFTBRACE = 26,
    KEY_RIGHTBRACE = 27,
    KEY_ENTER = 28,
    KEY_LEFTCTRL = 29,
    KEY_A = 30,
    KEY_S = 31,
    KEY_D = 32,
    KEY_F = 33,
    KEY_G = 34,
    KEY_H = 35,
    KEY_J = 36,
    KEY_K = 37,
    KEY_L = 38,
    KEY_SEMICOLON = 39,
    KEY_APOSTROPHE = 40,
    KEY_GRAVE = 41,
    KEY_LEFTSHIFT = 42,
    KEY_BACKSLASH = 43,
    KEY_Z = 44,
    KEY_X = 45,
    KEY_C = 46,
    KEY_V = 47,
    KEY_B = 48,
    KEY_N = 49,
    KEY_M = 50,
    KEY_COMMA = 51,
    KEY_DOT = 52,
    KEY_SLASH = 53,
    KEY_RIGHTSHIFT = 54,
    KEY_LEFTALT = 56,
    KEY_SPACE = 57,
    KEY_F1 = 59,
    KEY_F2 = 60,
    KEY_F3 = 61,
    KEY_F4 = 62,
    KEY_RIGHTCTRL = 97,
    KEY_RIGHTALT = 100,
    KEY_UP = 103,
    KEY_LEFT = 105,
    KEY_RIGHT = 106,
    KEY_DOWN = 108,
};

#ifndef _MICROS_INPUT_EVENT_DEFINED
#define _MICROS_INPUT_EVENT_DEFINED
/* Standard 64-bit Linux struct input_event (24 bytes) */
struct input_event {
    int64_t tv_sec;
    int64_t tv_usec;
    uint16_t type;
    uint16_t code;
    int32_t value;
};
#endif

/* Packet written by /sbin/inputd to /proc/input_driver */
enum input_driver_msg_kind {
    INPUT_DRV_MSG_SET_NAME = 1,
    INPUT_DRV_MSG_EVENT = 2,
};

struct input_driver_packet {
    uint32_t kind;
    uint32_t reserved;
    union {
        char name[INPUT_DEV_NAME_MAX];
        struct input_event ev;
    } u;
};

/* Control socket (/var/run/input.sock) wire protocol */
enum input_sock_op {
    INPUT_SOCK_OP_STATS = 1,
};

struct input_sock_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
};

struct input_sock_resp {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t hw_events;
    uint32_t vt_switches;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    char dev_name[INPUT_DEV_NAME_MAX];
};

struct input_lu_state {
    uint32_t magic;
    uint32_t version;
    uint32_t hw_events;
    uint32_t vt_switches;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t mod_mask;
    uint32_t reserved;
};

_Static_assert(sizeof(struct input_event) == 24U, "Linux LP64 input_event ABI");
_Static_assert(sizeof(struct input_driver_packet) == 72U, "input_driver_packet ABI");
_Static_assert(sizeof(struct input_sock_req) == 16U, "input_sock_req ABI");
_Static_assert(sizeof(struct input_lu_state) <= 4096U, "input_lu_state fits SEF grant");

#endif
