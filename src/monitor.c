#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- semaphore helpers ---------- */
static void down(sem_t *s) {
    while (sem_wait(s) != 0) {
        if (errno != EINTR) { perror("sem_wait"); exit(1); }
    }
}
static void up(sem_t *s) {
    if (sem_post(s) != 0) { perror("sem_post"); exit(1); }
}

/* Each condition has a private semaphore and a waiter count. */

typedef struct {
    int count;
    sem_t s;
} Cond;

typedef struct {
    sem_t mutex; /* control access to monitor */
} Monitor;

static void enter_monitor(Monitor *m) {
    down(&m->mutex); /* only one-at-a-time */
}

/* Signal and leave. A woken thread owns the monitor immediately. */
static void leave_with_signal(Monitor *m, Cond *c) {
    if (c->count == 0) {
        up(&m->mutex);
    } else {
        c->count--;
        up(&c->s);
    }
}

static void wait(Monitor *m, Cond *c) {
    c->count++;      /* count waiting threads */
    up(&m->mutex);   /* allow other threads */
    down(&c->s);     /* block on the condition */
}

/* ---------- init helpers ---------- */
static void monitor_init(Monitor *m) {
    if (sem_init(&m->mutex, 0, 1) != 0) { perror("sem_init(mutex)"); exit(1); }
}

static void cond_init(Cond *c) {
    c->count = 0;
    if (sem_init(&c->s, 0, 0) != 0) { perror("sem_init(cond.s)"); exit(1); }
}

/* =========================================================
   Producer-Consumer custom monitor
   ========================================================= */
#define QSIZE 4

typedef struct {
    Monitor m;
    Cond not_full;
    Cond not_empty;

    int q[QSIZE];
    int head, tail, size;
} PCMonitor;

static void pc_monitor_init(PCMonitor *pc) {
    monitor_init(&pc->m);
    cond_init(&pc->not_full);
    cond_init(&pc->not_empty);
    pc->head = pc->tail = pc->size = 0;
}

/* Producer puts one item (wait if full) */
static void produce(PCMonitor *pc, int item) {
    enter_monitor(&pc->m);

    while (pc->size == QSIZE) {
        wait(&pc->m, &pc->not_full);
        /* awakened thread continues inside monitor (baton passing) */
    }

    pc->q[pc->tail] = item;
    pc->tail = (pc->tail + 1) % QSIZE;
    pc->size++;

    /* wake a consumer if any, else just leave */
    leave_with_signal(&pc->m, &pc->not_empty);
}

/* Consumer consumes one item (wait if empty) */
static int consume(PCMonitor *pc) {
    enter_monitor(&pc->m);

    while (pc->size == 0) {
        wait(&pc->m, &pc->not_empty);
    }

    int item = pc->q[pc->head];
    pc->head = (pc->head + 1) % QSIZE;
    pc->size--;

    /* wake a producer if any, else just leave */
    leave_with_signal(&pc->m, &pc->not_full);
    return item;
}

static PCMonitor pc;
static int iterations = 10;

static void *producer_thread(void *arg) {
    (void)arg;
    for (int i = 0; i < iterations; ++i) produce(&pc, i);
    return NULL;
}

static void *consumer_thread(void *arg) {
    (void)arg;
    for (int i = 0; i < iterations; ++i) {
        int item = consume(&pc);
        if (item != i) {
            fprintf(stderr, "Expected %d, received %d\n", i, item);
            exit(1);
        }
    }
    return NULL;
}

static void check(int code) {
    if (code) { fprintf(stderr, "pthread: %s\n", strerror(code)); exit(1); }
}

int main(int argc, char **argv) {
    if (argc > 2) return 2;
    if (argc == 2) {
        char *end;
        long n = strtol(argv[1], &end, 10);
        if (*end || n < 1 || n > 10000000) {
            fprintf(stderr, "Expected 1 to 10000000 items.\n");
            return 2;
        }
        iterations = (int)n;
    }
    pc_monitor_init(&pc);
    pthread_t p, c;
    check(pthread_create(&p, NULL, producer_thread, NULL));
    check(pthread_create(&c, NULL, consumer_thread, NULL));
    check(pthread_join(p, NULL));
    check(pthread_join(c, NULL));
    sem_destroy(&pc.m.mutex);
    sem_destroy(&pc.not_full.s);
    sem_destroy(&pc.not_empty.s);
    if (pc.size) return 1;
    printf("Verified %d items in FIFO order (capacity %d)\n", iterations, QSIZE);
    return 0;
}
