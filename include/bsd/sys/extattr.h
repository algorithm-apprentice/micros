#ifndef _MICROS_BSD_SYS_EXTATTR_H
#define _MICROS_BSD_SYS_EXTATTR_H

#include <sys/types.h>

#define EXTATTR_NAMESPACE_EMPTY  0
#define EXTATTR_NAMESPACE_USER   1
#define EXTATTR_NAMESPACE_SYSTEM 2

int extattr_copy_fd(int from_fd, int to_fd, int namespace);
int extattr_copy_file(const char *from, const char *to, int namespace);
int extattr_copy_link(const char *from, const char *to, int namespace);
int fcpxattr(int from_fd, int to_fd);
int cpxattr(const char *from, const char *to);
int lcpxattr(const char *from, const char *to);

#endif
