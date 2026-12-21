#ifndef _MICROS_BSD_SYS_TTYDEFAULTS_H
#define _MICROS_BSD_SYS_TTYDEFAULTS_H

#include <termios.h>

#define CTRL(x) ((x) & 037)

#define TTYDEF_IFLAG (BRKINT | ICRNL | IMAXBEL | IXON | IXANY)
#define TTYDEF_OFLAG (OPOST | ONLCR)
#define TTYDEF_LFLAG (ECHO | ICANON | ISIG | IEXTEN | ECHOE | ECHOKE | ECHOCTL)
#define TTYDEF_CFLAG (CREAD | CS8 | HUPCL)
#define TTYDEF_SPEED B9600

#define CEOF     CTRL('d')
#define CEOL     ((unsigned char)_POSIX_VDISABLE)
#define CERASE   0177
#define CERASE2  CTRL('h')
#define CINTR    CTRL('c')
#define CSTATUS  CTRL('t')
#define CKILL    CTRL('u')
#define CMIN     1
#define CQUIT    034
#define CSUSP    CTRL('z')
#define CTIME    0
#define CDSUSP   CTRL('y')
#define CSTART   CTRL('q')
#define CSTOP    CTRL('s')
#define CLNEXT   CTRL('v')
#define CDISCARD CTRL('o')
#define CWERASE  CTRL('w')
#define CREPRINT CTRL('r')
#define CEOT     CEOF
#define CBRK     CEOL
#define CRPRNT   CREPRINT
#define CFLUSH   CDISCARD

#endif
