/* portable/port.c — complete POSIX polyfill implementation for Windows
 *
 * Link:
 *   gcc -Iportable myapp.c portable/port.c -o myapp.exe -lws2_32
 *   tcc -Iportable myapp.c portable/port.c -o myapp.exe
 *
 * Modules implemented:
 *   termios, sys/ioctl, sys/select, signal    (original)
 *   dlfcn, pthread, sys/mman, poll, glob      (new)
 *   unistd (getline, usleep, getopt, ...)     (new)
 *   string_ext (strdup, strndup, ...)          (new)
 *   stdio_ext (asprintf)                       (new)
 *   dirent (scandir)                           (new)
 *   sys/time (gettimeofday)                    (new)
 */

#ifndef NO_PORTABLE_POLYFILL

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <malloc.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <sys/stat.h>

/* prototypes suppressed by __NO_ISOCEXT */
#ifndef strnlen
size_t strnlen(const char *s, size_t maxlen);
#endif
#ifndef strerror_s
int strerror_s(char *buf, size_t buflen, int errnum);
#endif
#ifndef _aligned_malloc
void *_aligned_malloc(size_t size, size_t alignment);
void _aligned_free(void *p);
#endif

/* === our headers (after windows.h for type compatibility) === */

#ifdef TCC_PORTABLE_EMBEDDED
# include <portable/termios.h>
# include <portable/sys/ioctl.h>
# include <portable/sys/select.h>
# include <portable/signal.h>
# include <portable/pthread.h>
# include <portable/unistd.h>
# include <portable/dlfcn.h>
# include <portable/sys/mman.h>
# include <portable/poll.h>
# include <portable/glob.h>
# include <portable/dirent.h>
# include <portable/sys/time.h>
# include <portable/time.h>
# include <portable/stdlib_ext.h>
# include <portable/string_ext.h>
# include <portable/stdio_ext.h>
# include <portable/syslog.h>
#else
# include "termios.h"
# include "sys/ioctl.h"
# include "sys/select.h"
# include "signal.h"
# include "pthread.h"
# include "unistd.h"
# include "dlfcn.h"
# include "sys/mman.h"
# include "poll.h"
# include "glob.h"
# include "dirent.h"
# include "sys/time.h"
# include "syslog.h"
#endif

#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif
#ifndef ENABLE_QUICK_EDIT_MODE
#define ENABLE_QUICK_EDIT_MODE 0x0040
#endif
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* === helpers === */
static HANDLE f2h(int fd) {
    if (fd == 0) return GetStdHandle(STD_INPUT_HANDLE);
    if (fd == 1) return GetStdHandle(STD_OUTPUT_HANDLE);
    if (fd == 2) return GetStdHandle(STD_ERROR_HANDLE);
    return (HANDLE)(INT_PTR)_get_osfhandle(fd);
}

/* Terminal resize tracking for select-based polling.
 * __port_select caches last known terminal size. On size change:
 * 1. Sets _terminal_size.signaled flag
 * 2. Writes to _portable_resize_pipe[1] if registered by termbox2
 *
 * This makes termbox2's wait_event receive a resize event.
 */
static struct { unsigned short row, col; int signaled; } _terminal_size = {0, 0, 0};
static int _portable_resize_pipe = -1;

/* termbox2 (or any code) calls this to register its resize pipe write end.
 * __port_select will write a byte to this pipe when terminal resizes. */
void _portable_resize_register_pipe(int write_fd) {
    _portable_resize_pipe = write_fd;
}

int _portable_check_resize(void) {
    CONSOLE_SCREEN_BUFFER_INFO bi;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetConsoleScreenBufferInfo(h, &bi)) {
        unsigned short col = (unsigned short)(bi.srWindow.Right - bi.srWindow.Left + 1);
        unsigned short row = (unsigned short)(bi.srWindow.Bottom - bi.srWindow.Top + 1);
        if (_terminal_size.row == 0) {
            _terminal_size.row = row; _terminal_size.col = col;
        } else if (col != _terminal_size.col || row != _terminal_size.row) {
            _terminal_size.col = col; _terminal_size.row = row;
            _terminal_size.signaled = 1;
            /* Notify registered resize pipe (e.g. termbox2) */
            if (_portable_resize_pipe >= 0) {
                char sig = 1;
                write(_portable_resize_pipe, &sig, 1);
            }
            return 1;
        }
    }
    return 0;
}

/* Returns 1 if terminal resize was detected since last check, clears flag. */
int _portable_resize_signaled(void) {
    int r = _terminal_size.signaled;
    _terminal_size.signaled = 0;
    return r;
}

/* open() wrapper: translate /dev/tty to CON handle via CreateFileA.
 * MSVCRT _open("CON") fails; use CreateFileA + _open_osfhandle instead. */
int open(const char *pathname, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    /* Map POSIX /dev/tty* → Windows device names */
    if (strcmp(pathname, "/dev/tty") == 0) {
        HANDLE h = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) { errno = ENODEV; return -1; }
        int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY);
        if (fd < 0) { CloseHandle(h); return fd; }
        return fd;
    }
    /* Map /dev/ttyS<N> → COM<N+1>  (e.g. /dev/ttyS0 → COM1, /dev/ttyS1 → COM2) */
    if (strncmp(pathname, "/dev/ttyS", 9) == 0) {
        int n = atoi(pathname + 9);
        if (n >= 0 && n < 256) {
            char comname[16];
            sprintf(comname, "\\\\.\\COM%d", n + 1);
            DWORD access = 0;
            if (flags & O_RDWR) access = GENERIC_READ | GENERIC_WRITE;
            else if (flags & O_WRONLY) access = GENERIC_WRITE;
            else access = GENERIC_READ;
            HANDLE h = CreateFileA(comname, access, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) { errno = ENOENT; return -1; }
            int fd = _open_osfhandle((intptr_t)h, _O_RDWR | _O_BINARY);
            if (fd < 0) { CloseHandle(h); return fd; }
            return fd;
        }
    }
    return _open(pathname, flags, mode);
}

/* =================================================================
 *  1.  TERMIOS  (tcgetattr, tcsetattr, cfmakeraw, tcflush, isatty)
 *
 *  Maps between POSIX termios and Windows Console API.
 *  Reference: Cosmopolitan libc tcgetattr-nt.c / tcsetattr-nt.c
 * ================================================================= */

/* isatty: check if fd is a console/serial/char device */
int isatty(int fd) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return 0; }
    DWORD m;
    if (GetConsoleMode(h, &m)) return 1;      /* console */
    DCB dcb;
    if (GetCommState(h, &dcb)) return 1;       /* serial */
    if (GetFileType(h) == FILE_TYPE_CHAR) return 1; /* NUL, CON, etc. */
    errno = ENOTTY;
    return 0;
}

int tcgetattr(int fd, struct termios *t) {
    if (!t) { errno = EFAULT; return -1; }
    memset(t, 0, sizeof(*t));
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }

    /* sensible defaults */
    t->c_cflag = CS8 | CREAD;
    t->c_ispeed = B115200; t->c_ospeed = B115200;
    t->c_cc[VMIN] = 1; t->c_cc[VTIME] = 0; t->c_cc[VEOF] = 4;

    DWORD m;
    if (!GetConsoleMode(h, &m)) {
        /* ── Not a console: try serial port ── */
        DCB dcb; COMMTIMEOUTS cto;
        if (GetCommState(h, &dcb)) {
            /* Map Windows DCB → POSIX termios */
            t->c_cflag |= CREAD | CLOCAL;
            /* Baud rate */
            if (dcb.BaudRate) { t->c_ispeed = dcb.BaudRate; t->c_ospeed = dcb.BaudRate; }
            /* Data bits: DCB.ByteSize → CS5/CS6/CS7/CS8 */
            switch (dcb.ByteSize) {
            case 5: t->c_cflag |= CS5; break;
            case 6: t->c_cflag |= CS6; break;
            case 7: t->c_cflag |= CS7; break;
            default: t->c_cflag |= CS8; break;
            }
            /* Stop bits */
            if (dcb.StopBits == TWOSTOPBITS) t->c_cflag |= CSTOPB;
            else if (dcb.StopBits == ONE5STOPBITS) t->c_cflag |= CSTOPB;
            /* Parity */
            if (dcb.Parity == ODDPARITY)      t->c_cflag |= PARENB | PARODD;
            else if (dcb.Parity == EVENPARITY) t->c_cflag |= PARENB;
            else if (dcb.Parity == MARKPARITY) t->c_cflag |= PARENB | PARODD;
            else if (dcb.Parity == SPACEPARITY) t->c_cflag |= PARENB;
            /* Hardware flow control */
            if (dcb.fOutxCtsFlow || dcb.fRtsControl == RTS_CONTROL_HANDSHAKE)
                t->c_cflag |= CRTSCTS;
            /* Read timeouts → VMIN/VTIME */
            if (GetCommTimeouts(h, &cto)) {
                if (cto.ReadIntervalTimeout == MAXDWORD && cto.ReadTotalTimeoutConstant == 0
                    && cto.ReadTotalTimeoutMultiplier == 0)
                    { t->c_cc[VMIN] = 1; t->c_cc[VTIME] = 0; }
                else if (cto.ReadIntervalTimeout == MAXDWORD)
                    { t->c_cc[VMIN] = 0; t->c_cc[VTIME] = (unsigned char)(cto.ReadTotalTimeoutConstant / 100); }
                else
                    { t->c_cc[VMIN] = 1; t->c_cc[VTIME] = (unsigned char)(cto.ReadIntervalTimeout / 100); }
            }
            return 0;
        }
        /* Not console, not serial — still return 0 for char devices (NUL, CON, etc.) */
        if (GetFileType(h) == FILE_TYPE_CHAR) return 0;
        errno = ENOTTY;
        return -1;
    }

    /* Map Windows console mode flags → termios.
     * GetConsoleMode return a combined mask; input/output flags use
     * independent bit positions so we can check both at once. */
    if (m & ENABLE_LINE_INPUT)       t->c_lflag |= ICANON;
    if (m & ENABLE_ECHO_INPUT)       t->c_lflag |= ECHO;
    if (m & ENABLE_PROCESSED_INPUT)  t->c_lflag |= ISIG;
    if (m & ENABLE_PROCESSED_OUTPUT) t->c_oflag |= OPOST;
    if (!(m & DISABLE_NEWLINE_AUTO_RETURN)) t->c_oflag |= ONLCR;

    return 0;
}

int tcsetattr(int fd, int action, const struct termios *t) {
    if (!t) { errno = EFAULT; return -1; }

    /* Cosmopolitan pattern: ignore fd, use global console handles.
     * SetConsoleMode must be called separately for input and output
     * handles — mixing flag types on one handle (e.g. input flags
     * on CONOUT$) can fail even if GetConsoleMode returns them. */
    DWORD inmode, outmode;
    WINBOOL hasInput = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &inmode);
    WINBOOL hasOutput = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &outmode);

    if (!hasInput && !hasOutput) {
        /* ── Not a console: try serial port ── */
        DCB dcb;
        HANDLE h = f2h(fd);
        if (h != INVALID_HANDLE_VALUE && GetCommState(h, &dcb)) {
            /* Map POSIX termios → Windows DCB */
            /* Baud rate: use c_ispeed or c_ospeed */
            speed_t speed = t->c_ispeed ? t->c_ispeed : (t->c_ospeed ? t->c_ospeed : B115200);
            if (speed > 0) dcb.BaudRate = speed;
            /* Data bits */
            switch (t->c_cflag & CSIZE) {
            case CS5: dcb.ByteSize = 5; break;
            case CS6: dcb.ByteSize = 6; break;
            case CS7: dcb.ByteSize = 7; break;
            default:  dcb.ByteSize = 8; break;
            }
            /* Stop bits */
            dcb.StopBits = (t->c_cflag & CSTOPB) ? TWOSTOPBITS : ONESTOPBIT;
            /* Parity */
            if (t->c_cflag & PARENB)
                dcb.Parity = (t->c_cflag & PARODD) ? ODDPARITY : EVENPARITY;
            else
                dcb.Parity = NOPARITY;
            /* Hardware flow control */
            if (t->c_cflag & CRTSCTS) {
                dcb.fOutxCtsFlow = 1;
                dcb.fRtsControl = RTS_CONTROL_HANDSHAKE;
            } else {
                dcb.fOutxCtsFlow = 0;
                dcb.fRtsControl = RTS_CONTROL_DISABLE;
            }
            dcb.fDtrControl = DTR_CONTROL_ENABLE;
            /* Flush if requested */
            if (action == TCSAFLUSH)
                PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
            if (!SetCommState(h, &dcb)) { errno = EINVAL; return -1; }
            /* Apply read timeouts from VMIN/VTIME */
            COMMTIMEOUTS cto;
            memset(&cto, 0, sizeof(cto));
            if (t->c_cc[VMIN] == 0 && t->c_cc[VTIME] > 0) {
                cto.ReadIntervalTimeout = MAXDWORD;
                cto.ReadTotalTimeoutConstant = (DWORD)t->c_cc[VTIME] * 100;
            } else if (t->c_cc[VMIN] > 0 && t->c_cc[VTIME] > 0) {
                cto.ReadIntervalTimeout = MAXDWORD;
                cto.ReadTotalTimeoutMultiplier = MAXDWORD;
                cto.ReadTotalTimeoutConstant = (DWORD)t->c_cc[VTIME] * 100;
            } else {
                cto.ReadIntervalTimeout = MAXDWORD;
                cto.ReadTotalTimeoutMultiplier = MAXDWORD;
            }
            SetCommTimeouts(h, &cto);
            return 0;
        }
        /* Not console, not serial — return success (e.g. pipe, file) */
        return 0;
    }

    if (action == TCSAFLUSH && hasInput) {
        FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
    }

    /* ── Input mode ── */
    if (hasInput) {
        inmode &= ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                    ENABLE_PROCESSED_INPUT | ENABLE_WINDOW_INPUT |
                    ENABLE_MOUSE_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT);
        inmode |= ENABLE_WINDOW_INPUT;

        if (t->c_lflag & ICANON) {
            inmode |= ENABLE_LINE_INPUT | ENABLE_QUICK_EDIT_MODE;
        } else {
            inmode &= ~ENABLE_QUICK_EDIT_MODE;
        }

        if (t->c_lflag & ECHO) {
            if (t->c_lflag & ICANON)
                inmode |= ENABLE_ECHO_INPUT;
        }

        if (t->c_lflag & ISIG)
            inmode |= ENABLE_PROCESSED_INPUT;

        inmode |= ENABLE_VIRTUAL_TERMINAL_INPUT;
        if (!SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), inmode)) { errno = EINVAL; return -1; }
    }

    /* ── Output mode ── */
    if (hasOutput) {
        outmode |= ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        if (!(t->c_oflag & ONLCR))
            outmode |= DISABLE_NEWLINE_AUTO_RETURN;
        else
            outmode &= ~DISABLE_NEWLINE_AUTO_RETURN;
        if (!SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), outmode)) { errno = EINVAL; return -1; }
    }

    return 0;
}

void cfmakeraw(struct termios *t) {
    t->c_iflag &= ~(IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|ICRNL|IXON);
    t->c_oflag &= ~OPOST;
    t->c_lflag &= ~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
    t->c_cflag &= ~(CSIZE|PARENB); t->c_cflag |= CS8;
    t->c_cc[VMIN]=1; t->c_cc[VTIME]=0;
}
int tcflush(int fd, int qs) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    DWORD flags = 0;
    if (qs == TCIFLUSH || qs == TCIOFLUSH) flags |= PURGE_RXCLEAR;
    if (qs == TCOFLUSH || qs == TCIOFLUSH) flags |= PURGE_TXCLEAR;
    if (flags == 0) { errno = EINVAL; return -1; }
    /* Try PurgeComm first (works for serial ports + console handles) */
    if (PurgeComm(h, flags)) return 0;
    /* Fallback: console input buffer uses FlushConsoleInputBuffer */
    if (qs == TCIFLUSH || qs == TCIOFLUSH) FlushConsoleInputBuffer(h);
    return 0;
}

int tcdrain(int fd) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    if (FlushFileBuffers(h)) return 0;
    errno = ENOTTY;
    return -1;
}

int tcflow(int fd, int action) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    /* Use EscapeCommFunction for serial port flow control */
    switch (action) {
    case TCOOFF: if (EscapeCommFunction(h, SETDTR)) return 0; break;
    case TCOON:  if (EscapeCommFunction(h, CLRDTR)) return 0; break;
    case TCIOFF: if (EscapeCommFunction(h, SETRTS)) return 0; break;
    case TCION:  if (EscapeCommFunction(h, CLRRTS)) return 0; break;
    default: errno = EINVAL; return -1;
    }
    /* Fallback: not a serial device, return success for console */
    DWORD m;
    if (GetConsoleMode(h, &m)) return 0;
    errno = ENOTTY;
    return -1;
}

speed_t cfgetispeed(const struct termios *t) { return t->c_ispeed; }
speed_t cfgetospeed(const struct termios *t) { return t->c_ospeed; }
int cfsetispeed(struct termios *t, speed_t s) { t->c_ispeed = s; return 0; }
int cfsetospeed(struct termios *t, speed_t s) { t->c_ospeed = s; return 0; }

/* =================================================================
 *  2.  FD_SET helpers / SELECT  for console + pipe
 * ================================================================= */
void FD_ZERO_(fd_set *s) { s->fd_count = 0; }
void FD_SET_(int fd, fd_set *s) {
    if (s->fd_count < FD_SETSIZE) s->fd_array[s->fd_count++] = (unsigned)fd;
}
void FD_CLR_(int fd, fd_set *s) {
    unsigned i; for (i=0;i<s->fd_count;i++)
        if (s->fd_array[i]==(unsigned)fd) {
            while (++i<s->fd_count) s->fd_array[i-1]=s->fd_array[i];
            s->fd_count--; return;
        }
}
int FD_ISSET_(int fd, fd_set *s) {
    unsigned i; for (i=0;i<s->fd_count;i++) if (s->fd_array[i]==(unsigned)fd) return 1;
    return 0;
}

int __port_select(int nfds, fd_set *rfds, fd_set *wfds, fd_set *efds, struct timeval *tv) {
    HANDLE handles[64]; int h2f[64], nh=0, i; DWORD ms;
    (void)nfds; (void)wfds; (void)efds;
    if (rfds) {
        int i;
        /* Check terminal resize: on change, _portable_check_resize writes
         * to the registered resize pipe (registered by termbox2's init). */
        _portable_check_resize();
        fd_set result; int rc=0; FD_ZERO(&result);
        for (i=0;i<(int)rfds->fd_count;i++) {
            int fd=(int)rfds->fd_array[i]; HANDLE h=f2h(fd);
            if (h==INVALID_HANDLE_VALUE) continue;
            DWORD ftype = GetFileType(h);
            /* Console handle: peek for buffered input */
            if (ftype == FILE_TYPE_CHAR) {
                INPUT_RECORD ir; DWORD nr;
                if (PeekConsoleInputA(h, &ir, 1, &nr) && nr>0)
                    { FD_SET(fd, &result); rc++; continue; }
            }
            /* Pipe handle: check if data is already available */
            if (ftype == FILE_TYPE_PIPE) {
                DWORD navail = 0;
                if (PeekNamedPipe(h, NULL, 0, NULL, &navail, NULL) && navail > 0)
                    { FD_SET(fd, &result); rc++; continue; }
            }
            handles[nh]=h; h2f[nh]=fd; nh++;
        }
        if (rc>0) { memcpy(rfds, &result, sizeof(fd_set)); return rc; }
        ms=tv?(DWORD)(tv->tv_sec*1000+tv->tv_usec/1000):INFINITE;
        if (nh==0) { if (tv && ms>0) Sleep(ms); FD_ZERO(rfds); return 0; }
        DWORD ret=WaitForMultipleObjects(nh, handles, FALSE, ms);
        if (ret>=WAIT_OBJECT_0 && ret<WAIT_OBJECT_0+(DWORD)nh) {
            int idx=(int)(ret-WAIT_OBJECT_0);
            /* Guard: for pipe handles, PeekNamedPipe confirms real data.
             * Without this guard, WaitForMultipleObjects on empty pipes
             * can spuriously return success on some Windows configs. */
            HANDLE h = handles[idx];
            DWORD navail = 0;
            if (PeekNamedPipe(h, NULL, 0, NULL, &navail, NULL) && navail == 0) {
                /* Spurious wakeup on empty pipe — treat as timeout */
                FD_ZERO(rfds);
                return 0;
            }
            FD_ZERO(rfds); FD_SET(h2f[idx],rfds); return 1; }
        if (ret==WAIT_TIMEOUT) { FD_ZERO(rfds); return 0; }
        errno=EINTR; return -1;
    }
    if (tv) { ms=(DWORD)(tv->tv_sec*1000+tv->tv_usec/1000); if (ms>0) Sleep(ms); }
    return 0;
}

/* =================================================================
 *  3.  IOCTL (TIOCGWINSZ)
 * ================================================================= */
int ioctl(int fd, unsigned long req, ...) {
    HANDLE h; CONSOLE_SCREEN_BUFFER_INFO bi;
    void *ap; va_list vl; va_start(vl, req); ap=va_arg(vl,void*); va_end(vl);
    if (req==TIOCGWINSZ) {
        struct winsize *w=(struct winsize*)ap;
        if (!w) { errno=EFAULT; return -1; }
        h=f2h(fd>=0?fd:1);
        if (h==INVALID_HANDLE_VALUE) { errno=EBADF; return -1; }
        memset(w,0,sizeof(*w));
        if (GetConsoleScreenBufferInfo(h,&bi)) {
            w->ws_col=(unsigned short)(bi.srWindow.Right-bi.srWindow.Left+1);
            w->ws_row=(unsigned short)(bi.srWindow.Bottom-bi.srWindow.Top+1);
        } else { w->ws_col=80; w->ws_row=25; }
        return 0;
    }
    errno=EINVAL; return -1;
}

/* =================================================================
 *  4.  SIGACTION / SIGWINCH
 *
 *  SIGWINCH (window resize) is not natively supported on Windows.
 *  We store the handler but don't wire SetConsoleCtrlHandler to it,
 *  since that fires on Ctrl+C/close, NOT on resize. For resize
 *  detection, use ioctl(TIOCGWINSZ) polling or tb_invalidate().
 * ================================================================= */
#define _SIGWINCH 28
static void (*_sw_handler)(int)=NULL;
static void (*_int_handler)(int)=NULL;

static BOOL WINAPI _ctrl_h(DWORD t) {
    switch (t) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        if (_int_handler && _int_handler != SIG_DFL && _int_handler != SIG_IGN)
            _int_handler(SIGINT);
        return TRUE; /* handled */
    default:
        return FALSE; /* pass to next handler */
    }
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
    if (sig==_SIGWINCH) {
        if (old) { old->sa_handler=_sw_handler; old->sa_flags=0; }
        if (act) _sw_handler=act->sa_handler;
        /* SIGWINCH not wired to any Windows event — see comment above */
        return 0;
    }
    if (sig==SIGINT) {
        void *prev = _int_handler;
        if (old) { old->sa_handler=_int_handler; old->sa_flags=0; }
        if (act) {
            _int_handler=act->sa_handler;
            /* CRT signal() for raise(); SetConsoleCtrlHandler for Ctrl+C */
            if (act->sa_handler==SIG_DFL||act->sa_handler==SIG_IGN) {
                signal(sig, act->sa_handler);
                SetConsoleCtrlHandler(_ctrl_h, FALSE);
            } else {
                signal(sig, act->sa_handler);
                SetConsoleCtrlHandler(_ctrl_h, TRUE);
            }
            (void)prev;
        }
        return 0;
    }
    if (old) { void(*o)(int)=signal(sig,act?act->sa_handler:SIG_DFL); if(o==SIG_ERR)return -1; old->sa_handler=o;old->sa_flags=0; }
    else if(act) { if(signal(sig,act->sa_handler)==SIG_ERR)return -1; }
    return 0;
}

/* =================================================================
 *  5.  DLFCN  (dlopen, dlsym, dlclose, dlerror)
 * ================================================================= */
void *dlopen(const char *fn, int flags) {
    (void)flags;
    return (void*)LoadLibraryA(fn);
}
void *dlsym(void *h, const char *sym) {
    return (void*)GetProcAddress((HMODULE)h, sym);
}
int dlclose(void *h) {
    return FreeLibrary((HMODULE)h) ? 0 : -1;
}
char *dlerror(void) {
    static char buf[256];
    DWORD e = GetLastError();
    if (e == 0) return NULL;
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM, NULL, e, 0, buf, sizeof(buf), NULL);
    return buf;
}

/* =================================================================
 *  6.  PTHREAD  (simplified)
 * ================================================================= */
typedef struct { void *(*fn)(void*); void *arg; } thunk_t;
static DWORD WINAPI _thread_thunk(LPVOID p) {
    thunk_t *t = (thunk_t*)p;
    void *(*fn)(void*) = t->fn;
    void *arg = t->arg;
    free(t);
    return (DWORD)(INT_PTR)fn(arg);
}
int pthread_create(pthread_t *th, const void *attr, void *(*fn)(void*), void *arg) {
    (void)attr; thunk_t *t = (thunk_t*)malloc(sizeof(thunk_t));
    if (!t) return -1;
    t->fn = fn; t->arg = arg;
    *th = CreateThread(NULL, 0, _thread_thunk, t, 0, NULL);
    return *th ? 0 : -1;
}
int pthread_join(pthread_t th, void **ret) {
    WaitForSingleObject(th, INFINITE);
    if (ret) { DWORD r; GetExitCodeThread(th, &r); *ret = (void*)(INT_PTR)r; }
    CloseHandle(th); return 0;
}
int pthread_detach(pthread_t th) {
    /* Windows：detach = 释放句柄，线程自行回收 */
    CloseHandle(th); return 0;
}
int pthread_mutex_init(pthread_mutex_t *m, const void *a) {
    (void)a;
    InitializeCriticalSection((CRITICAL_SECTION*)m);
    m->dummy[6] = _PTHREAD_MUTEX_MAGIC; /* mark initialized, safely after CRITICAL_SECTION */
    return 0;
}
int pthread_mutex_lock(pthread_mutex_t *m) {
    /* Lazy init for PTHREAD_MUTEX_INITIALIZER */
    if (m->dummy[6] != _PTHREAD_MUTEX_MAGIC)
        pthread_mutex_init(m, NULL);
    EnterCriticalSection((CRITICAL_SECTION*)m);
    return 0;
}
int pthread_mutex_unlock(pthread_mutex_t *m) {
    LeaveCriticalSection((CRITICAL_SECTION*)m);
    return 0;
}
int pthread_mutex_destroy(pthread_mutex_t *m) {
    DeleteCriticalSection((CRITICAL_SECTION*)m);
    m->dummy[6] = 0; /* clear magic */
    return 0;
}

int sem_init(sem_t *s, int p, unsigned v) { (void)p; *s = CreateSemaphoreA(NULL, v, 0x7FFFFFFF, NULL); return *s ? 0 : -1; }
int sem_wait(sem_t *s) { return WaitForSingleObject(*s, INFINITE)==WAIT_OBJECT_0 ? 0 : -1; }
int sem_post(sem_t *s) { return ReleaseSemaphore(*s, 1, NULL) ? 0 : -1; }
int sem_destroy(sem_t *s) { CloseHandle(*s); return 0; }

/* =================================================================
 *  7.  SYS/MMAN  (mmap, munmap)
 * ================================================================= */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    DWORD flProtect = 0, flAlloc = MEM_RESERVE|MEM_COMMIT;
    (void)fd; (void)off; /* anonymous only */
    if (!(flags & MAP_ANONYMOUS)) { fprintf(stderr,"mmap: file-backed not supported\n"); errno=ENODEV; return MAP_FAILED; }
    if (prot & PROT_WRITE) flProtect = PAGE_READWRITE;
    else if (prot & PROT_READ) flProtect = PAGE_READONLY;
    else flProtect = PAGE_NOACCESS;
    if (prot & PROT_EXEC) flProtect = PAGE_EXECUTE_READWRITE;
    void *p = VirtualAlloc(addr, len, flAlloc, flProtect);
    return p ? p : MAP_FAILED;
}
int munmap(void *addr, size_t len) {
    (void)len;
    return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
}

/* =================================================================
 *  8.  POLL
 * ================================================================= */
int poll(struct pollfd *fds, nfds_t n, int ms) {
    HANDLE handles[64]; int h2i[64], nh=0, ready=0;
    for (nfds_t i=0; i<n; i++) { fds[i].revents = 0; }
    for (nfds_t i=0; i<n; i++) {
        if (fds[i].fd < 0) continue;
        HANDLE h = f2h(fds[i].fd);
        if (h == INVALID_HANDLE_VALUE || !(fds[i].events & POLLIN)) continue;
        DWORD ftype = GetFileType(h);
        if (ftype == FILE_TYPE_CHAR) {
            INPUT_RECORD ir; DWORD nr;
            if (PeekConsoleInputA(h, &ir, 1, &nr) && nr>0)
                { fds[i].revents = POLLIN; ready++; continue; }
        }
        if (ftype == FILE_TYPE_PIPE) {
            DWORD navail = 0;
            if (PeekNamedPipe(h, NULL, 0, NULL, &navail, NULL) && navail > 0)
                { fds[i].revents = POLLIN; ready++; continue; }
        }
        handles[nh]=h; h2i[nh]=(int)i; nh++;
    }
    if (ready>0) return ready;
    if (nh==0) { if (ms>0) Sleep((DWORD)ms); return 0; }
    DWORD ret = WaitForMultipleObjects(nh, handles, FALSE, ms<0?INFINITE:(DWORD)ms);
    if (ret>=WAIT_OBJECT_0 && ret<WAIT_OBJECT_0+(DWORD)nh) {
        int idx=h2i[ret-WAIT_OBJECT_0];
        /* Guard: for pipe handles, confirm real data (avoid spurious wakeup) */
        HANDLE h = handles[ret-WAIT_OBJECT_0];
        DWORD navail = 0;
        if (PeekNamedPipe(h, NULL, 0, NULL, &navail, NULL) && navail == 0)
            return 0;
        fds[idx].revents=POLLIN; return 1; }
    if (ret==WAIT_TIMEOUT) return 0;
    errno=EINTR; return -1;
}

/* =================================================================
 *  9.  GLOB
 * ================================================================= */
int glob(const char *pat, int flags, int (*errf)(const char*,int), glob_t *g) {
    WIN32_FIND_DATAA fd; HANDLE h; int n=0, cap=16; char dir[1024]=".";
    (void)errf; (void)flags;
    memset(g,0,sizeof(*g));
    g->gl_pathv = (char**)malloc(cap * sizeof(char*));
    if (!g->gl_pathv) return GLOB_NOMATCH;
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { free(g->gl_pathv); g->gl_pathv=NULL; return GLOB_NOMATCH; }
    do {
        if (n >= cap) { cap*=2; g->gl_pathv=(char**)realloc(g->gl_pathv,cap*sizeof(char*)); }
        g->gl_pathv[n++] = strdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    g->gl_pathc = n;
    return 0;
}
void globfree(glob_t *g) {
    if (g->gl_pathv) { for (size_t i=0; i<g->gl_pathc; i++) free(g->gl_pathv[i]); free(g->gl_pathv); }
    memset(g,0,sizeof(*g));
}

/* =================================================================
 *  10.  UNISTD  (getpid, usleep, getline, getopt, pread, pwrite, fsync, pipe)
 * ================================================================= */
int getpid(void) { return (int)GetCurrentProcessId(); }
unsigned int sleep(unsigned int s) { Sleep(s*1000); return 0; }
int usleep(unsigned int us) { Sleep(us/1000 + (us%1000?1:0)); return 0; }

/* pipe: Windows CreatePipe → CRT file descriptors.
 * Also works with select() via f2h → WaitForMultipleObjects. */
int pipe(int pipefd[2]) {
    HANDLE hRead, hWrite;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        errno = EMFILE;
        return -1;
    }
    pipefd[0] = _open_osfhandle((intptr_t)hRead, _O_RDONLY | _O_BINARY);
    if (pipefd[0] == -1) {
        CloseHandle(hRead); CloseHandle(hWrite);
        errno = EMFILE;
        return -1;
    }
    pipefd[1] = _open_osfhandle((intptr_t)hWrite, _O_WRONLY | _O_BINARY);
    if (pipefd[1] == -1) {
        int e = errno;
        close(pipefd[0]);
        CloseHandle(hWrite);
        errno = e;
        return -1;
    }
    return 0;
}

ssize_t getline(char **p, size_t *n, FILE *stream) {
    if (!p || !n || !stream) { errno=EINVAL; return -1; }
    if (!*p) { *n = 256; *p = (char*)malloc(*n); if (!*p) return -1; }
    size_t i = 0; int c;
    while ((c = fgetc(stream)) != EOF) {
        if (i+1 >= *n) { *n *= 2; char *t = (char*)realloc(*p, *n); if (!t) return -1; *p = t; }
        (*p)[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i==0 && c==EOF) return -1;
    (*p)[i] = '\0';
    return (ssize_t)i;
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    DWORD n; OVERLAPPED ov = {0};
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    if (!ReadFile(h, buf, (DWORD)count, &n, &ov)) return -1;
    return (ssize_t)n;
}
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    DWORD n; OVERLAPPED ov = {0};
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    if (!WriteFile(h, buf, (DWORD)count, &n, &ov)) return -1;
    return (ssize_t)n;
}
int fsync(int fd) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    return FlushFileBuffers(h) ? 0 : -1;
}

/* getopt (simplified) */
char *optarg = NULL; int optind = 1, opterr = 1, optopt = 0;
int getopt(int argc, char *const argv[], const char *os) {
    static int pos = 0;
    for (;;) {
        if (optind >= argc || !argv[optind] || argv[optind][0] != '-' || argv[optind][1] == '\0') {
            pos = 0; return -1;
        }
        if (strcmp(argv[optind], "--") == 0) {
            optind++; pos = 0; return -1;
        }
        if (pos == 0) pos = 1;
        char c = argv[optind][pos];
        if (c == '\0') { optind++; pos = 0; continue; }
        pos++;
        const char *p = strchr(os, c);
        if (!p) {
            optopt = c;
            if (opterr) fprintf(stderr,"%s: illegal option -- %c\n", argv[0], c);
            return '?';
        }
        if (p[1] == ':') {
            if (argv[optind][pos]) {
                optarg = (char*)(argv[optind] + pos);
            } else {
                optind++;
                if (optind >= argc) {
                    optopt = c;
                    if (opterr) fprintf(stderr,"%s: option requires argument -- %c\n", argv[0], c);
                    return '?';
                }
                optarg = argv[optind];
            }
            optind++; pos = 0;
        }
        return c;
    }
}

/* =================================================================
 *  11.  STRING extensions
 * ================================================================= */
char *strdup(const char *s) { if(!s)return NULL; size_t n=strlen(s)+1; char *d=(char*)malloc(n); return d?memcpy(d,s,n):NULL; }
char *strndup(const char *s, size_t n) {
    if(!s)return NULL; size_t len=strnlen(s,n); char *d=(char*)malloc(len+1);
    if(!d)return NULL; memcpy(d,s,len); d[len]='\0'; return d;
}
char *strsep(char **sp, const char *delim) {
    if(!sp||!*sp)return NULL; char *s=*sp,*e=s+strcspn(s,delim);
    if(*e) *e++='\0'; else e=NULL; *sp=e; return s;
}
/* POSIX strtok_r — 线程安全版 strtok (与 include/string.h 内联版同语义) */
char *strtok_r(char *str, const char *delim, char **saveptr) {
    if (!str) str = *saveptr;
    if (!str) return NULL;
    str += strspn(str, delim);
    if (!*str) { *saveptr = NULL; return NULL; }
    char *tok = str;
    char *end = strpbrk(tok, delim);
    if (end) { *end = '\0'; *saveptr = end + 1; }
    else *saveptr = NULL;
    return tok;
}
void *memrchr(const void *s, int c, size_t n) {
    const unsigned char *p=(const unsigned char*)s; while(n--) if(p[n]==(unsigned char)c) return (void*)(p+n);
    return NULL;
}
char *strcasestr(const char *hay, const char *ndl) {
    if(!*ndl)return(char*)hay;
    size_t nl=strlen(ndl);
    for(;*hay;hay++) { size_t i; for(i=0;i<nl;i++) if(tolower((unsigned char)hay[i])!=tolower((unsigned char)ndl[i])) break;
        if(i==nl)return(char*)hay; }
    return NULL;
}
int strerror_r(int en, char *buf, size_t blen) {
    return strerror_s(buf, blen, en) ? -1 : 0;
}

/* =================================================================
 *  12.  STDIO extensions (asprintf, vasprintf)
 * ================================================================= */
int vasprintf(char **sp, const char *fmt, va_list ap) {
    int n = _vscprintf(fmt, ap);
    if (n < 0) return -1;
    *sp = (char*)malloc(n + 1);
    if (!*sp) return -1;
    return vsprintf(*sp, fmt, ap);
}
int asprintf(char **sp, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int n = vasprintf(sp, fmt, ap);
    va_end(ap); return n;
}

/* =================================================================
 *  13.  DIRENT (opendir/readdir/closedir/rewinddir + scandir/alphasort)
 * ================================================================= */

/* DIR 实现（匹配 include/dirent.h 的 portable 布局：d_name 定长） */
typedef struct _DIR {
    HANDLE hFind;
    WIN32_FIND_DATAA data;
    struct dirent ent;
    int first;
    char path[1024];
} DIR;

DIR *opendir(const char *name) {
    if (!name) { errno = ENOENT; return NULL; }
    DIR *d = (DIR*)calloc(1, sizeof(DIR));
    if (!d) { errno = ENOMEM; return NULL; }
    char pat[2048];
    _snprintf(pat, sizeof(pat), "%s\\*", name);
    strncpy(d->path, pat, sizeof(d->path) - 1);
    d->path[sizeof(d->path) - 1] = '\0';
    d->hFind = FindFirstFileA(pat, &d->data);
    if (d->hFind == INVALID_HANDLE_VALUE) {
        free(d); errno = ENOENT; return NULL;
    }
    d->first = 1;
    return d;
}

struct dirent *readdir(DIR *d) {
    if (!d) return NULL;
    if (d->first) {
        d->first = 0;
    } else {
        if (!FindNextFileA(d->hFind, &d->data)) return NULL;
    }
    strncpy(d->ent.d_name, d->data.cFileName, sizeof(d->ent.d_name) - 1);
    d->ent.d_name[sizeof(d->ent.d_name) - 1] = '\0';
    return &d->ent;
}

int closedir(DIR *d) {
    if (!d) return -1;
    if (d->hFind != INVALID_HANDLE_VALUE) FindClose(d->hFind);
    free(d);
    return 0;
}

void rewinddir(DIR *d) {
    if (!d) return;
    FindClose(d->hFind);
    d->hFind = FindFirstFileA(d->path, &d->data);
    d->first = 1;
}

int alphasort(const struct dirent **a, const struct dirent **b) {
    return strcmp((*a)->d_name, (*b)->d_name);
}
int scandir(const char *dir, struct dirent ***nl,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **))
{
    WIN32_FIND_DATAA fd; char pat[2048];
    _snprintf(pat,sizeof(pat),"%s\\*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int n = 0, cap = 16;
    struct dirent **list = (struct dirent**)malloc(cap * sizeof(struct dirent*));
    if (!list) { FindClose(h); return -1; }
    do {
        struct dirent *d = (struct dirent*)malloc(sizeof(struct dirent));
        if (!d) break;
        strncpy(d->d_name, fd.cFileName, sizeof(d->d_name)-1);
        d->d_name[sizeof(d->d_name)-1] = '\0';
        if (!filter || filter(d)) {
            if (n >= cap) { cap*=2; list=(struct dirent**)realloc(list,cap*sizeof(struct dirent*)); }
            list[n++] = d;
        } else free(d);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (compar) qsort(list, n, sizeof(struct dirent*),
        (int(*)(const void*,const void*))compar);
    *nl = list;
    return n;
}

/* =================================================================
 *  14.  GETTIMEOFDAY
 * ================================================================= */
int gettimeofday(struct timeval *__restrict__ tv, void *__restrict__ tz) {
    (void)tz;
    if (!tv) return 0;
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) { QueryPerformanceFrequency(&freq);
        if (freq.QuadPart == 0) freq.QuadPart = 10000000; }
    QueryPerformanceCounter(&now);
    tv->tv_sec  = (long)(now.QuadPart / freq.QuadPart);
    tv->tv_usec = (long)(((now.QuadPart % freq.QuadPart) * 1000000) / freq.QuadPart);
    return 0;
}

/* =================================================================
 *  15.  STUBS — fork, exec, epoll (print warnings)
 * ================================================================= */
pid_t fork(void) {
    fprintf(stderr, "WARNING: fork() is not supported on Windows — returning -1\n");
    errno = ENOSYS; return -1;
}
/* execvp/execv: already provided by MSVCRT <process.h>. Not redefined here. */
int epoll_create(int size) {
    (void)size;
    fprintf(stderr, "WARNING: epoll is Linux-specific; use poll() instead — returning -1\n");
    errno = ENOSYS; return -1;
}
int epoll_wait(int epfd, void *events, int maxevents, int timeout) {
    (void)epfd; (void)events; (void)maxevents; (void)timeout;
    fprintf(stderr, "WARNING: epoll is Linux-specific; use poll() instead — returning -1\n");
    errno = ENOSYS; return -1;
}

/* =================================================================
 *  16.  STDLIB extensions (setenv, unsetenv, realpath, mkstemp, posix_memalign, random/srandom)
 * ================================================================= */
int setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && getenv(name)) return 0;
    return _putenv_s(name, value ? value : "");
}
int unsetenv(const char *name) { return _putenv_s(name, ""); }

char *realpath(const char *path, char *resolved) {
    if (!resolved) resolved = (char*)malloc(PATH_MAX);
    if (!resolved) return NULL;
    if (!GetFullPathNameA(path, PATH_MAX, resolved, NULL)) { free(resolved); return NULL; }
    return resolved;
}

int mkstemp(char *templ) {
    char *p = _mktemp(templ);
    if (!p) return -1;
    return _open(p, _O_CREAT|_O_RDWR|_O_BINARY|_O_TEMPORARY, _S_IREAD|_S_IWRITE);
}

int posix_memalign(void **memptr, size_t alignment, size_t size) {
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    if (alignment & (alignment-1)) return EINVAL;
    *memptr = _aligned_malloc(size, alignment);
    return *memptr ? 0 : ENOMEM;
}
void posix_memalign_free(void *p) { if (p) _aligned_free(p); }

static unsigned long _rng_state = 1;
long random(void) {
    _rng_state = _rng_state * 1103515245 + 12345;
    return (long)((_rng_state >> 16) & 0x7FFFFFFF);
}
void srandom(unsigned int seed) { _rng_state = seed; }

/* =================================================================
 *  17.  TIME extensions (nanosleep, clock_gettime)
 *  NOTE: skip for embedded GCC build — MinGW winpthread provides these
 * ================================================================= */
#ifndef _STRUCT_TIMESPEC
#if !defined(_TIMESPEC_DEFINED) && !defined(STRUCT_TIMESPEC) && !defined(_TIMESPEC_)
struct timespec {
    long tv_sec;
    long tv_nsec;
};
#endif
#endif
#if !defined(__MINGW32__) && !defined(__MINGW64__) && !defined(TCC_PORTABLE_EMBEDDED)
int nanosleep(const struct timespec *req, struct timespec *rem) {
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
    DWORD ms = (DWORD)(req->tv_sec * 1000 + req->tv_nsec / 1000000);
    if (ms == 0 && req->tv_nsec > 0) ms = 1;
    Sleep(ms);
    return 0;
}
int clock_gettime(int clk_id, struct timespec *tp) {
    static LARGE_INTEGER freq = {0};
    LARGE_INTEGER now;
    (void)clk_id;
    if (freq.QuadPart == 0) { QueryPerformanceFrequency(&freq); if (freq.QuadPart==0) freq.QuadPart=10000000; }
    QueryPerformanceCounter(&now);
    tp->tv_sec  = (long)(now.QuadPart / freq.QuadPart);
    tp->tv_nsec = (long)(((now.QuadPart % freq.QuadPart) * 1000000000LL) / freq.QuadPart);
    return 0;
}
#endif

/* =================================================================
 *  18.  UNISTD additions (ftruncate, symlink, readlink, link, chown)
 * ================================================================= */
int ftruncate(int fd, off_t length) {
    HANDLE h = f2h(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    LARGE_INTEGER li; li.QuadPart = length;
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) { errno = EINVAL; return -1; }
    return SetEndOfFile(h) ? 0 : -1;
}
#ifndef SYMBOLIC_LINK_FLAG_DIRECTORY
#define SYMBOLIC_LINK_FLAG_DIRECTORY 0x1
#endif
typedef BOOLEAN (WINAPI *CSLA_t)(LPCSTR, LPCSTR, DWORD);
int symlink(const char *target, const char *linkpath) {
    static CSLA_t pCSLA = NULL;
    if (!pCSLA) {
        HMODULE k = GetModuleHandleA("kernel32.dll");
        pCSLA = (CSLA_t)GetProcAddress(k, "CreateSymbolicLinkA");
    }
    if (!pCSLA) {
        fprintf(stderr, "WARNING: symlink() not available — returning -1\n");
        errno = ENOSYS; return -1;
    }
    DWORD flags = (GetFileAttributesA(target) & FILE_ATTRIBUTE_DIRECTORY)
        ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
    if (pCSLA(linkpath, target, flags)) return 0;
    DWORD e = GetLastError();
    if (e == ERROR_PRIVILEGE_NOT_HELD)
        fprintf(stderr, "WARNING: symlink() requires admin or Developer Mode — returning -1\n");
    else
        fprintf(stderr, "WARNING: symlink() failed (err=%lu) — returning -1\n", e);
    errno = (e == ERROR_PRIVILEGE_NOT_HELD) ? EACCES : ENOSYS;
    return -1;
}
ssize_t readlink(const char *pathname, char *buf, size_t bufsiz) {
    (void)pathname; (void)buf; (void)bufsiz;
    fprintf(stderr, "WARNING: readlink() is not supported on Windows — returning -1\n");
    errno = ENOSYS; return -1;
}
typedef BOOL (WINAPI *CHLA_t)(LPCSTR, LPCSTR, LPSECURITY_ATTRIBUTES);
int link(const char *oldpath, const char *newpath) {
    static CHLA_t pCHLA = NULL;
    if (!pCHLA) {
        HMODULE k = GetModuleHandleA("kernel32.dll");
        pCHLA = (CHLA_t)GetProcAddress(k, "CreateHardLinkA");
    }
    if (!pCHLA) {
        fprintf(stderr, "WARNING: link() not available — returning -1\n");
        errno = ENOSYS; return -1;
    }
    if (pCHLA(newpath, oldpath, NULL)) return 0;
    fprintf(stderr, "WARNING: link() requires NTFS — returning -1\n");
    errno = ENOSYS; return -1;
}
int chown(const char *pathname, unsigned int owner, unsigned int group) {
    (void)pathname; (void)owner; (void)group;
    return 0;
}

/* =================================================================
 *  19.  SYSLOG stubs
 * ================================================================= */
void openlog(const char *ident, int option, int facility) {
    (void)ident; (void)option; (void)facility;
}
void syslog(int priority, const char *format, ...) {
    (void)priority;
    va_list ap; va_start(ap, format);
    vfprintf(stderr, format, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}
void closelog(void) { /* no-op */ }

/* =================================================================
 *  20.  STAT/MKDIR POSIX compat
 * ================================================================= */

/* POSIX 双参 mkdir（Windows _mkdir 是单参，mode 忽略） */
int mkdir(const char *path, unsigned mode) {
    (void)mode;
    return _mkdir(path);
}

/* lstat: Windows 无 POSIX symlink 语义，等同 stat */
int lstat(const char *path, struct stat *buf) {
    return stat(path, buf);
}

/* =================================================================
 *  21.  ENCODING — port_to_utf8
 * =================================================================
 * 把本地编码字符串转 UTF-8（自动检测）：合法 UTF-8 直通，
 * 否则按系统本地编码（Windows: CP_ACP/GBK；Linux: 假设 UTF-8）转换。
 * 返回 malloc 字符串（直通时返回副本）；调用者 free。 */

static int port_is_valid_utf8(const char *s) {
    const unsigned char *p = (const unsigned char*)s;
    while (*p) {
        if (*p < 0x80) { p++; continue; }
        int n = 0;
        unsigned char c = *p;
        if (c >= 0xC2 && c <= 0xDF) n = 1;      /* 2 字节（排除 0xC0/0xC1 过度编码） */
        else if (c >= 0xE0 && c <= 0xEF) n = 2; /* 3 字节 */
        else if (c >= 0xF0 && c <= 0xF4) n = 3; /* 4 字节（排除 0xF5..0xFF 超范围） */
        else return 0;
        for (int i = 1; i <= n; i++) {
            if ((p[i] & 0xC0) != 0x80) return 0;
        }
        /* 下限/上限检查：拒绝过度编码、UTF-16 代理区、超出 U+10FFFF */
        if (n == 2) {
            if (c == 0xE0 && p[1] < 0xA0) return 0;   /* 3 字节过度编码 */
            if (c == 0xED && p[1] >= 0xA0) return 0;  /* 代理区 D800-DFFF */
        } else if (n == 3) {
            if (c == 0xF0 && p[1] < 0x90) return 0;   /* 4 字节过度编码 */
            if (c == 0xF4 && p[1] > 0x8F) return 0;   /* 超出 U+10FFFF */
        }
        p += n + 1;
    }
    return 1;
}

char *port_to_utf8(const char *s) {
    if (!s) return NULL;
    if (port_is_valid_utf8(s)) {
        size_t n = strlen(s) + 1;
        char *out = (char*)malloc(n);
        if (out) memcpy(out, s, n);
        return out;
    }
#ifdef _WIN32
    {
        int wlen = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
        if (wlen <= 0) return _strdup(s);
        wchar_t *w = (wchar_t*)malloc((size_t)wlen * sizeof(wchar_t));
        if (!w) return _strdup(s);
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, wlen);
        int ulen = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
        char *out = (char*)malloc((size_t)ulen);
        if (out) WideCharToMultiByte(CP_UTF8, 0, w, -1, out, ulen, NULL, NULL);
        free(w);
        return out ? out : _strdup(s);
    }
#else
    /* Linux：假定 locale 已 UTF-8，直通（现代系统默认） */
    return _strdup(s);
#endif
}

/* 控制台输出切 UTF-8（Windows: SetConsoleOutputCP(65001)；Linux: no-op）。
 * 由应用在启动时调用，避免 UTF-8 输出在 GBK 控制台乱码。 */
void port_set_console_utf8(void) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#else
    /* no-op：POSIX 终端默认 UTF-8 */
#endif
}

#endif /* NO_PORTABLE_POLYFILL */
