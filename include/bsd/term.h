#ifndef _MICROS_BSD_TERM_H
#define _MICROS_BSD_TERM_H

#include <termcap.h>

typedef struct __micros_terminal {
    char name[32];
    int is_dumb;
} TERMINAL;

extern TERMINAL *cur_term;

int setupterm(const char *term, int fildes, int *errret);
TERMINAL *set_curterm(TERMINAL *nterm);
int del_curterm(TERMINAL *oterm);
int tigetflag(const char *capname);
int tigetnum(const char *capname);
char *tigetstr(const char *capname);
char *tparm(const char *str, ...);
int putp(const char *str);

#define enter_standout_mode tigetstr("smso")
#define exit_standout_mode  tigetstr("rmso")
#define enter_reverse_mode  tigetstr("rev")
#define enter_bold_mode     tigetstr("bold")
#define exit_attribute_mode tigetstr("sgr0")
#define clear_screen        tigetstr("clear")
#define columns             tigetnum("cols")
#define lines               tigetnum("lines")

#endif
