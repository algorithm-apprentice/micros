#ifndef MICROS_POSIX_SYS_REBOOT_H
#define MICROS_POSIX_SYS_REBOOT_H

#define RB_AUTOBOOT 0x0000
#define RB_HALT_SYSTEM 0x0001
#define RB_POWER_OFF 0x0002
#define RB_NOSYNC 0x0004

int reboot(int howto);

#endif
