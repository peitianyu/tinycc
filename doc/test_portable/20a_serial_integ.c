/**
 * 20a_serial_integ.c — 串口集成测试（需要虚拟串口对）
 *
 * 测试真实数据传输。需要 com0com 或物理回环:
 *   安装 com0com: https://sourceforge.net/projects/com0com/
 *   创建一对: COM2 ↔ COM3
 *   测试:  20a_serial_integ.exe COM2 COM3
 *   物理回环: 将 USB-TTL 的 TX 接 RX，传 COM 设备名
 *
 * 编译:
 *   tcc -w 20a_serial_integ.c -o 20a_serial_integ.exe
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <termios.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define TEST_ITERATIONS 5
#define TEST_BUF_SIZE   1024

/* Helper: configure port as 115200 8N1 raw, set 1s timeout */
static int configure_port(int fd, speed_t baud) {
    struct termios t;
    memset(&t, 0, sizeof(t));

    if (tcgetattr(fd, &t) != 0) {
        printf("  FAIL: tcgetattr: errno=%d\n", errno);
        return 0;
    }
    printf("  tcgetattr: initial ispeed=%u ospeed=%u\n",
           cfgetispeed(&t), cfgetospeed(&t));

    cfmakeraw(&t);
    cfsetispeed(&t, baud);
    cfsetospeed(&t, baud);
    /* 1 second timeout for reads */
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 10;  /* 1.0s */

    if (tcsetattr(fd, TCSANOW, &t) != 0) {
        printf("  FAIL: tcsetattr: errno=%d\n", errno);
        return 0;
    }

    /* Verify round-trip */
    struct termios t2;
    memset(&t2, 0, sizeof(t2));
    if (tcgetattr(fd, &t2) != 0) {
        printf("  FAIL: tcgetattr after set: errno=%d\n", errno);
        return 0;
    }
    if (cfgetispeed(&t2) != baud) {
        printf("  FAIL: cfgetispeed=%u expected %u\n", cfgetispeed(&t2), baud);
        return 0;
    }
    if (cfgetospeed(&t2) != baud) {
        printf("  FAIL: cfgetospeed=%u expected %u\n", cfgetospeed(&t2), baud);
        return 0;
    }
    printf("  configured %d baud, 8N1 raw\n", baud);
    return 1;
}

static int test_tx_rx(int fd_tx, int fd_rx, const char *label) {
    printf("\n  --- %s ---\n", label);

    /* Test 1: Simple string echo */
    const char *msg = "Hello Serial Port! 0123456789";
    int len = (int)strlen(msg);

    /* Drain any stale data */
    tcflush(fd_rx, TCIFLUSH);

    ssize_t nw = write(fd_tx, msg, len);
    if (nw != len) {
        printf("  FAIL: write returned %zd expected %d (errno=%d)\n", nw, len, errno);
        return 0;
    }
    printf("  wrote %zd bytes: \"%s\"\n", nw, msg);

    /* Wait for transmission to complete */
    if (tcdrain(fd_tx) != 0) {
        printf("  FAIL: tcdrain: errno=%d\n", errno);
        return 0;
    }
    printf("  tcdrain OK\n");

    /* Small delay to let data arrive */
    usleep(50000);  /* 50ms */

    /* Read back */
    char buf[TEST_BUF_SIZE];
    memset(buf, 0, sizeof(buf));
    ssize_t nr = read(fd_rx, buf, sizeof(buf) - 1);
    if (nr <= 0) {
        printf("  FAIL: read returned %zd (errno=%d)\n", nr, errno);
        return 0;
    }
    printf("  read %zd bytes: \"%s\"\n", nr, buf);

    if (nr != len || memcmp(buf, msg, len) != 0) {
        printf("  FAIL: data mismatch\n");
        printf("    expected: \"%s\"\n", msg);
        printf("    got:      \"%s\"\n", buf);
        return 0;
    }
    return 1;
}

static int test_multiple_messages(int fd_tx, int fd_rx) {
    printf("\n  --- multiple messages ---\n");
    int ok = 1;

    for (int i = 0; i < TEST_ITERATIONS; i++) {
        char txbuf[64];
        snprintf(txbuf, sizeof(txbuf), "MSG-%03d:abcdefghij", i);
        int len = (int)strlen(txbuf);

        tcflush(fd_rx, TCIFLUSH);
        ssize_t nw = write(fd_tx, txbuf, len);
        if (nw != len) { printf("  FAIL: write #%d\n", i); ok = 0; break; }
        tcdrain(fd_tx);
        usleep(50000);

        char rxbuf[64];
        memset(rxbuf, 0, sizeof(rxbuf));
        ssize_t nr = read(fd_rx, rxbuf, sizeof(rxbuf) - 1);
        if (nr != len || memcmp(rxbuf, txbuf, len) != 0) {
            printf("  FAIL: mismatch #%d: expected \"%s\" got \"%s\"\n", i, txbuf, rxbuf);
            ok = 0; break;
        }
    }
    if (ok) printf("  all %d messages OK\n", TEST_ITERATIONS);
    return ok;
}

static int test_speed_switch(int fd_tx, int fd_rx) {
    printf("\n  --- speed switch ---\n");

    speed_t speeds[] = { B9600, B19200, B38400, B57600, B115200 };
    int ok = 1;

    for (int i = 0; i < 5; i++) {
        /* Configure both ports to same speed */
        if (!configure_port(fd_tx, speeds[i]) || !configure_port(fd_rx, speeds[i])) {
            ok = 0; break;
        }
        tcflush(fd_rx, TCIFLUSH);
        const char *ping = "PING";
        write(fd_tx, ping, 4);
        tcdrain(fd_tx);
        usleep(100000);  /* 100ms at lower speeds */
        char buf[8] = {0};
        ssize_t nr = read(fd_rx, buf, 7);
        if (nr != 4 || memcmp(buf, "PING", 4) != 0) {
            printf("  FAIL: speed %u: expected PING got \"%s\" (%zd bytes)\n",
                   speeds[i], buf, nr);
            ok = 0; break;
        }
        printf("  %u baud OK\n", speeds[i]);
    }
    if (ok) printf("  all speeds OK\n");
    return ok;
}

static int test_tcflush_drain(int fd_tx, int fd_rx) {
    printf("\n  --- tcflush test ---\n");

    /* Write some data but flush it before sending */
    const char *msg = "SHOULD_NOT_ARRIVE";
    write(fd_tx, msg, (int)strlen(msg));
    int r = tcflush(fd_tx, TCOFLUSH);
    if (r != 0) {
        printf("  FAIL: tcflush(TCOFLUSH) returned %d\n", r);
        return 0;
    }
    printf("  tcflush(TCOFLUSH) OK (flushed %d bytes)\n", (int)strlen(msg));

    /* Verify nothing arrived on receiver */
    tcflush(fd_rx, TCIFLUSH);
    usleep(100000);
    char buf[64] = {0};
    ssize_t nr = read(fd_rx, buf, sizeof(buf) - 1);
    if (nr > 0) {
        printf("  FAIL: data arrived after flush: \"%s\"\n", buf);
        return 0;
    }
    printf("  confirmed no data after flush\n");

    /* Flush receiver input */
    r = tcflush(fd_rx, TCIFLUSH);
    printf("  tcflush(TCIFLUSH) = %d\n", r);
    r = tcflush(fd_rx, TCIOFLUSH);
    printf("  tcflush(TCIOFLUSH) = %d\n", r);

    return 1;
}

int main(int argc, char **argv) {
    int passed = 0, total = 0;
    const char *tx_name, *rx_name;

    printf("=== 20a_serial_integ ===\n");

    /* Parse arguments: 20a_serial_integ.exe [TX_COM] [RX_COM] */
    if (argc >= 3) {
        tx_name = argv[1];
        rx_name = argv[2];
    } else {
        /* Default: use /dev/ttyS1 (COM2) and /dev/ttyS2 (COM3) */
        tx_name = "/dev/ttyS1";
        rx_name = "/dev/ttyS2";
        printf("  Using default ports: %s → %s\n", tx_name, rx_name);
        printf("  Usage: %s <TX_DEV> <RX_DEV>\n", argv[0]);
        printf("  e.g.:  %s COM2 COM3\n", argv[0]);
        printf("  e.g.:  %s /dev/ttyS1 /dev/ttyS2\n\n", argv[0]);
    }

    /* Try to open both ports */
    int fd_tx = open(tx_name, O_RDWR);
    if (fd_tx < 0) {
        printf("[SKIP] Cannot open TX port '%s' (errno=%d)\n", tx_name, errno);
        printf("  → Install com0com or provide a serial port pair\n");
        printf("Result: 0/1 (SKIPPED)\n\n");
        return 0; /* Not a failure — hardware not available */
    }
    printf("Opened TX: %s → fd=%d\n", tx_name, fd_tx);

    int fd_rx = open(rx_name, O_RDWR);
    if (fd_rx < 0) {
        printf("[SKIP] Cannot open RX port '%s' (errno=%d)\n", rx_name, errno);
        close(fd_tx);
        printf("Result: 0/1 (SKIPPED)\n\n");
        return 0;
    }
    printf("Opened RX: %s → fd=%d\n", rx_name, fd_rx);

    /* Configure both ports */
    if (!configure_port(fd_tx, B115200) || !configure_port(fd_rx, B115200)) {
        printf("[FAIL] Port configuration failed\n");
        close(fd_tx); close(fd_rx);
        printf("Result: 0/1\n\n");
        return 1;
    }

    /* Run actual tests */
    { int r = test_tx_rx(fd_tx, fd_rx, "simple echo");         if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_multiple_messages(fd_tx, fd_rx);             if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_speed_switch(fd_tx, fd_rx);                  if (r >= 0) { total++; if (r) passed++; } }
    { int r = test_tcflush_drain(fd_tx, fd_rx);                 if (r >= 0) { total++; if (r) passed++; } }

    close(fd_tx);
    close(fd_rx);
    printf("Result: %d/%d\n\n", passed, total);
    return (passed == total) ? 0 : 1;
}
