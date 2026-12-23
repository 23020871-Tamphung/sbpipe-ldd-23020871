#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"

static void fail(const char *msg) {
    fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", msg, errno, strerror(errno));
    exit(1);
}

int main(void) {
    char buf[128];
    int fd0, fd1;

    /* 1. lseek phai tra ESPIPE */
    fd0 = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd0 < 0) fail("open DEV0");
    if (lseek(fd0, 0, SEEK_SET) != -1 || errno != ESPIPE)
        fail("lseek must return ESPIPE");
    puts("[OK] TC13: lseek -> ESPIPE");

    /* 2. poll khi rong: chi POLLOUT */
    struct pollfd pfd = { .fd = fd0, .events = POLLIN | POLLOUT };
    if (poll(&pfd, 1, 100) <= 0 || !(pfd.revents & POLLOUT) || (pfd.revents & POLLIN))
        fail("poll empty should be POLLOUT only");
    puts("[OK] TC11: poll empty -> POLLOUT");

    /* 3. O_NONBLOCK read khi rong va con writer -> EAGAIN */
    if (read(fd0, buf, 16) != -1 || errno != EAGAIN)
        fail("nonblock read on empty should return EAGAIN");
    puts("[OK] TC07: O_NONBLOCK read -> EAGAIN");

    /* 4. Hai thiet bi doc lap */
    fd1 = open(DEV1, O_RDWR | O_NONBLOCK);
    if (fd1 < 0) fail("open DEV1");
    if (write(fd0, "HELLO", 5) != 5) fail("write HELLO to dev0");
    if (read(fd1, buf, 16) != -1 || errno != EAGAIN)
        fail("dev1 must not see dev0 data");
    puts("[OK] TC01: independent devices");

    /* 5. poll khi co du lieu -> POLLIN */
    if (poll(&pfd, 1, 100) <= 0 || !(pfd.revents & POLLIN))
        fail("poll with data should have POLLIN");
    puts("[OK] TC12: poll data -> POLLIN");

    /* 6. EFAULT khong lam hong du lieu */
    if (write(fd0, (void *)0xdeadbeef, 4) != -1 || errno != EFAULT)
        fail("bad write pointer must return EFAULT");
    ssize_t n = read(fd0, buf, sizeof(buf));
    if (n != 5 || memcmp(buf, "HELLO", 5) != 0)
        fail("FIFO data corrupted after EFAULT");
    puts("[OK] TC02/TC10: FIFO & EFAULT keep buffer intact");

    /* 7. EOF khi het writer va rong */
    close(fd0);
    int rfd = open(DEV0, O_RDONLY);
    if (rfd < 0) fail("open DEV0 readonly");
    if (read(rfd, buf, sizeof(buf)) != 0) fail("expected EOF when no writer");
    puts("[OK] TC04: EOF when buffer empty & no writer");

    close(rfd);
    close(fd1);
    puts("=== ALL BASIC TESTS PASS ===");
    return 0;
}
