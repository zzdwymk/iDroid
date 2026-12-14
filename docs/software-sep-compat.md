# Stateless software SEP compatibility correction

> Coordinator runtime update: The corrected compatibility profile now passed the original public AppleKeyStore guest request sequence on PJZ110: 66 checks, first wrap without owned Boot, 128/4 capacity -> actual40/1, unwrap64 ->32/0 and negative requests, native exit 0. Default legacy also passed24, without a security claim. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


This is an explicit **software-simulated test profile**, not Apple SEP hardware,
Apple authentication, secure boot, attestation, biometric authentication, or a
persistent keybag implementation. No real Apple UID/credentials, existing keybag,
Root/Data volume, radio, or device is accessed by this change. Initial launchd
remains prohibited by the already existing CLI guard.

## Two reproduced production bugs

Before modifying production code, an offline harness extracted the existing
`software_sep_test_method` from [iokit.cpp](../kernel/iokit.cpp), linked a snapshot
of [virtual_core_devices.cpp](../kernel/virtual_core_devices.cpp), and executed the
real private Go worker. The worker was the frozen `build/sep-worker/sepemu-host`,
SHA-256 `6a69053439087ecae571d9401205497fdc4236b9ae62c78443de8b57d091af53`, not the old
standalone model self-test.

1. `init(true, worker, true, false)` reported powered=0, locked=1,
   first_unlock=0. The first compatibility wrap, without the iDroid-owned Boot
   method, returned NotReady `e00002d8`. An ordinary AppleKeyStore client cannot be
   expected to know the separate iDroid-owned Boot selector.
2. The old production decoder rejected output/scalar capacities 128/1 and 128/4
   with BadArgument `e00002c2`. After explicitly issuing Boot it still rejected
   128/1 and 40/4, while 40/1 succeeded. The public API supplies capacities, not
   an exact reply wire size.

The before-fix executable and evidence are retained only under the ignored
`build/aks-compat` directory, including `old-bugs.log`. They are bug reproductions,
not passing software compatibility tests.

## Startup and failure semantics

Only `--software-sep-test`, together with the already required
`--virtual-core-devices` and absolute `--sep-worker`, bootstraps the private model.
After the normal Info handshake, initialization sends **one** ISSP Boot and then
Info, requiring powered=1, locked=1, first_unlock=0. It never performs TestUnlock.
Even independently authorized `--allow-test-unlock` does not automatically unlock.

Ordinary `--virtual-core-devices` without compatibility remains OFF, locked, and
requires its own explicitly requested Boot. Default boot without core devices is
unchanged. The profile is ephemeral; it writes no key files or Data-volume state.
If Boot/Info status, payload, echoed framing, transport, or verified state is
wrong, initialization fails and permanently poisons the private channel. No
accepted operation is replayed and there is no restart. Compatibility interception
is retained after failure so a failed software wrap cannot become legacy plaintext.

## Production portable decoder

[software_sep_test.hpp](../kernel/software_sep_test.hpp) is the pure, allocation-free
LE decoder used by the production IOKit adapter and offline host facades:

```cpp
namespace idroid::software_sep_test {
  enum class Result { NotHandled, Ready, BadArgument, NoSpace, Unsupported };
  struct Decoded {
    bool unwrap;
    uint32_t domain;
    std::span<const uint8_t> input;
    uint32_t output_size, scalar_count; // actual reply counts
  };
  Result decode(bool enabled, uint32_t message_id,
                std::span<const uint8_t> frame, Decoded& out);
}
```

The frame begins after MIG's NDR record, exactly as provided by `mig::Request`.
The adapter remains guarded by the **AppleKeyStore class** at its call site.
Only existing synchronous selector 10/11 signatures are implemented:

| Operation | Scalar inputs | Inline input | Minimum struct capacity | Minimum scalar capacity | Actual reply |
|---|---|---|---|---|---|
| 10 Wrap | exactly 2 | exactly 32 | 40 | 1 | 40 bytes, 1 scalar (domain) |
| 11 Unwrap | exactly 2 | exactly 40 | 32 | 0 | 32 bytes, 0 scalars |

For example 128-byte struct capacity / 4 scalar slots returns exactly 40/1 for
wrap; unwrap with 64-byte capacity and either zero or four scalar slots returns
exactly 32/0. Scalar input 0 is the original bag handle, **not** an owner or an
identity; scalar input 1 must be a nonzero domain at most UINT32_MAX for new crypto.
Native `getpid()` supplies the worker owner; the model uses Always access class 3
and the original domain. RFC3394/AES key wrap remains in the unchanged real worker.

All four OOL address/size fields must be zero. The entire header, scalar counts,
padded inline length, and tail are checked before an RPC or pointer dereference.
MIG padding is size-checked, not required to be zero. A valid new request with
insufficient struct/scalar space returns NoSpace `e00002db`; malformed or unsupported
new input sizes return BadArgument `e00002c2` and do not fall through to plaintext.
No output or scalar data is emitted on a failed operation. Opted-in asynchronous
AppleKeyStore message 2866 returns Unsupported `e00002c7` before any parsing or RPC:
its reference-array layout differs from synchronous calls, and it must not reach
the old plaintext branch. No async selector/layout is guessed. Default profiles
and other classes remain unchanged; synchronous unknown selectors stay NotHandled.

`NotHandled` preserves default behavior, unknown selectors, and only a complete,
matching old iDroid IDKW envelope for selector 11. That envelope still goes through
the **original Reader** and original legacy return/count behavior; it is not
converted, migrated, or claimed to be cryptographic protection. In particular the
old default generic scalar-capacity behavior is not rewritten by this change.
Use one scalar slot for the old persona-style legacy wrap fixture, not the software
profile's four-slot count assertion. Unsupported selectors are not guessed.

## Reproducible offline tests and isolated full build

From the independent worktree `/home/wymk/idroid/fix-connectivity-v071`:

```sh
mkdir -p build/aks-compat
g++ -std=c++20 -O2 -Wall -Wextra -Werror \
  tests/host/software_sep_compat_test.cpp kernel/virtual_core_devices.cpp \
  -pthread -o build/aks-compat/compat-test
timeout 30s build/aks-compat/compat-test \
  /home/wymk/idroid/fix-connectivity-v071/build/sep-worker/sepemu-host

g++ -std=c++20 -O2 -Wall -Wextra -Werror \
  tests/host/virtual_core_devices_test.cpp kernel/virtual_core_devices.cpp \
  -pthread -o build/aks-compat/core-test
timeout 30s build/aks-compat/core-test \
  /home/wymk/idroid/fix-connectivity-v071/build/sep-worker/sepemu-host

# Repeat both with -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer.
# This host mmap fixture intentionally retains allocations for process lifetime:
# ASAN_OPTIONS=detect_leaks=0 timeout 45s <sanitized-test> <absolute-worker>

cmake -S . -B build/aks-compat/android-make -G "Unix Makefiles" \
  -DCMAKE_TOOLCHAIN_FILE=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/build/cmake/android.toolchain.cmake \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release
cmake --build build/aks-compat/android-make -j6
```

[software_sep_compat_test.cpp](../tests/host/software_sep_compat_test.cpp) exercises
all truncation positions, padded/oversized/trailing lengths, 128/64/4/zero capacities,
scalar counts, malformed OOL/domain fields, default/unknown negative behavior,
complete legacy envelopes, and 10,000 deterministic malformed frames. It captures
the **first standard compatibility wrap without an owned Boot**, verifies
32→40→32 and non-plaintext output, and rejects wrong domain 6 and tampering.
The original core harness now tests both ordinary-OFF and compatibility profiles,
with test-unlock authorization independently false/true, plus the existing
fork/owner/P256/baseband/transport regressions.

Eight test-only exec fixtures also prove fail-closed initialization: rejected Boot,
unexpected Boot payload, still-OFF, unlocked, first-unlock, bad initial Info,
bad post-Boot Info, and EOF. They record only op letters in temporary test files;
expected traces are I, IB, or IBI, never a repeated B. Subsequent wrap and owned Boot
both fail with channel Error `e00002bc` and a second init cannot restart the profile.
These fixtures do not replace the real worker crypto tests.

Optimized and ASan+UBSan runs passed: decoder 10914 checks;
parser/default/bootstrap 10976; core ordinary profiles 112/115 and compatibility
profiles 123/126; transport/default 31. Counts include inherited pre-fork checks
and are not a single summed check count. The complete NDK r29 Clang 21 Android-29
static aarch64 kernel compiled and linked in the **separate**
`build/aks-compat/android-make` directory; the frozen connectivity output was not
overwritten. The build has one existing unrelated ignored-getrandom-return warning
in the loader. Kernel SHA-256:
`c3cb763421ac43b0f8c26d1997aad2b262ca4eb33d60faf09a2f3a2368e54cc4`.

The host harness replaces only arm64 shared-arena allocation/locking and exact
native-endpoint registry plumbing with portable mmap/futex wrappers. It is **not**
an iOS/MIG or physical-device runtime pass. The separate guest public-IOKit smoke
must be built, signed, and reported independently. ADB is offline and no device,
keybag, Root/Data volume, installation, or radio operation was attempted.
