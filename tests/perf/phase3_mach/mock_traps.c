// SPDX-License-Identifier: GPL-3.0-or-later
// HOST LOGIC TEST ONLY. Synthetic trap responses are never Mach performance data.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "abi.h"
static const char *fault;
static u32 next_port = 0x503, queue_port, sem_count;
static u64 ticks = 100;
static u8 queued[8192];
static u32 queued_size;
static int sem_alive;
static int inject(const char *name) { return fault && !strcmp(fault, name); }
static void require(int good) { if (!good) { fputs("mock ABI assertion failed\n", stderr); exit(99); } }
i64 phase3_write(const void *p, u64 n) {
    if (inject("write")) return -5;
    if (inject("partial-write") && n > 7) n = 7;
    return (i64)fwrite(p, 1, n, stdout);
}
void phase3_exit(u32 status) { exit((int)status); }
u64 phase3_trap(i64 n, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6) {
    (void)a6;
    if (n == TR_ABSOLUTE_TIME) {
        if (inject("backwards-clock")) return ticks--;
        return ticks++;
    }
    if (n == TR_TIMEBASE) { struct timebase *t = (void *)a0; t->numer = 125; t->denom = inject("zero-timebase") ? 0 : 3; return 0; }
    if (n == TR_TASK_SELF) return 0x103;
    if (n == TR_PORT_ALLOCATE) { require(a0 == 0x103 && a1 == RIGHT_RECEIVE); *(u32 *)a2 = next_port; next_port += 0x100; return 0; }
    if (n == TR_PORT_INSERT_RIGHT) { require(a0 == 0x103 && a1 == a2 && a3 == MAKE_SEND); queue_port = (u32)a1; return 0; }
    if (n == TR_PORT_MOD_REFS) { require(a0 == 0x103 && a2 == RIGHT_RECEIVE && (i64)a3 == -1); return 0; }
    if (n == -18) { require(a0 == 0x103 && a1 == queue_port); return 0; }
    if (n == TR_SEM_SIGNAL) { require(sem_alive && a0 == 0x903); if (inject("semaphore")) return 4; ++sem_count; return 0; }
    if (n == TR_SEM_TIMEDWAIT) { require(sem_alive && a0 == 0x903 && !a1 && !a2); if (!sem_count) return 49; --sem_count; return 0; }
    require(n == TR_MSG && a5 == 2000);
    struct msg_header *h = (void *)a0;
    if ((a1 & SEND_MSG) && h->remote == 0x103) {
        require((a1 & RECV_MSG) && h->local == a4 && (h->bits & 31) == COPY_SEND && ((h->bits >> 8) & 31) == MAKE_SEND_ONCE);
        i32 id = h->id; u32 local = h->local;
        if (id == MIG_SEM_CREATE) {
            require(a2 == 40 && ((u8 *)h)[28] == 1 && !*(u32 *)((u8 *)h + 32) && !*(u32 *)((u8 *)h + 36));
            memset(h, 0, a3); h->bits = COMPLEX; h->size = inject("create-size") ? 28 : 40; h->id = id + 100; h->local = local;
            *(u32 *)((u8 *)h + 24) = 1;
            struct port_descriptor *d = (void *)((u8 *)h + 28); d->name = 0x903; d->disposition = 17;
            sem_alive = 1;
        } else {
            require(id == MIG_SEM_DESTROY && a2 == 40 && (h->bits & COMPLEX) && sem_alive && !sem_count);
            struct port_descriptor *d = (void *)((u8 *)h + 28); require(d->name == 0x903 && d->disposition == COPY_SEND && !d->type);
            memset(h, 0, a3); h->size = 36; h->id = id + 100; h->local = local; sem_alive = 0;
        }
        return 0;
    }
    if (a1 & SEND_MSG) {
        require(h->remote == queue_port && a2 <= sizeof queued && !queued_size && !h->local && h->bits == COPY_SEND);
        if (inject("send")) return 0x10000004;
        memcpy(queued, h, a2); queued_size = (u32)a2;
    }
    if (a1 & RECV_MSG) {
        require(a4 == queue_port && queued_size && a3 >= queued_size + 8);
        if (inject("receive")) return 0x10004003;
        memcpy(h, queued, queued_size); h->local = queue_port; h->remote = 0;
        if (inject("payload") && queued_size > 24) ((u8 *)h)[24] ^= 1;
        queued_size = 0;
    }
    return 0;
}
int main(int argc, char **argv) { fault = getenv("PHASE3_MOCK_FAULT"); return phase3_main(argc, argv); }
