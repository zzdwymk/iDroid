#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline bounded trap parser and native mock-clock integration tests."""
import json
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import textwrap
import unittest
import trap_phase3 as trap


def sample(sequence=1, wall=200, cpu=40, tid=7, trap_id=-31, limit=2):
    return {"schema": trap.SCHEMA, "kind": "sample", "scope": "mach_handler", "trap_id": trap_id,
            "tid": tid, "sequence": sequence, "record_limit": limit, "limit_scope": "host_thread_lifetime",
            "host_start_ns": 1000, "wall_ns": wall, "cpu_ns": cpu, "wall_valid": wall is not None,
            "cpu_valid": cpu is not None, "start_valid": True, "wall_clock": "CLOCK_MONOTONIC",
            "cpu_clock": "CLOCK_THREAD_CPUTIME_ID", "truncated": False}


def capture(*rows):
    return "\n".join(trap.MARKER + json.dumps(row) for row in rows)


class ParserTests(unittest.TestCase):
    def test_paired_residual_and_unknown_cpu(self):
        rows = trap.parse(capture(sample(), sample(2, 300, None)))
        report = trap.summarize(rows)
        row = report["rows"][0]
        self.assertEqual(row["current_thread_handler_cpu"]["count"], 1)
        self.assertEqual(row["cpu_unavailable_samples"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["total_ns"], 160)
        self.assertFalse(report["android_runqueue_delay_measured"])
        self.assertFalse(report["guest_total_cpu_measured"])
        self.assertIsNone(report["capture_complete"])
        self.assertIn("cap reached", report["warnings"][0])

    def test_cpu_greater_than_wall_and_genuine_zero(self):
        row = trap.summarize(trap.parse(capture(sample(cpu=300), sample(2, wall=0, cpu=0))))["rows"][0]
        self.assertEqual(row["cpu_exceeds_wall_samples"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["count"], 1)
        self.assertEqual(row["wall_minus_thread_cpu_unattributed"]["total_ns"], 0)

    def test_limit_and_shared_sequence_across_traps(self):
        notice = sample(3)
        notice.update(kind="limit", truncated=True, wall_ns=None, cpu_ns=None, host_start_ns=None,
                      wall_valid=False, cpu_valid=False, start_valid=False)
        report = trap.summarize(trap.parse(capture(sample(), sample(2, trap_id=-33), notice)))
        self.assertTrue(report["truncated"])
        self.assertEqual(len(report["rows"]), 2)
        self.assertEqual(report["warnings"], [])

    def test_log_prefix_and_capture_gap(self):
        text = "ordinary log\n[other] " + capture(sample(2, cpu=None))
        report = trap.summarize(trap.parse(text))
        self.assertIn("missing records", report["warnings"][0])
        self.assertIsNone(report["rows"][0]["current_thread_handler_cpu"]["total_ns"])
        self.assertIsNone(report["rows"][0]["wall_minus_thread_cpu_unattributed"]["total_ns"])
        self.assertEqual(trap.parse("ordinary log"), [])

    def test_reject_invalid_fields(self):
        for field, value in [("schema", "v0"), ("kind", "end"), ("scope", "guest_cpu"), ("trap_id", 31),
                             ("sequence", True), ("record_limit", 4097), ("cpu_valid", True),
                             ("wall_ns", -1), ("wall_clock", "guest_clock"), ("truncated", True),
                             ("tid", 0), ("cpu_ns", 1.2), ("limit_scope", "per_trap")]:
            with self.subTest(field=field):
                row = sample(cpu=None)
                row[field] = value
                with self.assertRaises(ValueError):
                    trap.parse(capture(row))
        row = sample()
        row["start_valid"] = False
        row["host_start_ns"] = None
        with self.assertRaisesRegex(ValueError, "without start"):
            trap.parse(capture(row))

    def test_duplicate_and_malformed_source(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            trap.parse(capture(sample(), sample()))
        with self.assertRaisesRegex(ValueError, "input:2:"):
            trap.parse("other\n" + trap.MARKER + "{bad", "input")

    def test_empty_capture_does_not_claim_zero_time(self):
        # Assembly/direct-time paths may produce no C++ records even when enabled.
        report = trap.summarize(trap.parse("ordinary log"))
        self.assertEqual(report["rows"], [])
        self.assertIsNone(report["capture_complete"])
        self.assertFalse(report["guest_total_cpu_measured"])
        self.assertFalse(report["android_runqueue_delay_measured"])
        self.assertIsNone(trap.stats([])["total_ns"])

    def test_assembly_time_path_keeps_official_guards(self):
        # Source guard check only; the native mock below does not execute ARM assembly.
        root = Path(__file__).resolve().parents[2]
        assembly = (root / "kernel/entry.S").read_text()
        fast = assembly.split(".Lfast_time:\n", 1)[1].split(".Lfast_svc_slow:\n", 1)[0]
        for guard in ("TH_SUSPEND", "g_need_reap_children", "g_sigchld_autoreap",
                      "TH_PENDING_SIGS", "g_pending_guest_sigs", "TH_SIGMASK", "g_fast_time_mode"):
            self.assertIn(guard, fast)
        self.assertNotIn("idroid_fast_svc_dispatch", fast)
        self.assertNotIn("perf", fast)

    def test_stats_nearest_rank(self):
        self.assertEqual(trap.stats([4, 1, 3, 2])["p50_ns"], 2)
        self.assertEqual(trap.stats([4, 1, 3, 2])["p95_ns"], 4)
        self.assertIsNone(trap.stats([])["total_ns"])


@unittest.skipUnless(shutil.which("c++"), "native compiler unavailable")
class MockClockIntegration(unittest.TestCase):
    def run_native(self, command, timeout):
        result = subprocess.run(command, capture_output=True, text=True, timeout=timeout)
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        return result

    def test_helper_and_formatter(self):
        build = Path(__file__).resolve().parents[2] / "build/perf-kernel-merge-check"
        build.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="idroid-trap-clock-", dir=build) as temp:
            binary = Path(temp) / "mock-clock"
            source = Path(__file__).with_name("test_perf_trap.cpp")
            self.run_native(["c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                             str(source), "-o", str(binary)], timeout=30)
            result = self.run_native([str(binary)], timeout=10)
            rows = trap.parse(result.stdout)
            self.assertEqual(len(rows), 1)
            self.assertEqual(rows[0]["cpu_ns"], 2**64-1)
            self.assertIn("mock-clock tests passed", result.stdout)

    def test_official_dispatch_with_optional_timing(self):
        """Compile unchanged trap.cpp with fake dependency/ARM context headers only.

        No guest, NDK, device or assembly is executed. The production call/dispatch
        body is used, including the ending guards and quiescent-tick cadence.
        """
        root = Path(__file__).resolve().parents[2]
        build = root / "build/perf-kernel-merge-check"
        build.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="idroid-trap-dispatch-", dir=build) as temp:
            staged = Path(temp)
            production = (root / "kernel/trap.cpp").read_text()
            (staged / "trap.cpp").write_text(production)
            shutil.copyfile(root / "kernel/perf_trap.hpp", staged / "perf_trap.hpp")
            (staged / "trap.h").write_text(textwrap.dedent("""\
                // SPDX-License-Identifier: GPL-3.0-or-later
                #pragma once
                #include <cstddef>
                #include <cstdint>
                namespace idroid {
                struct ThreadHost {
                  uint32_t traps = 0;
                  int host_tid = 7;
                  uint64_t tsd = 0, restart_pc = 0, restart_x0 = 0;
                  uint64_t restart_x16 = 0, restart_pstate = 0;
                  int can_restart = 0;
                };
                ThreadHost* current_thread();
                void probe_tick();
                enum class Log { kTrap, kCaller };
                bool log_on(Log);
                void logf(const char*, ...);
                extern int kLogFd;
                bool guest_sigreturn(ThreadHost*, ucontext_t*, uint64_t, int, int*);
                namespace commpage { void quiescent_tick(); uint64_t absolute_time(); }
                namespace vm { bool range_in_guest(uint64_t, size_t); }
                namespace proc { void stay_if_ending(); void on_exit(int); int linux_signal_to_darwin(int); }
                namespace darwin { inline constexpr int EINTR_ = 4; }
                namespace trap {
                struct Ctx { ucontext_t* uc; ThreadHost* th; uint64_t* x() { return uc->uc_mcontext.regs; } };
                struct Sys {
                  int err = 0;
                  uint64_t v0 = 0, v1 = 0;
                  static Sys ok(uint64_t a = 0, uint64_t b = 0) { return {0, a, b}; }
                };
                Sys bsd(Ctx&, int, const uint64_t*);
                uint64_t mach(Ctx&, int, const uint64_t*);
                }
                }
                #define ILOG(...) do {} while (false)
                """))
            for name in ("commpage.h", "darwin.h", "log.h", "signals.h", "proc.h", "vm.h"):
                (staged / name).write_text("// SPDX-License-Identifier: GPL-3.0-or-later\n#pragma once\n")
            (staged / "gen").mkdir()
            names = sorted(set(re.findall(r"gen::(B_\w+)", production)))
            constants = [f"{name} = {3 if name == 'B_read' else 184 if name == 'B_sigreturn' else 100+i}"
                         for i, name in enumerate(names)]
            (staged / "gen/trap_names.inc").write_text(
                "// SPDX-License-Identifier: GPL-3.0-or-later\nnamespace idroid::gen {\n"
                "struct Name { const char* name; };\n"
                "inline constexpr Name kBsd[] = {{nullptr}}, kMach[] = {{nullptr}};\n"
                "enum {" + ",".join(constants) + "};\n}\n")
            (staged / "dispatch_test.cpp").write_text(textwrap.dedent("""\
                // SPDX-License-Identifier: GPL-3.0-or-later
                #include <algorithm>
                #include <atomic>
                #include <cassert>
                #include <cerrno>
                #include <cstdint>
                #include <cstdio>
                #include <signal.h>
                #include <string>
                #include <unistd.h>
                struct MockUContext {
                  struct { uint64_t regs[31]{}, pc = 100, pstate = 0; } uc_mcontext;
                };
                #define ucontext_t MockUContext
                #include "trap.cpp"
                #undef ucontext_t
                namespace {
                std::string events;
                idroid::ThreadHost thread;
                unsigned guards = 0, stop_guard = 0;
                struct GuardStop {};
                }
                namespace idroid {
                int kLogFd = -1;
                ThreadHost* current_thread() { return &thread; }
                void probe_tick() { events += 'P'; }
                bool log_on(Log) { return false; }
                void logf(const char*, ...) {}
                bool guest_sigreturn(ThreadHost*, MockUContext*, uint64_t, int, int* err) {
                  events += 'S'; *err = 0; return false;
                }
                namespace commpage {
                void quiescent_tick() { events += 'Q'; }
                uint64_t absolute_time() { events += 'T'; return 9876; }
                }
                namespace vm { bool range_in_guest(uint64_t, size_t) { return false; } }
                namespace proc {
                void stay_if_ending() { events += 'G'; if (++guards == stop_guard) throw GuardStop{}; }
                void on_exit(int) {}
                int linux_signal_to_darwin(int sig) { return sig; }
                }
                namespace trap {
                uint64_t mach(Ctx&, int n, const uint64_t* a) {
                  events += 'M'; assert(n == 31 || n == 33); assert(a[0] == 123);
                  errno = ERANGE; return 4321;
                }
                Sys bsd(Ctx&, int n, const uint64_t* a) {
                  events += 'B'; assert(n == gen::B_read); assert(a[0] == 123);
                  return Sys::ok(9, 10);
                }
                }
                }
                int main() {
                  using namespace idroid;
                  MockUContext uc{};
                  auto invoke = [&](uint64_t id) {
                    events.clear(); guards = 0;
                    uc.uc_mcontext.regs[0] = 123; uc.uc_mcontext.regs[16] = id;
                    trap::dispatch(&uc);
                  };
                  invoke(static_cast<uint64_t>(-31));
                  assert(events == "GPQMG" && uc.uc_mcontext.regs[0] == 4321);
                  assert(errno == ERANGE && thread.traps == 1);
                  uc.uc_mcontext.pstate = 1ull << 29;
                  invoke(gen::B_read);
                  assert(events == "GPBG" && uc.uc_mcontext.regs[0] == 9);
                  assert(uc.uc_mcontext.regs[1] == 10 && !(uc.uc_mcontext.pstate & (1ull << 29)));
                  invoke(static_cast<uint64_t>(-3));
                  assert(events == "GPTG" && uc.uc_mcontext.regs[0] == 9876);
                  invoke(uint32_t(-4));  // official ARM path uses the 32-bit w16 number
                  assert(events == "GPTG" && uc.uc_mcontext.regs[0] == 9876);
                  invoke(gen::B_sigreturn);
                  assert(events == "GPSG" && uc.uc_mcontext.regs[0] == 0);
                  thread.traps = 0;
                  unsigned ticks = 0;
                  for (unsigned i = 0; i < 17; ++i) {
                    invoke(static_cast<uint64_t>(-31));
                    ticks += std::count(events.begin(), events.end(), 'Q');
                  }
                  assert(ticks == 2 && thread.traps == 17);
                  stop_guard = 1;
                  try { invoke(static_cast<uint64_t>(-31)); assert(false); } catch (GuardStop) {}
                  assert(events == "G" && uc.uc_mcontext.regs[0] == 123 && thread.traps == 17);
                  stop_guard = 2;
                  try { invoke(static_cast<uint64_t>(-31)); assert(false); } catch (GuardStop) {}
                  assert(events == "GPMG" && uc.uc_mcontext.regs[0] == 4321);
                  stop_guard = 0;
                  int fds[2]; assert(pipe(fds) == 0); kLogFd = fds[1];
                  assert(trap::configure_perf_traps("-31,-3,-4:3"));
                  stop_guard = 1;
                  try { invoke(static_cast<uint64_t>(-31)); assert(false); } catch (GuardStop) {}
                  assert(events == "G");  // ending guard runs before optional timing
                  stop_guard = 0;
                  invoke(static_cast<uint64_t>(-31));
                  assert(events == "GPMG" && errno == ERANGE && uc.uc_mcontext.regs[0] == 4321);
                  invoke(static_cast<uint64_t>(-33));  // unmatched handler: no sample/limit use
                  invoke(static_cast<uint64_t>(-3));
                  assert(events == "GPTG" && uc.uc_mcontext.regs[0] == 9876);
                  invoke(uint32_t(-4));
                  assert(events == "GPTG" && uc.uc_mcontext.regs[0] == 9876);
                  invoke(static_cast<uint64_t>(-31));  // one limit notice, outside handler timing
                  close(fds[1]);
                  char bytes[8192]; ssize_t n;
                  while ((n = read(fds[0], bytes, sizeof bytes)) > 0) std::fwrite(bytes, 1, n, stdout);
                  assert(n == 0); close(fds[0]);
                  std::puts("dispatch mock tests passed");
                }
                """))
            binary = staged / "dispatch-test"
            self.run_native(["c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                             str(staged / "dispatch_test.cpp"), "-o", str(binary)], timeout=30)
            result = self.run_native([str(binary)], timeout=10)
            rows = trap.parse(result.stdout)
            self.assertEqual([row["trap_id"] for row in rows], [-31, -3, -4, -31])
            self.assertEqual([row["sequence"] for row in rows], [1, 2, 3, 4])
            self.assertEqual(rows[-1]["kind"], "limit")
            self.assertTrue(trap.summarize(rows)["truncated"])
            self.assertIn("dispatch mock tests passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
