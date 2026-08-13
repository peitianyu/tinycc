/* portable/sys/wait.h — POSIX wait status macros for Windows
 * Include with: -Iportable (i.e. -Iinclude)
 * Usage: #include <sys/wait.h>  (standard, unchanged)
 *
 * _pclose()/popen() return the raw process status; these macros
 * decode it like glibc does (Windows exit codes are 8-bit).
 */

#ifndef _PORTABLE_SYS_WAIT_H
#define _PORTABLE_SYS_WAIT_H

#define WNOHANG   1
#define WUNTRACED 2

#define WIFEXITED(status)   (((status) & 0xFF) == 0)
#define WEXITSTATUS(status) (((status) >> 8) & 0xFF)
#define WIFSIGNALED(status) ((((status) & 0xFF) != 0) && (((status) & 0xFF) != 0x7F))
#define WTERMSIG(status)    ((status) & 0x7F)
#define WIFSTOPPED(status)  (((status) & 0xFF) == 0x7F)
#define WSTOPSIG(status)    (((status) >> 8) & 0xFF)

#endif
