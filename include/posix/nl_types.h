#ifndef _MICROS_POSIX_NL_TYPES_H
#define _MICROS_POSIX_NL_TYPES_H

typedef void *nl_catd;
#ifndef _MICROS_NL_ITEM_DEFINED
#define _MICROS_NL_ITEM_DEFINED
typedef int nl_item;
#endif

#define NL_SETD 1
#define NL_CAT_LOCALE 1

nl_catd catopen(const char *name, int oflag);
char *catgets(nl_catd catd, int set_id, int msg_id, const char *s);
int catclose(nl_catd catd);

#endif
