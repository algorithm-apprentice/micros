#ifndef _MICROS_BSD_TERMCAP_H
#define _MICROS_BSD_TERMCAP_H

extern char PC;
extern short ospeed;

int tgetent(char *bp, const char *name);
int tgetflag(const char *id);
int tgetnum(const char *id);
char *tgetstr(const char *id, char **area);
char *tgoto(const char *cap, int col, int row);
int tputs(const char *str, int affcnt, int (*outc)(int));

#endif
