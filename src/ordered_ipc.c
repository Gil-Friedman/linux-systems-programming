#define _GNU_SOURCE
#include <limits.h>
#include <signal.h>
#include <errno.h>      // errno, EINTR
#include <fcntl.h>      // open, O_*
#include <semaphore.h>  // sem_t, sem_init, sem_wait, sem_post
#include <stdio.h>      // snprintf, perror
#include <stdlib.h>     // malloc, free, exit
#include <string.h>     // memcpy, memset, strlen
#include <sys/mman.h>   // mmap, munmap
#include <sys/stat.h>   // fstat, struct stat
#include <sys/wait.h>   // waitpid
#include <unistd.h>     // fork, read, write, close
#include <sys/types.h>  // pid_t




enum { NUM_WRITERS = 2, NUM_READERS = 10 };

typedef struct {
    sem_t writer_mutex;   // protects next_to_write + output write (keeps order)
    sem_t reader_mutex;   // protects next_to_read + printing (keeps order)
    sem_t items;          // counts how many lines are available to readers

    int total_lines;
    int next_to_write;
    int next_to_read;

    // followed in memory by:
    // int offsets[total_lines];
    // char data[file_size+1];
} shared_t;

static void die(const char *msg) {
    perror(msg);
    exit(1);
}

static ssize_t write_all(int fd, const void *buf, size_t n) {
    const char *p = (const char *)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w == 0) { errno = EIO; return -1; }
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += (size_t)w;
        left -= (size_t)w;
    }
    return (ssize_t)n;
}

static char *read_entire_file(const char *path, size_t *out_size) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("open input");

    struct stat st;
    if (fstat(fd, &st) < 0) die("stat input");

    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 64*1024*1024) {
        fprintf(stderr, "Expected a regular text file up to 64 MiB.\n");
        exit(1);
    }
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1);
    if (!buf) die("malloc(file buffer)");

    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            die("read input");
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);

    buf[got] = '\0';
    if (memchr(buf, 0, got)) {
        fprintf(stderr, "Input contains a NUL byte.\n");
        free(buf);
        exit(1);
    }
    *out_size = got;
    return buf;
}

static int count_lines(const char *buf, size_t sz) {
    if (sz == 0) return 0;
    int lines = 0;
    for (size_t i = 0; i < sz; i++) {
        if (buf[i] == '\n') lines++;
    }
    if (buf[sz - 1] != '\n') lines++;
    return lines;
}

static void normalize_crlf(char *s) {
    size_t n = strlen(s);
    if (n > 0 && s[n - 1] == '\r') s[n - 1] = '\0';
}

static void acquire(sem_t *sem) {
    while (sem_wait(sem) < 0) {
        if (errno != EINTR) die("sem_wait");
    }
}

static void writer_process(int writer_id, shared_t *sh, int out_fd) {
    int *offsets = (int *)((char *)sh + sizeof(shared_t));
    char *data = (char *)(offsets + sh->total_lines);

    for (;;) {
        acquire(&sh->writer_mutex);

        if (sh->next_to_write >= sh->total_lines) {
            if (sem_post(&sh->writer_mutex) < 0) die("sem_post(writer_mutex)");
            break;
        }

        int idx = sh->next_to_write++;
        const char *line = data + offsets[idx];

        // build output line safely (dynamic if needed)
        const char *prefix_fmt = "Writer #%d: ";
        char prefix[64];
        int pn = snprintf(prefix, sizeof(prefix), prefix_fmt, writer_id);
        if (pn < 0) pn = 0;

        if (write_all(out_fd, prefix, (size_t)pn) < 0) die("write output");
        if (write_all(out_fd, line, strlen(line)) < 0) die("write output");
        if (write_all(out_fd, "\n", 1) < 0) die("write output");

        if (sem_post(&sh->writer_mutex) < 0) die("sem_post(writer_mutex)");
        if (sem_post(&sh->items) < 0) die("sem_post(items)");
    }

    _exit(0);
}

static void reader_process(int reader_id, shared_t *sh) {
    int *offsets = (int *)((char *)sh + sizeof(shared_t));
    char *data = (char *)(offsets + sh->total_lines);

    for (;;) {
        acquire(&sh->items);

        acquire(&sh->reader_mutex);

        if (sh->next_to_read >= sh->total_lines) {
            if (sem_post(&sh->reader_mutex) < 0) die("sem_post(reader_mutex)");
            break;
        }

        int idx = sh->next_to_read++;
        const char *line = data + offsets[idx];

        const char *prefix_fmt = "Reader #%d: ";
        char prefix[64];
        int pn = snprintf(prefix, sizeof(prefix), prefix_fmt, reader_id);
        if (pn < 0) pn = 0;

        if (write_all(STDOUT_FILENO, prefix, (size_t)pn) < 0) die("write(stdout)");
        if (write_all(STDOUT_FILENO, line, strlen(line)) < 0) die("write(stdout)");
        if (write_all(STDOUT_FILENO, "\n", 1) < 0) die("write(stdout)");

        if (sem_post(&sh->reader_mutex) < 0) die("sem_post(reader_mutex)");
    }

    _exit(0);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s INPUT NEW_OUTPUT\n", argv[0]);
        return 2;
    }
    size_t file_sz = 0;
    char *file_buf = read_entire_file(argv[1], &file_sz);
    int total_lines = count_lines(file_buf, file_sz);

    size_t shm_size = sizeof(shared_t) + (size_t)total_lines * sizeof(int) + (file_sz + 1);
    shared_t *sh = (shared_t *)mmap(NULL, shm_size, PROT_READ | PROT_WRITE,
                                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (sh == MAP_FAILED) die("mmap(shared)");

    memset(sh, 0, sizeof(*sh));
    sh->total_lines = total_lines;

    int *offsets = (int *)((char *)sh + sizeof(shared_t));
    char *data = (char *)(offsets + total_lines);

    memcpy(data, file_buf, file_sz + 1);
    free(file_buf);

    // parse lines in-place
    int li = 0;
    if (total_lines > 0) {
        offsets[li++] = 0;
        for (size_t i = 0; i < file_sz; i++) {
            if (data[i] == '\n') {
                data[i] = '\0';
                normalize_crlf(data + offsets[li - 1]);
                if (li < total_lines) offsets[li++] = (int)(i + 1);
            }
        }
        normalize_crlf(data + offsets[li - 1]);
    }

    // process-shared semaphores
    if (sem_init(&sh->writer_mutex, 1, 1) < 0) die("sem_init(writer_mutex)");
    if (sem_init(&sh->reader_mutex, 1, 1) < 0) die("sem_init(reader_mutex)");
    if (sem_init(&sh->items, 1, 0) < 0) die("sem_init(items)");

    /* O_EXCL keeps existing files intact, even when INPUT == NEW_OUTPUT. */
    int out_fd = open(argv[2], O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (out_fd < 0) die("create output");
    pid_t children[NUM_WRITERS + NUM_READERS] = {0};
    int writers_left = NUM_WRITERS, live = 0;
    int failed = 0;
    for (int i = 0; i < NUM_WRITERS + NUM_READERS; ++i) {
        pid_t child = fork();
        if (child < 0) { perror("fork"); failed = 1; break; }
        if (!child) {
            if (i < NUM_WRITERS) writer_process(i + 1, sh, out_fd);
            close(out_fd);
            reader_process(i - NUM_WRITERS + 1, sh);
        }
        children[i] = child;
        ++live;
    }

    /* Reap either kind of worker so a failed lock holder cannot stall the rest. */
    while (live && !failed) {
        int status;
        pid_t done = waitpid(-1, &status, 0);
        if (done < 0 && errno == EINTR) continue;
        if (done < 0) { perror("waitpid"); failed = 1; break; }
        --live;
        for (int i = 0; i < NUM_WRITERS + NUM_READERS; ++i) {
            if (children[i] != done) continue;
            children[i] = 0;
            if (i < NUM_WRITERS && --writers_left == 0) {
                for (int j = 0; j < NUM_READERS; ++j)
                    if (sem_post(&sh->items) < 0) failed = 1;
            }
            break;
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status)) failed = 1;
    }
    if (failed) {
        for (int i = 0; i < NUM_WRITERS + NUM_READERS; ++i)
            if (children[i] > 0) kill(children[i], SIGTERM);
        while (live > 0) {
            if (waitpid(-1, NULL, 0) > 0) --live;
            else if (errno != EINTR) break;
        }
    }
    if (close(out_fd) < 0) failed = 1;
    sem_destroy(&sh->writer_mutex);
    sem_destroy(&sh->reader_mutex);
    sem_destroy(&sh->items);
    munmap(sh, shm_size);
    return failed;
}
