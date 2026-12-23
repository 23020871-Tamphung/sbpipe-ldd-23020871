#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEV       "/dev/sbpipe0"
#define N_WRITERS 4
#define N_READERS 4

struct __attribute__((packed)) msg {
    uint32_t magic;
    uint32_t writer_id;
    uint32_t seq;
    uint32_t checksum;
    uint8_t  payload[48];
};

static _Atomic int stop_flag = 0;
static _Atomic uint64_t total_sent = 0;
static _Atomic uint64_t total_recv = 0;
static _Atomic int errors = 0;

/* Theo doi max seq va tong so ban tin cua tung writer (khong phu thuoc thu tu lock user-space) */
static uint32_t max_seq[N_WRITERS];
static uint64_t recv_per_writer[N_WRITERS];
static uint64_t sent_per_writer[N_WRITERS];
static pthread_mutex_t stat_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t calc_checksum(const struct msg *m) {
    uint32_t c = m->magic ^ m->writer_id ^ m->seq;
    for (int i = 0; i < 48; i++)
        c = c * 31 + m->payload[i];
    return c;
}

static void *writer_fn(void *arg) {
    uint32_t id = (uint32_t)(uintptr_t)arg;
    int fd = open(DEV, O_WRONLY);
    if (fd < 0) { perror("open writer"); errors++; return NULL; }

    uint32_t seq = 0;
    while (!stop_flag) {
        struct msg m;
        m.magic = 0x53425050U;
        m.writer_id = id;
        m.seq = seq++;
        memset(m.payload, (int)('A' + id), sizeof(m.payload));
        m.checksum = calc_checksum(&m);

        ssize_t n = write(fd, &m, sizeof(m));
        if (n != (ssize_t)sizeof(m)) {
            if (n < 0 && errno == EINTR) continue;
            fprintf(stderr, "writer %u write=%zd errno=%d\n", id, n, errno);
            errors++;
            break;
        }
        total_sent++;
    }
    sent_per_writer[id] = seq;
    close(fd);
    return NULL;
}

static void *reader_fn(void *arg) {
    (void)arg;
    int fd = open(DEV, O_RDONLY);
    if (fd < 0) { perror("open reader"); errors++; return NULL; }

    struct msg m;
    while (1) {
        ssize_t n = read(fd, &m, sizeof(m));
        if (n == 0) break; /* EOF khi tat ca writer dong */
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("read");
            errors++;
            break;
        }
        if (n != (ssize_t)sizeof(m)) {
            fprintf(stderr, "short/torn read: %zd bytes\n", n);
            errors++;
            break;
        }
        if (m.magic != 0x53425050U || m.writer_id >= N_WRITERS ||
            m.checksum != calc_checksum(&m)) {
            fprintf(stderr, "corrupted msg! magic=0x%x wid=%u seq=%u\n",
                    m.magic, m.writer_id, m.seq);
            errors++;
            break;
        }

        pthread_mutex_lock(&stat_lock);
        recv_per_writer[m.writer_id]++;
        if (m.seq + 1 > max_seq[m.writer_id])
            max_seq[m.writer_id] = m.seq + 1;
        pthread_mutex_unlock(&stat_lock);

        total_recv++;
    }
    close(fd);
    return NULL;
}

int main(int argc, char **argv) {
    int duration = (argc > 1) ? atoi(argv[1]) : 60;
    pthread_t wt[N_WRITERS], rt[N_READERS];

    printf("Running 4W+4R stress test for %d seconds (sizeof(msg)=%zu)...\n",
           duration, sizeof(struct msg));

    for (int i = 0; i < N_READERS; i++)
        pthread_create(&rt[i], NULL, reader_fn, (void *)(uintptr_t)i);
    for (int i = 0; i < N_WRITERS; i++)
        pthread_create(&wt[i], NULL, writer_fn, (void *)(uintptr_t)i);

    sleep((unsigned int)duration);
    stop_flag = 1;

    for (int i = 0; i < N_WRITERS; i++)
        pthread_join(wt[i], NULL);
    for (int i = 0; i < N_READERS; i++)
        pthread_join(rt[i], NULL);

    for (int i = 0; i < N_WRITERS; i++) {
        printf("  writer %d: sent=%lu recv=%lu max_seq=%u\n",
               i, (unsigned long)sent_per_writer[i],
               (unsigned long)recv_per_writer[i], max_seq[i]);
        if (sent_per_writer[i] != recv_per_writer[i] ||
            sent_per_writer[i] != max_seq[i]) {
            errors++;
        }
    }

    printf("sent=%lu recv=%lu errors=%d\n",
           (unsigned long)total_sent, (unsigned long)total_recv, (int)errors);
    if (errors > 0 || total_sent != total_recv) {
        puts("FAIL");
        return 1;
    }
    puts("PASS");
    return 0;
}
