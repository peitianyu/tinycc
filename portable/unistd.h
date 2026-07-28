/* portable/unistd.h — POSIX unistd for Windows
 * TCC-compatible: doesn't rely on #include_next.
 * IO/SYSTEM types come from <io.h> and <sys/types.h> directly.
 */

#ifndef _PORTABLE_UNISTD_H
#define _PORTABLE_UNISTD_H

#include <io.h>
#include <sys/types.h>
#include <sys/stat.h>

/* TCC workaround: portable/stdio.h shadows <stdio.h> without chaining.
 * Define FILE from the MSVCRT struct tag. */
#ifndef _FILE_DEFINED
struct _iobuf;
typedef struct _iobuf FILE;
#define _FILE_DEFINED
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Process */
int getpid(void);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned int usec);

/* File descriptor I/O */
int isatty(int fd);
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int fsync(int fd);

/* Line reading */
ssize_t getline(char **lineptr, size_t *n, FILE *stream);

/* getopt */
extern char *optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char *const argv[], const char *optstring);

/* Stub: fork/exec (not supported) */
#if !defined(pid_t) && !defined(_PID_T_DEFINED) && !defined(_PID_T_)
typedef int pid_t;
#endif
pid_t fork(void);

/* Pipe */
int pipe(int pipefd[2]);

/* File operations */
int ftruncate(int fd, off_t length);
int symlink(const char *target, const char *linkpath);
ssize_t readlink(const char *pathname, char *buf, size_t bufsiz);
int link(const char *oldpath, const char *newpath);
int chown(const char *pathname, unsigned int owner, unsigned int group);

/* Stub: epoll (Linux-specific) */
int epoll_create(int size);
int epoll_wait(int epfd, void *events, int maxevents, int timeout);

#ifdef __cplusplus
}
#endif

#endif
