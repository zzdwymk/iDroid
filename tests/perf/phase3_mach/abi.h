// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room interface subset, not an SDK header or implementation.
// Sources: kernel/{trap.cpp,mach.cpp,ipc.h,mig.cpp}; numeric interfaces from
// kernel/gen/{trap_names.inc,mig_names.inc}, whose origin comments name the
// public Darwin syscall/Mach/MIG interfaces. No Apple source was consulted.
#ifndef PHASE3_MACH_ABI_H
#define PHASE3_MACH_ABI_H
typedef unsigned char u8;
typedef unsigned int u32;
typedef int i32;
typedef unsigned long long u64;
typedef long long i64;
struct msg_header { u32 bits, size, remote, local, voucher; i32 id; };
struct port_descriptor { u32 name, pad; unsigned short pad2; u8 disposition, type; };
struct timebase { u32 numer, denom; };
_Static_assert(sizeof(struct msg_header) == 24, "Darwin message header");
_Static_assert(sizeof(struct port_descriptor) == 12, "Darwin port descriptor");
_Static_assert(sizeof(u64) == 8 && sizeof(u32) == 4, "Darwin integer widths");
enum { TR_PORT_ALLOCATE = -16, TR_PORT_MOD_REFS = -19,
       TR_PORT_INSERT_RIGHT = -21, TR_TASK_SELF = -28, TR_MSG = -31,
       TR_SEM_SIGNAL = -33, TR_SEM_TIMEDWAIT = -38, TR_TIMEBASE = -89,
       TR_ABSOLUTE_TIME = -3, MIG_SEM_CREATE = 3418, MIG_SEM_DESTROY = 3419 };
enum { RIGHT_RECEIVE = 1, COPY_SEND = 19, MAKE_SEND = 20, MAKE_SEND_ONCE = 21,
       SEND_MSG = 1, RECV_MSG = 2, SEND_TIMEOUT = 0x10, RECV_TIMEOUT = 0x100 };
#define COMPLEX 0x80000000u
u64 phase3_trap(i64 number, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6);
i64 phase3_write(const void *data, u64 size);
__attribute__((noreturn)) void phase3_exit(u32 status);
int phase3_main(int argc, char **argv);
#endif
