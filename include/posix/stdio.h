#ifndef _MICROS_POSIX_STDIO_H
#define _MICROS_POSIX_STDIO_H

#include <stdarg.h>
#include <stddef.h>
#include <sys/types.h>

#define EOF (-1)
#define BUFSIZ 512
#define FILENAME_MAX 256
#define FOPEN_MAX 32
#define L_ctermid 32
#define L_tmpnam 64
#define TMP_MAX 10000

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2

typedef struct __micros_file FILE;

typedef struct __micros_fpos {
    off_t __offset;
} fpos_t;

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

FILE *fopen(const char *restrict pathname, const char *restrict mode);
FILE *freopen(const char *restrict pathname, const char *restrict mode, FILE *restrict stream);
FILE *fdopen(int fd, const char *mode);
FILE *fmemopen(void *restrict buf, size_t size, const char *restrict mode);
FILE *open_memstream(char **bufp, size_t *sizep);
FILE *tmpfile(void);
char *tmpnam(char *s);
char *ctermid(char *s);
FILE *popen(const char *command, const char *mode);
int pclose(FILE *stream);
int fclose(FILE *stream);
int fflush(FILE *stream);

size_t fread(void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream);
size_t fwrite(const void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream);

int fgetc(FILE *stream);
int getc(FILE *stream);
int getchar(void);
int getc_unlocked(FILE *stream);
int getchar_unlocked(void);
int ungetc(int c, FILE *stream);
char *fgets(char *restrict s, int size, FILE *restrict stream);
ssize_t getdelim(char **restrict lineptr, size_t *restrict n, int delimiter, FILE *restrict stream);
ssize_t getline(char **restrict lineptr, size_t *restrict n, FILE *restrict stream);

int fputc(int c, FILE *stream);
int putc(int c, FILE *stream);
int putchar(int c);
int putc_unlocked(int c, FILE *stream);
int putchar_unlocked(int c);
int fputs(const char *restrict s, FILE *restrict stream);
int puts(const char *s);

void flockfile(FILE *file);
int ftrylockfile(FILE *file);
void funlockfile(FILE *file);

int fseek(FILE *stream, long offset, int whence);
int fseeko(FILE *stream, off_t offset, int whence);
long ftell(FILE *stream);
off_t ftello(FILE *stream);
int fgetpos(FILE *restrict stream, fpos_t *restrict pos);
int fsetpos(FILE *stream, const fpos_t *pos);
void rewind(FILE *stream);

int feof(FILE *stream);
int ferror(FILE *stream);
void clearerr(FILE *stream);
int fileno(FILE *stream);
int setvbuf(FILE *restrict stream, char *restrict buf, int mode, size_t size);
void setbuf(FILE *restrict stream, char *restrict buf);

int vsnprintf(char *restrict str, size_t size, const char *restrict fmt, va_list ap);
int snprintf(char *restrict str, size_t size, const char *restrict fmt, ...);
int vsprintf(char *restrict str, const char *restrict fmt, va_list ap);
int sprintf(char *restrict str, const char *restrict fmt, ...);
int vasprintf(char **restrict ptr, const char *restrict fmt, va_list ap);
int asprintf(char **restrict ptr, const char *restrict fmt, ...);
int vfprintf(FILE *restrict stream, const char *restrict fmt, va_list ap);
int fprintf(FILE *restrict stream, const char *restrict fmt, ...);
int vprintf(const char *restrict fmt, va_list ap);
int printf(const char *restrict fmt, ...);
int vdprintf(int fd, const char *restrict fmt, va_list ap);
int dprintf(int fd, const char *restrict fmt, ...);

int vfscanf(FILE *restrict stream, const char *restrict fmt, va_list ap);
int fscanf(FILE *restrict stream, const char *restrict fmt, ...);
int vscanf(const char *restrict fmt, va_list ap);
int scanf(const char *restrict fmt, ...);
int vsscanf(const char *restrict s, const char *restrict fmt, va_list ap);
int sscanf(const char *restrict s, const char *restrict fmt, ...);

void perror(const char *s);
int remove(const char *pathname);
int rename(const char *oldpath, const char *newpath);
int renameat(int oldfd, const char *oldpath, int newfd, const char *newpath);

char *fgetln(FILE *stream, size_t *len);
void setlinebuf(FILE *stream);
void setbuffer(FILE *stream, char *buf, size_t size);
int snprintf_ss(char *restrict s, size_t n, const char *restrict fmt, ...);

#endif
