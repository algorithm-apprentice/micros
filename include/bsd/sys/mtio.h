#ifndef _MICROS_BSD_SYS_MTIO_H
#define _MICROS_BSD_SYS_MTIO_H

#include <stdint.h>

struct mtop {
    short mt_op;
    int32_t mt_count;
};

struct mtget {
    short mt_type;
    short mt_dsreg;
    short mt_erreg;
    short mt_resid;
    int32_t mt_fileno;
    int32_t mt_blkno;
};

#define MTWEOF  0
#define MTFSF   1
#define MTBSF   2
#define MTFSR   3
#define MTBSR   4
#define MTREW   5
#define MTOFFL  6
#define MTNOP   7
#define MTRETEN 8
#define MTERASE 9
#define MTEOM   10
#define MTNBSF  11

#define MTIOCTOP 0x6d01UL
#define MTIOCGET 0x6d02UL

#endif
