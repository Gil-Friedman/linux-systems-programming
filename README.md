# Linux systems programming

Two C programs explore the same question at different scales. How can independent workers preserve ordering when Linux decides who runs next?

| Program | Workers | Shared state | Ordering guarantee |
| --- | --- | --- | --- |
| [Ordered IPC](src/ordered_ipc.c) | 2 writer processes and 10 reader processes | Anonymous shared mapping, offsets and semaphores | One copy of each input line, in order, in each output stream |
| [Bounded queue](src/monitor.c) | One producer and one consumer thread | Four-slot ring buffer and a semaphore-based monitor | The consumer verifies every item in FIFO order |

## Run on Linux

Use a C11 compiler, GNU Make, POSIX threads and Python 3 for the tests. No third-party Python packages are needed.

```sh
make demo
make test
```

### Ordered IPC

```sh
make
./build/ordered_ipc examples/lines.txt writers.txt
cat writers.txt
```

For input lines `alpha`, `beta` and `gamma`, one possible run is:

| Console | writers.txt |
| --- | --- |
| Reader #3: alpha | Writer #1: alpha |
| Reader #3: beta | Writer #2: beta |
| Reader #6: gamma | Writer #1: gamma |

Worker IDs can change on each run. One worker may process the entire file. Each stream preserves line order independently.

The parent loads the input once into a shared `mmap` region before calling `fork`. Writers hold a semaphore while claiming the next offset and emitting the whole line. A counting semaphore tracks published lines. Readers use a separate lock and read the shared text directly. After the writers finish, the parent sends enough wakeups for every reader to exit, including when the input is empty.

**Input contract.** Use regular text files up to 64 MiB with LF or CRLF endings. The output path must be new. Lines receive an ID prefix and an LF terminator. A failed run can leave a partial file. Both output paths serialize writes intentionally, so the exercise prioritizes ordering over throughput.

### Bounded queue

```sh
./build/monitor 100000
# Verified 100000 items in FIFO order (capacity 4)
```

A producer waits on `not_full` and a consumer waits on `not_empty`. When a waiting thread exists, the current owner signals that thread without unlocking the monitor for newcomers. The awakened thread resumes inside the critical section. This handoff is implemented with semaphores and waiter counts.

## Tests

[The test suite](tests/check.py) validates both output streams, checks worker IDs and uses timeouts to catch stalls. Cases include an empty file, repeated and blank lines, UTF-8, CRLF, a 128 KiB line and 10,000 ordered records. The monitor runs with 1, 4, 5 and 100,000 items to exercise the ring boundary. Invalid inputs and accidental overwrites are also checked.

## Background

Adapted from operating systems coursework at Ben-Gurion University of the Negev. This portfolio edition packages the original process and monitor exercises as standalone C programs with command-line input, error handling, automated tests and a repeatable build.
