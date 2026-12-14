// SPDX-License-Identifier: GPL-3.0-or-later
// Original SDK-free probe: raw svc #0x80, no SDK headers or linked libc calls.
#include "abi.h"
#define SCHEMA "idroid.phase3.v1"
#define MAX_ITERATIONS 10000u
#define MAX_WARMUP 1000u
#define MAX_PAYLOAD 4096u
static u32 iterations = 1000, warmup = 100, payload = 64;
static u64 samples[MAX_ITERATIONS];
static struct timebase tb;
static char line[1024];
static u32 used;

static void zero(void *ptr, u32 size) { u8 *p = ptr; while (size--) *p++ = 0; }
static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static void text(const char *p) { while (*p && used < sizeof line - 1) line[used++] = *p++; }
static void number(u64 v) {
    char digits[20]; u32 n = 0;
    do { digits[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) { char s[2] = {digits[--n], 0}; text(s); }
}
static void emit(void) {
    // Avoid ikernel's <1024-byte write preview duplicating/truncating JSON.
    // Whitespace padding is legal JSONL and is outside all timed batches.
    while (used < sizeof line - 1) line[used++] = ' ';
    line[used++] = '\n';
    u32 pos = 0;
    while (pos < used) {
        i64 n = phase3_write(line + pos, used - pos);
        if (n <= 0 || (u64)n > used - pos) phase3_exit(3);
        pos += (u32)n;
    }
    used = 0;
}
static void prefix(const char *kind) {
    used = 0;
    text("IDROID_PHASE3 {\"schema\":\"" SCHEMA "\",\"kind\":\""); text(kind);
    text("\",\"backend\":\"ikernel-guest\",\"probe_identity\":\"sdk-free-raw-mach-v1\"");
}
static void fail(const char *stage, u64 code) {
    prefix("error"); text(",\"stage\":\""); text(stage); text("\",\"code\":"); number(code);
    text("}"); emit(); phase3_exit(2);
}
static u64 trap0(i64 n) { return phase3_trap(n, 0, 0, 0, 0, 0, 0, 0); }
static void check(u64 kr, const char *what) { if (kr) fail(what, kr); }
static u64 now(void) { return trap0(TR_ABSOLUTE_TIME); }
static u64 nanoseconds(u64 ticks) {
    // Quotient/remainder conversion avoids overflowing ticks*numer.
    u64 q = ticks / tb.denom, r = ticks % tb.denom;
    if (q > (~(u64)0) / tb.numer) fail("time-overflow", ticks);
    u64 whole = q * tb.numer, fraction = r * tb.numer / tb.denom;
    if (whole > (~(u64)0) - fraction) fail("time-overflow", ticks);
    return whole + fraction;
}
static void record(u32 i, u64 start, u64 finish) {
    if (finish < start) fail("clock-backwards", i);
    if (i >= warmup) samples[i - warmup] = nanoseconds(finish - start);
}
static void report(const char *name, u32 bytes, const char *scope) {
    for (u32 i = 0; i < iterations; ++i) {
        prefix("sample"); text(",\"case\":\""); text(name);
        text("\",\"iteration\":"); number(i); text(",\"payload_bytes\":"); number(bytes);
        text(",\"wall_ns\":"); number(samples[i]);
        text(",\"caller_cpu_ns\":null,\"clock\":\"raw-arm-abstime-trap\",\"scope\":\"");
        text(scope); text("\"}"); emit();
    }
}
static u32 port_allocate(u32 self) {
    u32 port = 0;
    check(phase3_trap(TR_PORT_ALLOCATE, self, RIGHT_RECEIVE, (u64)&port, 0, 0, 0, 0), "port-allocate");
    if (!port) fail("null-receive-port", 0);
    return port;
}
static void port_destroy(u32 self, u32 port) {
    check(phase3_trap(TR_PORT_MOD_REFS, self, port, RIGHT_RECEIVE, (u64)(i64)-1, 0, 0, 0), "port-destroy");
}
static u64 message(void *buf, u32 options, u32 send_size, u32 recv_size, u32 port) {
    return phase3_trap(TR_MSG, (u64)buf, options, send_size, recv_size, port, 2000, 0);
}
static void clock_probe(void) {
    for (u32 i = 0; i < warmup + iterations; ++i) { u64 start = now(); u64 finish = now(); record(i, start, finish); }
    report("clock_bracket", 0, "two-raw-abstime-calls-no-subtraction");
}
static void ipc_probe(u32 self) {
    struct { struct msg_header h; u8 data[MAX_PAYLOAD]; u8 trailer[256]; } msg;
    u32 port = port_allocate(self);
    check(phase3_trap(TR_PORT_INSERT_RIGHT, self, port, port, MAKE_SEND, 0, 0, 0), "insert-send-right");
    for (u32 i = 0; i < warmup + iterations; ++i) {
        zero(&msg, sizeof msg);
        msg.h.bits = COPY_SEND; msg.h.size = sizeof msg.h + payload;
        msg.h.remote = port; msg.h.id = (i32)(0x330000 + i);
        for (u32 j = 0; j < payload; ++j) msg.data[j] = (u8)(i + j * 17u);
        u64 start = now();
        u64 send = message(&msg, SEND_MSG | SEND_TIMEOUT, msg.h.size, 0, 0);
        u64 recv = send ? 0 : message(&msg, RECV_MSG | RECV_TIMEOUT, 0, sizeof msg, port);
        u64 finish = now();
        check(send, "queued-send"); check(recv, "queued-recv");
        if (msg.h.size != sizeof msg.h + payload || msg.h.id != (i32)(0x330000 + i) || msg.h.local != port)
            fail("message-header-integrity", i);
        for (u32 j = 0; j < payload; ++j)
            if (msg.data[j] != (u8)(i + j * 17u)) fail("message-payload-integrity", j);
        record(i, start, finish);
    }
    // Drop the receive right then its now-dead send name. No boot/global ports.
    port_destroy(self, port);
    check(phase3_trap(-18, self, port, 0, 0, 0, 0, 0), "send-name-deallocate");
    report("mach_queued_self_send_recv", payload, "two-raw-mach-msg-traps-private-port-no-peer");
}
static u32 semaphore_create(u32 self, u32 reply) {
    union { u8 bytes[256]; struct { struct msg_header h; u8 ndr[8]; i32 policy, value; } req; } b;
    zero(&b, sizeof b);
    b.req.h.bits = COPY_SEND | (MAKE_SEND_ONCE << 8); b.req.h.size = sizeof b.req;
    b.req.h.remote = self; b.req.h.local = reply; b.req.h.id = MIG_SEM_CREATE;
    b.req.ndr[4] = 1;
    check(message(&b, SEND_MSG | RECV_MSG | SEND_TIMEOUT | RECV_TIMEOUT, sizeof b.req, sizeof b, reply), "semaphore-create-rpc");
    struct msg_header *h = (void *)b.bytes;
    if (h->id != MIG_SEM_CREATE + 100) fail("semaphore-create-reply-id", (u32)h->id);
    if (!(h->bits & COMPLEX)) {
        i32 code = 0;
        if (h->size >= 36) __builtin_memcpy(&code, b.bytes + 32, sizeof code);
        fail("semaphore-create-reply", code ? (u32)code : h->size);
    }
    u32 count = 0; struct port_descriptor d;
    __builtin_memcpy(&count, b.bytes + 24, sizeof count);
    __builtin_memcpy(&d, b.bytes + 28, sizeof d);
    if (h->size != 40 || count != 1 || d.type != 0 || !d.name) fail("semaphore-create-descriptor", h->size);
    return d.name;
}
static void semaphore_destroy(u32 self, u32 reply, u32 sem) {
    union { u8 bytes[256]; struct { struct msg_header h; u32 count; struct port_descriptor d; } req; } b;
    zero(&b, sizeof b);
    b.req.h.bits = COMPLEX | COPY_SEND | (MAKE_SEND_ONCE << 8); b.req.h.size = sizeof b.req;
    b.req.h.remote = self; b.req.h.local = reply; b.req.h.id = MIG_SEM_DESTROY;
    b.req.count = 1; b.req.d.name = sem; b.req.d.disposition = COPY_SEND;
    check(message(&b, SEND_MSG | RECV_MSG | SEND_TIMEOUT | RECV_TIMEOUT, sizeof b.req, sizeof b, reply), "semaphore-destroy-rpc");
    struct msg_header *h = (void *)b.bytes; i32 code = -1;
    if (h->id != MIG_SEM_DESTROY + 100 || h->size != 36 || (h->bits & COMPLEX)) fail("semaphore-destroy-reply", h->size);
    __builtin_memcpy(&code, b.bytes + 32, sizeof code); check((u32)code, "semaphore-destroy-code");
}
static void semaphore_probe(u32 self) {
    u32 reply = port_allocate(self), sem = semaphore_create(self, reply);
    for (u32 i = 0; i < warmup + iterations; ++i) {
        u64 start = now();
        u64 signal = phase3_trap(TR_SEM_SIGNAL, sem, 0, 0, 0, 0, 0, 0);
        u64 wait = signal ? 0 : phase3_trap(TR_SEM_TIMEDWAIT, sem, 0, 0, 0, 0, 0, 0);
        u64 finish = now();
        check(signal, "semaphore-self-signal"); check(wait, "semaphore-self-timedwait"); record(i, start, finish);
    }
    semaphore_destroy(self, reply, sem); port_destroy(self, reply);
    report("mach_semaphore_self_signal_wait", 0, "signal-plus-zero-timeout-wait-no-peer-or-blocking-wakeup");
}
static u32 parse(const char *p, u32 max) {
    u32 v = 0;
    if (!*p) fail("empty-number", 0);
    while (*p) {
        if (*p < '0' || *p > '9') fail("invalid-number", 0);
        u32 d = (u32)(*p++ - '0');
        if (d > max || v > (max - d) / 10) fail("number-out-of-range", max);
        v = v * 10 + d;
    }
    return v;
}
int phase3_main(int argc, char **argv) {
    int ipc = 1, sem = 1;
    for (int i = 1; i < argc; ++i) {
        const char *key = argv[i];
        if (i + 1 >= argc) fail("missing-argument", i);
        const char *v = argv[++i];
        if (equal(key, "--iterations")) { iterations = parse(v, MAX_ITERATIONS); if (!iterations) fail("zero-iterations", 0); }
        else if (equal(key, "--warmup")) warmup = parse(v, MAX_WARMUP);
        else if (equal(key, "--payload")) payload = parse(v, MAX_PAYLOAD);
        else if (equal(key, "--case")) {
            ipc = equal(v, "ipc") || equal(v, "all"); sem = equal(v, "semaphore") || equal(v, "all");
            if (!ipc && !sem) fail("invalid-case", 0);
        } else fail("unknown-argument", i - 1);
    }
    check(phase3_trap(TR_TIMEBASE, (u64)&tb, 0, 0, 0, 0, 0, 0), "timebase-info");
    if (!tb.numer || !tb.denom) fail("invalid-timebase", 0);
    prefix("meta"); text(",\"iterations\":"); number(iterations); text(",\"warmup\":"); number(warmup);
    text(",\"payload_bytes\":"); number(payload); text(",\"timebase_numer\":"); number(tb.numer);
    text(",\"timebase_denom\":"); number(tb.denom);
    text(",\"sdk_libc_timing\":false,\"caller_cpu_available\":false,\"peer_cpu_available\":false,\"kernel_cpu_available\":false}"); emit();
    u32 self = (u32)trap0(TR_TASK_SELF); if (!self) fail("null-task-self", 0);
    clock_probe(); if (ipc) ipc_probe(self); if (sem) semaphore_probe(self);
    prefix("end"); text(",\"status\":\"complete\"}"); emit(); phase3_exit(0);
}
