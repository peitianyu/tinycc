/**
 * 20_serial_unit.c — 串口 API 单元测试（不需要硬件）
 *
 * 验证:
 *   1. cfsetispeed/cfsetospeed 读写一致性
 *   2. cfmakeraw + speed 组合
 *   3. tcflush/tcdrain/tcflow 参数校验
 *   4. open("/dev/ttyS*") 路径映射
 *
 * 编译:
 *   tcc -w 20_serial_unit.c -o 20_serial_unit.exe
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <termios.h>

static int test_speed_roundtrip(void) {
    struct termios t;
    int ok = 1;

    memset(&t, 0, sizeof(t));

    /* cfsetispeed / cfgetispeed */
    cfsetispeed(&t, B115200);
    if (cfgetispeed(&t) != B115200) {
        printf("  FAIL: cfsetispeed(115200) cfgetispeed=%d\n", cfgetispeed(&t));
        ok = 0;
    }

    cfsetispeed(&t, B9600);
    if (cfgetispeed(&t) != B9600) {
        printf("  FAIL: cfsetispeed(9600) cfgetispeed=%d\n", cfgetispeed(&t));
        ok = 0;
    }

    /* cfsetospeed / cfgetospeed */
    cfsetospeed(&t, B38400);
    if (cfgetospeed(&t) != B38400) {
        printf("  FAIL: cfsetospeed(38400) cfgetospeed=%d\n", cfgetospeed(&t));
        ok = 0;
    }

    /* Independent: input and output speeds can differ */
    cfsetispeed(&t, B19200);
    cfsetospeed(&t, B57600);
    if (cfgetispeed(&t) != B19200 || cfgetospeed(&t) != B57600) {
        printf("  FAIL: independent speeds not preserved\n");
        ok = 0;
    }

    /* B0 is valid (hang up) */
    cfsetispeed(&t, B0);
    cfsetospeed(&t, B0);
    if (cfgetispeed(&t) != B0 || cfgetospeed(&t) != B0) {
        printf("  FAIL: B0 not preserved\n");
        ok = 0;
    }

    if (ok) printf("  speed roundtrip OK\n");
    return ok;
}

static int test_cfmakeraw_with_speed(void) {
    struct termios t;
    memset(&t, 0xFF, sizeof(t)); /* fill with junk */

    cfmakeraw(&t);
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);

    int ok = 1;
    /* cfmakeraw should clear these */
    if (t.c_iflag & (IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|ICRNL|IXON)) {
        printf("  FAIL: cfmakeraw didn't clear c_iflag bits\n"); ok = 0;
    }
    if (t.c_oflag & OPOST) {
        printf("  FAIL: cfmakeraw didn't clear OPOST\n"); ok = 0;
    }
    if (t.c_lflag & (ECHO|ECHONL|ICANON|ISIG|IEXTEN)) {
        printf("  FAIL: cfmakeraw didn't clear c_lflag bits\n"); ok = 0;
    }
    if (t.c_cc[VMIN] != 1 || t.c_cc[VTIME] != 0) {
        printf("  FAIL: cfmakeraw VMIN=%d VTIME=%d (expected 1,0)\n",
               t.c_cc[VMIN], t.c_cc[VTIME]); ok = 0;
    }
    if (!(t.c_cflag & CS8)) {
        printf("  FAIL: cfmakeraw didn't set CS8\n"); ok = 0;
    }
    /* Speed should be preserved through cfmakeraw */
    if (cfgetispeed(&t) != B115200 || cfgetospeed(&t) != B115200) {
        printf("  FAIL: speed lost through cfmakeraw\n"); ok = 0;
    }

    if (ok) printf("  cfmakeraw + speed OK\n");
    return ok;
}

static int test_tcflush_bad_args(void) {
    /* tcflush with bad fd should set errno */
    int r = tcflush(-1, TCIFLUSH);
    if (r == 0) {
        printf("  FAIL: tcflush(-1) should fail\n"); return 0;
    }
    r = tcflush(0, 99); /* invalid queue selector */
    if (r == 0) {
        printf("  FAIL: tcflush(0,99) should fail\n"); return 0;
    }
    printf("  tcflush bad args OK\n");
    return 1;
}

static int test_tcflow_bad_args(void) {
    int r = tcflow(-1, TCOON);
    if (r == 0) { printf("  FAIL: tcflow(-1) should fail\n"); return 0; }
    r = tcflow(0, 99);
    if (r == 0) { printf("  FAIL: tcflow(0,99) should fail\n"); return 0; }
    printf("  tcflow bad args OK\n");
    return 1;
}

static int test_tcdrain_bad_args(void) {
    int r = tcdrain(-1);
    if (r == 0) { printf("  FAIL: tcdrain(-1) should fail\n"); return 0; }
    printf("  tcdrain bad args OK\n");
    return 1;
}

static int test_open_dev_ttyS(void) {
    /* /dev/ttyS99 should not exist (COM100 is extremely unlikely) */
    int fd = open("/dev/ttyS99", O_RDWR);
    if (fd >= 0) {
        /* Unexpectedly found a serial port — close and report */
        printf("  WARNING: /dev/ttyS99 unexpectedly opened (COM100 exists)\n");
        close(fd);
        return 1; /* Don't fail — the system just has many COM ports */
    }
    if (errno == ENOENT || errno == ENODEV) {
        printf("  open(/dev/ttyS99) correctly returned error (errno=%d)\n", errno);
        return 1;
    }
    printf("  FAIL: unexpected errno=%d\n", errno);
    return 0;
}

static int test_open_dev_tty(void) {
    /* /dev/tty should always open (maps to CONOUT$) */
    int fd = open("/dev/tty", O_RDWR);
    if (fd < 0) {
        printf("  FAIL: /dev/tty couldn't open: errno=%d\n", errno);
        return 0;
    }
    close(fd);
    printf("  open(/dev/tty) OK\n");
    return 1;
}

int main(void) {
    int passed = 0, total = 0;

    printf("=== 20_serial_unit ===\n");

    { int r = test_speed_roundtrip();      if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_cfmakeraw_with_speed();  if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_tcflush_bad_args();      if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_tcflow_bad_args();       if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_tcdrain_bad_args();      if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_open_dev_ttyS();         if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_open_dev_tty();          if (r >= 0) { total++; if (r) passed++; } }

    printf("Result: %d/%d\n\n", passed, total);
    return (passed == total) ? 0 : 1;
}
