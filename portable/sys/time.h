/* portable/sys/time.h — POSIX struct timeval, timezone, gettimeofday
 *
 * TCC supports #include_next. chain to system <sys/time.h> which already 
 * provides struct timeval, struct timezone, and gettimeofday.
 * For non-TCC (GCC/MinGW), same chaining via #include_next.
 */

#ifndef _PORTABLE_SYS_TIME_H
#define _PORTABLE_SYS_TIME_H

#include_next <sys/time.h>

#endif
