# iDroid Documentation

Developer and technical documentation for iDroid.

## Documents

- [Current official-first main integration](INTEGRATED-MAIN.md) — v0.6/v0.8 overlap decisions, independent opt-in interfaces and verified limits.

- [Architecture & layout](architecture.md) — how `ikernel`, the Android app, firmware
  preparation (`fwprep`), and the panel/audio links work, plus the full repository layout.
- [Building & staging](building.md) — build toolchains, building every component, deploying
  from a computer (`scripts/demo.sh`), and host-side `work/` firmware paths.
- [Development & debugging](development.md) — `IDROID_TARGET` (`shell`, `app` or
  `local`), running tests, `ikernel` CLI options, `tools/panel.py`, `fwprep data`/`cache`
  workflows, and common debugging pitfalls.
- [GPU engineering notes](gpu/README.md) — deep-dive investigations and Vulkan driver
  workarounds (for GPU architecture, build, tests, and benchmarks, see
  [gpu/README.md](../gpu/README.md)).

## Performance experiments

- [Current-main merge and experiment guide](performance/README.md) — official-first integration, opt-in diagnostics and historical evidence limits.
- The phase documents below are historical v0.6/v0.7.1 device records, not current-main benchmarks or a claim that this merge improves performance.

- [Phase 1 baseline](performance/baseline.md) — measured rendering and call-cost baseline.
- [Phase 2 round 1](performance/phase2-round1.md) — GPU/IPC decomposition and pass hotspots.
- [Phase 4 round 1](performance/phase4-round1.md) — reversible Android power-policy
  contrasts, device-clock frame boundaries, and system/thermal observations.
- [Phase 2 round 2](performance/phase2-round2.md) — opt-in Lifecycle/CB timing, preserved GPU evidence, and clock attribution limits.
- [Phase 3 round 1](performance/phase3-round1.md) — native controls, actual-Mach probe source, and IPC/synchronization attribution.
- [Phase 4 round 2](performance/phase4-round2.md) — four new ABBA blocks and separately measured Android-native controls.
- [Android state protocol](performance/android-state-protocol.md) — independent foreground/PiP recovery and isolated CPU/cache research plans.
- [Phase 5 regression gate](performance/phase5-regression.md) — fail-closed matched-build comparisons; current evidence remains incomplete.
- [Official 0.7.1 live verification](performance/v071-live.md) — native Android touch, sampling-coverage review, GPU/IPC and bounded recovery evidence.

## Top-level project files

- [README.md](../README.md) — user-facing overview, demo, requirements, and quick start.
- [AGENTS.md](../AGENTS.md) — concise entry point and progressive-disclosure guide for
  coding agents.
- [KNOWN-ISSUES.md](../KNOWN-ISSUES.md) — known user-facing issues, device requirements, and
  GPU support status.
- [CONTRIBUTING.md](../CONTRIBUTING.md) — license headers, DCO sign-off, and clean-room
  rules.
- [TRADEMARKS.md](../TRADEMARKS.md) — rules for using the iDroid name and logo.
