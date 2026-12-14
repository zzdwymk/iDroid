// SPDX-License-Identifier: GPL-3.0-or-later
// Independent phase-3 probe. Native socket/futex/pthread paths are NOT Mach IPC.
// Apple builds use actual Mach APIs; compile -DIDROID_GUEST=1 for ikernel guests.
// No firmware/state files, networking, production hooks, priorities or affinities.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/futex.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/semaphore.h>
#endif

#define SCHEMA "idroid.phase3.v1"
#define MAX_PAYLOAD 4096
#define WAIT_SECONDS 2
#if defined(IDROID_GUEST) && !defined(__APPLE__)
#error IDROID_GUEST needs the iOS SDK, not Android/Linux headers
#endif
#if defined(IDROID_GUEST)
#define BACKEND "ikernel-guest"
#elif defined(__APPLE__)
#define BACKEND "xnu-native"
#elif defined(__ANDROID__)
#define BACKEND "android-native"
#else
#define BACKEND "linux-native"
#endif

struct Sample { uint64_t wall, cpu; int cpu_ok; };
static unsigned iterations = 1000, warmup = 100, payload = 64;
static struct Sample *samples;

static void die(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fputs("phase3 probe: ", stderr);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    exit(2);
}
static void check(int code, const char *what) {
    if (code) die("%s: code=%d", what, code);
}
static uint64_t wall_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) die("CLOCK_MONOTONIC: %s", strerror(errno));
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}
static int cpu_now(uint64_t *value) {
#if defined(__linux__)
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return 0;
    *value = (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
    return 1;
#else
    // ikernel's getrusage is zero-filled and thread_info is not implemented.
    // Do not promote a successful guest clock call or fabricated zero to CPU data.
    (void)value;
    return 0;
#endif
}
static struct timespec deadline(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts)) die("CLOCK_REALTIME: %s", strerror(errno));
    ts.tv_sec += WAIT_SECONDS;
    return ts;
}
static void emit(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
#if defined(IDROID_GUEST)
    // ikernel forwards guest stderr with --log trap --only ikernel_phase3_probe.
    fputs("IDROID_PHASE3 ", stderr);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
#else
    vprintf(fmt, args);
    putchar('\n');
#endif
    va_end(args);
}
static void skip(const char *name, const char *reason) {
    emit("{\"schema\":\"%s\",\"kind\":\"skip\",\"backend\":\"%s\",\"case\":\"%s\",\"reason\":\"%s\"}",
         SCHEMA, BACKEND, name, reason);
}
static void report(const char *name, unsigned bytes) {
    // No per-sample output inside measured batches.
    for (unsigned i = 0; i < iterations; ++i) {
        if (samples[i].cpu_ok)
            emit("{\"schema\":\"%s\",\"kind\":\"sample\",\"backend\":\"%s\",\"case\":\"%s\",\"iteration\":%u,\"payload_bytes\":%u,\"wall_ns\":%" PRIu64 ",\"caller_cpu_ns\":%" PRIu64 "}",
                 SCHEMA, BACKEND, name, i, bytes, samples[i].wall, samples[i].cpu);
        else
            emit("{\"schema\":\"%s\",\"kind\":\"sample\",\"backend\":\"%s\",\"case\":\"%s\",\"iteration\":%u,\"payload_bytes\":%u,\"wall_ns\":%" PRIu64 ",\"caller_cpu_ns\":null}",
                 SCHEMA, BACKEND, name, i, bytes, samples[i].wall);
    }
}
static struct Sample begin_sample(void) {
    struct Sample result = {0, 0, 0};
    result.wall = wall_now();
    result.cpu_ok = cpu_now(&result.cpu);
    return result;
}
static void end_sample(struct Sample start, unsigned i) {
    uint64_t cpu = 0;
    int ok = cpu_now(&cpu);
    uint64_t wall = wall_now();
    if (i < warmup) return;
    samples[i - warmup].wall = wall - start.wall;
    samples[i - warmup].cpu_ok = start.cpu_ok && ok && cpu >= start.cpu;
    samples[i - warmup].cpu = samples[i - warmup].cpu_ok ? cpu - start.cpu : 0;
}
static void clock_probe(void) {
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        end_sample(s, i);
    }
    report("clock_bracket", 0);
}
static void sleep_probe(void) {
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct timespec left = {0, 1000000};
        struct Sample s = begin_sample();
        while (nanosleep(&left, &left)) if (errno != EINTR) die("nanosleep: %s", strerror(errno));
        end_sample(s, i);
    }
    report("sleep_1ms_control", 0);
}
static void mutex_probe(void) {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        check(pthread_mutex_lock(&mutex), "mutex lock");
        check(pthread_mutex_unlock(&mutex), "mutex unlock");
        end_sample(s, i);
    }
    check(pthread_mutex_destroy(&mutex), "mutex destroy");
    report("pthread_mutex_uncontended", 0);
}
struct CondPair {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    unsigned requested, replied;
};
static void *cond_peer(void *opaque) {
    struct CondPair *pair = opaque;
    check(pthread_mutex_lock(&pair->mutex), "peer cond lock");
    for (unsigned i = 1; i <= warmup + iterations; ++i) {
        struct timespec until = deadline();
        while (pair->requested < i)
            check(pthread_cond_timedwait(&pair->changed, &pair->mutex, &until), "peer cond wait");
        pair->replied = i;
        check(pthread_cond_signal(&pair->changed), "peer cond signal");
    }
    check(pthread_mutex_unlock(&pair->mutex), "peer cond unlock");
    return NULL;
}
static void cond_probe(void) {
    struct CondPair pair = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0};
    pthread_t peer;
    check(pthread_create(&peer, NULL, cond_peer, &pair), "create cond peer");
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct timespec until = deadline();
        struct Sample s = begin_sample();
        check(pthread_mutex_lock(&pair.mutex), "caller cond lock");
        pair.requested = i + 1;
        check(pthread_cond_signal(&pair.changed), "caller cond signal");
        while (pair.replied < i + 1)
            check(pthread_cond_timedwait(&pair.changed, &pair.mutex, &until), "caller cond wait");
        check(pthread_mutex_unlock(&pair.mutex), "caller cond unlock");
        end_sample(s, i);
    }
    check(pthread_join(peer, NULL), "join cond peer");
    check(pthread_cond_destroy(&pair.changed), "cond destroy");
    check(pthread_mutex_destroy(&pair.mutex), "cond mutex destroy");
    report("pthread_cond_roundtrip", 0);
}
struct SocketPair { int fd; unsigned char data[MAX_PAYLOAD + 4]; };
static void socket_transfer(int fd, void *data, size_t size, int writing) {
    size_t done = 0;
    while (done < size) {
        ssize_t n = writing ? send(fd, (char *)data + done, size - done, 0)
                            : recv(fd, (char *)data + done, size - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die("socket %s: %s", writing ? "send" : "recv", n ? strerror(errno) : "EOF");
        done += (size_t)n;
    }
}
static void *socket_peer(void *opaque) {
    struct SocketPair *pair = opaque;
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        socket_transfer(pair->fd, pair->data, payload + 4, 0);
        uint32_t sequence;
        memcpy(&sequence, pair->data, 4);
        if (sequence != i) die("socket peer sequence mismatch");
        socket_transfer(pair->fd, pair->data, payload + 4, 1);
    }
    return NULL;
}
static void socket_probe(void) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) die("socketpair: %s", strerror(errno));
    struct timeval limit = {WAIT_SECONDS, 0};
    for (unsigned i = 0; i < 2; ++i) {
        if (setsockopt(sockets[i], SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) ||
            setsockopt(sockets[i], SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit))
            die("socket timeouts: %s", strerror(errno));
    }
    struct SocketPair pair = {0, {0}};
    pair.fd = sockets[1];
    pthread_t peer;
    check(pthread_create(&peer, NULL, socket_peer, &pair), "create socket peer");
    unsigned char sent[MAX_PAYLOAD + 4], got[MAX_PAYLOAD + 4];
    for (unsigned i = 0; i < payload; ++i) sent[i + 4] = (unsigned char)(i * 7 + 1);
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        uint32_t sequence = i;
        memcpy(sent, &sequence, 4);
        struct Sample s = begin_sample();
        socket_transfer(sockets[0], sent, payload + 4, 1);
        socket_transfer(sockets[0], got, payload + 4, 0);
        end_sample(s, i);
        if (memcmp(sent, got, payload + 4)) die("socket reply mismatch");
    }
    check(pthread_join(peer, NULL), "join socket peer");
    close(sockets[0]); close(sockets[1]);
#if defined(__APPLE__)
    report("bsd_socketpair_roundtrip", payload);
#else
    report("native_socketpair_roundtrip", payload);
#endif
}
#if defined(__linux__)
struct FutexPair { atomic_uint turn; };
_Static_assert(sizeof(atomic_uint) == sizeof(uint32_t), "futex needs a 32-bit word");
static void futex_wait_turn(struct FutexPair *pair, unsigned desired) {
    struct timespec limit = {WAIT_SECONDS, 0};
    for (;;) {
        unsigned current = atomic_load_explicit(&pair->turn, memory_order_acquire);
        if (current == desired) return;
        if (syscall(SYS_futex, &pair->turn, FUTEX_WAIT_PRIVATE, current, &limit, NULL, 0) < 0 &&
            errno != EAGAIN && errno != EINTR) die("native futex wait: %s", strerror(errno));
    }
}
static void futex_set_turn(struct FutexPair *pair, unsigned value) {
    atomic_store_explicit(&pair->turn, value, memory_order_release);
    if (syscall(SYS_futex, &pair->turn, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0) < 0)
        die("native futex wake: %s", strerror(errno));
}
static void *futex_peer(void *opaque) {
    struct FutexPair *pair = opaque;
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        futex_wait_turn(pair, 1);
        futex_set_turn(pair, 0);
    }
    return NULL;
}
static void futex_probe(void) {
    struct FutexPair pair;
    atomic_init(&pair.turn, 0);
    pthread_t peer;
    check(pthread_create(&peer, NULL, futex_peer, &pair), "create futex peer");
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        futex_set_turn(&pair, 1);
        futex_wait_turn(&pair, 0);
        end_sample(s, i);
    }
    check(pthread_join(peer, NULL), "join futex peer");
    report("native_futex_roundtrip", 0);
}
#endif
#if defined(__APPLE__)
// Layout and APIs come from the SDK; no raw Linux syscall impersonates Mach.
struct MachMessage { mach_msg_header_t header; uint32_t sequence; unsigned char data[MAX_PAYLOAD]; mach_msg_max_trailer_t trailer; };
struct MachPair { mach_port_t caller, peer; };
static mach_port_t new_port(void) {
    mach_port_t port;
    check(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port), "allocate Mach port");
    check(mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND), "insert Mach send right");
    return port;
}
static void mach_send(mach_port_t port, unsigned sequence) {
    struct MachMessage message;
    memset(&message, 0, sizeof message);
    message.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    message.header.msgh_size = (mach_msg_size_t)(sizeof(mach_msg_header_t) + 4 + ((payload + 3) & ~3u));
    message.header.msgh_remote_port = port;
    message.header.msgh_id = 0x4242;
    message.sequence = sequence;
    for (unsigned i = 0; i < payload; ++i) message.data[i] = (unsigned char)(i * 7 + 1);
    check(mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, message.header.msgh_size,
                   0, MACH_PORT_NULL, WAIT_SECONDS * 1000, MACH_PORT_NULL), "Mach send");
}
static void mach_receive(mach_port_t port, unsigned sequence) {
    struct MachMessage message;
    memset(&message, 0, sizeof message);
    check(mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof message,
                   port, WAIT_SECONDS * 1000, MACH_PORT_NULL), "Mach receive");
    if (message.header.msgh_id != 0x4242 || message.sequence != sequence ||
        message.header.msgh_size != sizeof(mach_msg_header_t) + 4 + ((payload + 3) & ~3u))
        die("Mach reply header mismatch");
    for (unsigned i = 0; i < payload; ++i)
        if (message.data[i] != (unsigned char)(i * 7 + 1)) die("Mach payload mismatch");
}
static void *mach_peer(void *opaque) {
    struct MachPair *pair = opaque;
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        mach_receive(pair->peer, i);
        mach_send(pair->caller, i);
    }
    return NULL;
}
static void mach_probe(void) {
    mach_port_t port = new_port();
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        mach_send(port, i);
        mach_receive(port, i);
        end_sample(s, i);
    }
    check(mach_port_destroy(mach_task_self(), port), "destroy queued Mach port");
    report("mach_msg_queued_send_receive", payload);
    struct MachPair pair = {new_port(), new_port()};
    pthread_t peer;
    check(pthread_create(&peer, NULL, mach_peer, &pair), "create Mach peer");
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        mach_send(pair.peer, i);
        mach_receive(pair.caller, i);
        end_sample(s, i);
    }
    check(pthread_join(peer, NULL), "join Mach peer");
    check(mach_port_destroy(mach_task_self(), pair.caller), "destroy caller Mach port");
    check(mach_port_destroy(mach_task_self(), pair.peer), "destroy peer Mach port");
    report("mach_msg_thread_roundtrip", payload);
}
struct SemPair { semaphore_t caller, peer; };
static void sem_wait_bounded(semaphore_t sem) {
    mach_timespec_t timeout = {WAIT_SECONDS, 0};
    check(semaphore_timedwait(sem, timeout), "Mach semaphore wait");
}
static void *sem_peer(void *opaque) {
    struct SemPair *pair = opaque;
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        sem_wait_bounded(pair->peer);
        check(semaphore_signal(pair->caller), "peer Mach semaphore signal");
    }
    return NULL;
}
static void semaphore_probe(void) {
    struct SemPair pair;
    check(semaphore_create(mach_task_self(), &pair.caller, SYNC_POLICY_FIFO, 0), "create caller semaphore");
    check(semaphore_create(mach_task_self(), &pair.peer, SYNC_POLICY_FIFO, 0), "create peer semaphore");
    pthread_t peer;
    check(pthread_create(&peer, NULL, sem_peer, &pair), "create semaphore peer");
    for (unsigned i = 0; i < warmup + iterations; ++i) {
        struct Sample s = begin_sample();
        check(semaphore_signal(pair.peer), "caller Mach semaphore signal");
        sem_wait_bounded(pair.caller);
        end_sample(s, i);
    }
    check(pthread_join(peer, NULL), "join semaphore peer");
    check(semaphore_destroy(mach_task_self(), pair.caller), "destroy caller semaphore");
    check(semaphore_destroy(mach_task_self(), pair.peer), "destroy peer semaphore");
    report("mach_semaphore_roundtrip", 0);
}
#endif
static unsigned number(const char *text, unsigned maximum, const char *name, int zero_ok) {
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (errno || !*text || *end || value > maximum || (!zero_ok && value == 0) || text[0] == '-')
        die("invalid %s (maximum %u)", name, maximum);
    return (unsigned)value;
}
static void usage(FILE *out) {
    fprintf(out, "usage: ikernel_phase3_probe [--mode all|clock|sleep|mutex|cond|socket|futex|mach|semaphore]\n"
                 "       [--iterations 1..100000] [--warmup 0..10000] [--payload 0..4096]\n"
                 "JSONL stdout (guest: prefixed stderr); 60-second self-alarm; 2-second peer waits.\n");
}
int main(int argc, char **argv) {
    const char *mode = "all";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--help")) { usage(stdout); return 0; }
        if (i + 1 == argc) { usage(stderr); die("option needs a value"); }
        if (!strcmp(argv[i], "--mode")) mode = argv[++i];
        else if (!strcmp(argv[i], "--iterations")) iterations = number(argv[++i], 100000, "iterations", 0);
        else if (!strcmp(argv[i], "--warmup")) warmup = number(argv[++i], 10000, "warmup", 1);
        else if (!strcmp(argv[i], "--payload")) payload = number(argv[++i], MAX_PAYLOAD, "payload", 1);
        else { usage(stderr); die("unknown option %s", argv[i]); }
    }
    if (strcmp(mode, "all") && strcmp(mode, "clock") && strcmp(mode, "sleep") && strcmp(mode, "mutex") &&
        strcmp(mode, "cond") && strcmp(mode, "socket") && strcmp(mode, "futex") && strcmp(mode, "mach") &&
        strcmp(mode, "semaphore")) die("unknown mode %s", mode);
    samples = calloc(iterations, sizeof *samples);
    if (!samples) die("allocate samples");
    signal(SIGPIPE, SIG_IGN);
    alarm(60); // Own process only; bounds stalled helper threads and oversized trials.
    emit("{\"schema\":\"%s\",\"kind\":\"meta\",\"backend\":\"%s\",\"iterations\":%u,\"warmup\":%u,\"payload_bytes\":%u,\"wall_clock\":\"CLOCK_MONOTONIC\",\"cpu_scope\":\"caller only; peer excluded\",\"cpu_clock\":\"%s\",\"wait_timeout_s\":2,\"self_timeout_s\":60}",
         SCHEMA, BACKEND, iterations, warmup, payload,
#if defined(__linux__)
         "CLOCK_THREAD_CPUTIME_ID"
#else
         "unavailable; not inferred from guest rusage"
#endif
    );
#define RUN(name, function) do { if (!strcmp(mode, "all") || !strcmp(mode, name)) function(); } while (0)
    RUN("clock", clock_probe);
    RUN("mutex", mutex_probe);
    RUN("cond", cond_probe);
    RUN("socket", socket_probe);
    RUN("sleep", sleep_probe);
#if defined(__linux__)
    RUN("futex", futex_probe);
#else
    if (!strcmp(mode, "all") || !strcmp(mode, "futex")) skip("native_futex_roundtrip", "Linux native API only");
#endif
#if defined(__APPLE__)
    RUN("mach", mach_probe);
    RUN("semaphore", semaphore_probe);
#else
    if (!strcmp(mode, "all") || !strcmp(mode, "mach")) skip("mach_msg", "requires Apple guest SDK; native sockets are not Mach");
    if (!strcmp(mode, "all") || !strcmp(mode, "semaphore")) skip("mach_semaphore", "requires Apple guest SDK; native futex is not Mach");
#endif
#undef RUN
    alarm(0);
    free(samples);
    emit("{\"schema\":\"%s\",\"kind\":\"end\",\"backend\":\"%s\",\"status\":\"complete\"}", SCHEMA, BACKEND);
    return 0;
}
