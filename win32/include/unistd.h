#include <sys/unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

/* === portable additions: POSIX unistd extensions === */
#ifndef _PORTABLE_UNISTD_DECLS
#define _PORTABLE_UNISTD_DECLS
#ifdef __cplusplus
extern "C" {
#endif
int getpid(void);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned int usec);
int isatty(int fd);
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int fsync(int fd);

/* getline — reads a line from stream into *lineptr (allocated/reallocated) */
#ifndef _FILE_DEFINED
struct _iobuf; typedef struct _iobuf FILE;
#define _FILE_DEFINED
#endif
ssize_t getline(char **lineptr, size_t *n, FILE *stream);

/* getopt */
extern char *optarg;
extern int optind, opterr, optopt;
int getopt(int argc, char *const argv[], const char *optstring);

/* File operations */
int ftruncate(int fd, off_t length);
int pipe(int pipefd[2]);
int symlink(const char *target, const char *linkpath);
ssize_t readlink(const char *pathname, char *buf, size_t bufsiz);
int link(const char *oldpath, const char *newpath);
int chown(const char *pathname, unsigned int owner, unsigned int group);

/* Stubs (not supported on Windows) */
#if !defined(pid_t) && !defined(_PID_T_)
typedef int pid_t;
#endif
pid_t fork(void);
int epoll_create(int size);
int epoll_wait(int epfd, void *events, int maxevents, int timeout);

#ifdef __cplusplus
}
#endif
#endif /* _PORTABLE_UNISTD_DECLS */
