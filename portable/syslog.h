/* portable/syslog.h — POSIX syslog stubs for Windows
 * Include with: -Iportable
 * Usage: #include <syslog.h>  (standard, unchanged)
 */

#ifndef _PORTABLE_SYSLOG_H
#define _PORTABLE_SYSLOG_H

#ifdef __cplusplus
extern "C" {
#endif

#define LOG_EMERG   0
#define LOG_ALERT   1
#define LOG_CRIT    2
#define LOG_ERR     3
#define LOG_WARNING 4
#define LOG_NOTICE  5
#define LOG_INFO    6
#define LOG_DEBUG   7

/* Facility codes (LOG_USER is most common) */
#define LOG_KERN    0
#define LOG_USER    1
#define LOG_MAIL    2
#define LOG_DAEMON  3
#define LOG_AUTH    4
#define LOG_SYSLOG  5
#define LOG_LPR     6
#define LOG_NEWS    7
#define LOG_UUCP    8
#define LOG_CRON    9
#define LOG_AUTHPRIV  10
#define LOG_FTP     11
#define LOG_LOCAL0  16
#define LOG_LOCAL1  17
#define LOG_LOCAL2  18
#define LOG_LOCAL3  19
#define LOG_LOCAL4  20
#define LOG_LOCAL5  21
#define LOG_LOCAL6  22
#define LOG_LOCAL7  23

#define LOG_PID     0x01
#define LOG_CONS    0x02
#define LOG_PERROR  0x04

void openlog(const char *ident, int option, int facility);
void syslog(int priority, const char *format, ...);
void closelog(void);

#ifdef __cplusplus
}
#endif

#endif
