# Phase 3: opt-in, bounded Mach handler timing

This is a separate layer from the raw guest Mach probe. It does not replace or modify
that probe, its end-to-end wall interval, IPC semantics, timeout, or return checks.

## Enable only in an isolated diagnostic invocation

`ikernel --root ROOT --scratch SCRATCH --perf-traps -31,-33,-38,-3:64 /guest/probe`

The grammar is up to eight **negative numeric** x16 trap IDs, optionally `:LIMIT`.
Default limit is 64; accepted range is 1–4096 records **total across selected IDs per
host thread lifetime**, not per trap. Duplicate/positive/zero IDs and malformed values
are rejected at CLI startup. The configuration is immutable after startup. It is not
controlled by `--log` or `--only`: explicitly opt in only for the intended standalone
process. Configuration and TLS counters survive guest exec/fork inheritance; they are
not per-probe iterations and must not be assumed to reset. All guest processes/threads
that inherit the configuration can emit their own bounded stream. Total volume scales
with thread/process creation; there is no global process-tree record budget.

**Default off:** no added clock read, syscall, output, TLS access, or allocation on the
trap path (only a branch and small stack scope). Unselected traps also do no clock or
output. BSD/platform traps are deliberately not instrumented. The fixed, constant-
initialized TLS state is native ELF TLS (`local-exec`, Android API 33, supported since
29), with no lazy TLS heap constructor/destructor or emulated-TLS lookup.

## Exact timing scope

For normal Mach traps, the scope starts immediately before `mach(c, n, a)` and ends
immediately after it, before the existing trap log and guest return-register assignment.
For the special ARM x16 `-3`/`-4` time traps the scope wraps `commpage::absolute_time()`
and the existing x0 assignment. `probe_tick`, `current_thread`, argument extraction,
seccomp delivery, signal entry/leave and fast-SVC assembly transitions are **excluded**.
The common dispatch path covers both raw SIGSYS and rewritten fast-SVC calls; the record
does not claim to identify which transport was used. No guest registers, NZCV, signal
mask, IPC arguments or result values are changed by the timing helper.

Wall uses host `CLOCK_MONOTONIC`. CPU uses host `CLOCK_THREAD_CPUTIME_ID`, **not**
guest `getrusage` (whose current zero-fill is not CPU evidence). The clock order is wall
start, CPU start, handler, CPU end, wall end. CPU is the current host thread's accrued
CPU during that interval, including handler host syscalls and any interrupting signal
work. It is not all guest execution, other guest threads, total ikernel process CPU, or
GPU work. Sampling is not simultaneous, so CPU > wall is possible and is flagged by the
parser rather than clamped. Clock failures, invalid timespecs, overflow or backwards
readings produce null values and explicit false validity, never a manufactured zero.
Genuine valid zero duration remains zero. `host_start_ns` supports host-clock correlation,
not a proven join to guest absolute time or other clocks.

`wall_ns - cpu_ns` is an **unattributed residual**: blocking IPC/futex, sleeping, host
runqueue delay, signal suspension and clock-read skew can contribute. It must not all
be called Android runqueue or isolated off-CPU time. No `/proc` scans, `schedstat` reads,
blocking attribution, or scheduler tracing are added. Those remain independent research.

## Signal safety, bounds and perturbation

A same-thread `volatile sig_atomic_t` busy guard is set before clocks/counters and kept
through output. Nested/reentrant selected traps skip instrumentation without spinning,
without disturbing the outer token, and without changing dispatch. No heap, mutex,
stdio formatter, dynamic TLS initialization or guest-memory access is used. Entry clock
reads restore entry errno; exit clocks and output restore the handler's final errno.
The existing signal-entry assembly restores guest NZCV/register ABI unchanged.

Each sampled handler adds four clock reads (thread CPU commonly needs a host syscall;
monotonic may use vDSO) and one bounded, integer-only stack formatting plus one write on
the existing kernel-owned log descriptor. Timing output is outside the measured interval;
clock skew/read overhead is not subtracted. Logging can block on the sink or perturb later
scheduling. There is no claim of zero opt-in overhead or transparent timing. Use low caps,
a regular-file capture, and paired enabled/disabled trials. One non-retried write means
partial writes, EINTR, full disks, process death and external log loss can lose records.
No retry is added, to avoid unbounded handler work or altering IPC synchronization.

After N samples, the next matching handler emits a single `kind:limit` record (no clock
reads) with `sequence:N+1`, `truncated:true`. Later matches do no clocks or writes. Reentry
skips are not counted; sample gaps therefore cannot quantify reentry. A handler that does
not return emits no record; absence of a notice does not prove the capture was complete.
No completion/final summary is installed into exit paths. The parser always leaves
`capture_complete` unknown and warns on observed sequence gaps or a cap without notice.

## Versioned output and offline checks

Each line starts `IDROID_TRAP_PERF ` followed by JSON with schema `idroid.trap-perf.v1`:
`kind`, `scope:mach_handler`, signed `trap_id`, host `tid` (null if unavailable), `sequence`,
`record_limit`, `limit_scope:host_thread_lifetime`, `host_start_ns`, `wall_ns`, `cpu_ns`,
`start_valid`, `wall_valid`, `cpu_valid`, clock names and `truncated`. Unknowns are JSON
null, not zero. Limits are shared across trap IDs. TID sequence streams should be split
across host thread lifetimes/independent captures; do not concatenate reused TIDs.

Offline, no firmware/SDK/device required:

```sh
c++ -std=c++20 -O2 -Wall -Wextra -Werror tests/perf/test_perf_trap.cpp -o /tmp/perf-trap-test
/tmp/perf-trap-test
python3 -m unittest discover -s tests/perf -p test_trap_phase3.py -v
python3 tests/perf/trap_phase3.py CAPTURE
```

The C++ mock-clock tests assert default-off/unselected zero reads/writes, exact clock
order, successful paired deltas, every endpoint failure, backwards readings, valid zero,
errno preservation, nested entry and writer reentry skipping, per-thread shared cap,
single notice and zero further clock/output, strict config parsing, and worst-case fixed
formatter bounds. The Python tests cover unavailable CPU, unattributed paired residuals,
CPU > wall, schema/validity/limit rejection, missing sequence warnings and real C++
formatter-to-parser interoperability. A separate NDK ikernel build validates integration;
only the root operator may deploy/run it. No APK rebuild or device operation is needed.

## Signal-safety evidence for the linked Android artifact

POSIX lists `clock_gettime`, `write`, and memory operations as async-signal-safe;
errno access is safe when saved/restored: [signal-safety(7)](https://man7.org/linux/man-pages/man7/signal-safety.7.html).
Bionic's clock wrapper reads an already initialized vDSO function pointer, otherwise
calls the direct syscall wrapper (no lazy allocation or lock):
[AOSP bionic vDSO wrapper](https://android.googlesource.com/platform/bionic/+/refs/heads/main/libc/bionic/vdso.cpp).
This reference is not a claim that the current AOSP branch equals the NDK archive.

The actual NDK r29 static artifact was separately disassembled: `clock_gettime`
loads `__libc_globals` and calls the vDSO pointer, or branches to `__clock_gettime`;
that wrapper is `mov x8,#113; svc #0` plus return/error handling. `__errno` is a
TPIDR_EL0 load plus pointer arithmetic. No heap/locking function occurs in these
wrappers. A CPU-clock call may be implemented by a host kernel syscall via the
vDSO fallback; clock availability is still a runtime question, so failure remains
unknown. The object has native `R_AARCH64_TLSLE_ADD_TPREL_*` relocations, a 12-byte
LOCAL TLS state, and no undefined `__emutls` or `__tls_get_addr` dependency. These
checks establish the intended native-TLS/nonallocating path, not device scheduling
attribution or an end-to-end runtime ABI comparison.
