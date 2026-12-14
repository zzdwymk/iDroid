# Explicitly simulated virtual baseband (API v1)

This is a functional **local test modem**, not a working cellular radio or a claim
that CommCenter is connected. `kernel/virtual_baseband.hpp` is clean-room C++20;
`tests/host/virtual_baseband_test.cpp` exercises the AT and IPv4 data behavior.

Every output record, packet, status and snapshot identifies its source as
`Source::SIMULATED`. `Modem::sourceName()` returns `SIMULATED`; AT bytes alone are
not enough to identify their origin, so adapters **must preserve the metadata**.
There is no real IMSI, IMEI, ICCID, SIM PIN, card key, Apple identity, radio
attachment, operator authentication, IMS, telephone, SMS or emergency service.
Commands requesting these operations are unsupported, not reported successful.

## Deliberate activation and registration

The constructor is disabled. `enableSimulation(Config)` is the only opt-in; an
invalid configuration or repeated enable leaves the current modem unchanged.
Defaults are SIM absent, CFUN 0, no registration, no attachment, no contexts and
no data link. SIM absence never registers or attaches.

```cpp
using namespace idroid::virtual_baseband;
Modem modem;
Config config;
config.sim = Sim::VirtualTestSIM;       // Synthetic fixture, no subscriber credentials.
config.link = Link::IPv4IcmpEcho;       // Explicit synthetic data behavior.
config.local = {192, 0, 2, 2};          // CID 1; CID 2 is 192.0.2.3.
config.peer = {192, 0, 2, 1};           // Local synthetic echo responder, NOT a router.
config.mtu = 576;
auto enabled = modem.enableSimulation(config);
auto powered = modem.submitAT("AT+CFUN=1");
// Drain pollOutput() after every accepted command in an actual transport.
auto registered = modem.setVirtualRegistration(true);
auto attached = modem.submitAT("AT+CGATT=1");
auto defined = modem.submitAT("AT+CGDCONT=1,\"IP\",\"idroid.simulated\"");
auto activated = modem.submitAT("AT+CGACT=1,1");
```

CFUN=1, inserting a test SIM and selecting the test operator do **not** automatically
register. The owning test harness must call `setVirtualRegistration(true)` after
CFUN=1 with `VirtualTestSIM` and an operator mode other than deregistered. This
explicit input is not a real network event. `CGATT=1` additionally requires the
configured echo link. `CGACT=1,cid` additionally requires a defined context and
attachment. A context definition alone proves neither attachment nor data access.

Only `iDroidSIMULATED`, test MCC `001` / MNC `01` (`00101`), access-technology
value 7 and APN `idroid.simulated` exist in this fixture. These values describe
synthetic responses, not LTE capability or 3GPP certification. CSQ is 21,99 while
registered and 99,99 otherwise; it is not Android signal strength.

## Bounded public API

Namespace: `idroid::virtual_baseband`; `kApiVersion = 1`.

- `enableSimulation(Config)`, `reset()`, `disable()` control the lifecycle.
- `submitAT(string_view)` consumes exactly one complete command transaction.
- `pollOutput(Output&)` returns one response or registration URC FIFO record.
- `setVirtualSim(Sim)` / `setVirtualRegistration(bool)` are explicit harness inputs.
- `snapshot()` exposes simulated power, SIM, registration, attachment, reporting,
  context state and session generation.
- `submitIPv4(cid, session, span)` / `pollPacket(Packet&)` implement the synthetic
  data path. Packets carry CID and generation in addition to simulated source.

There are two contexts, 32 output records of 512 bytes, eight IPv4 reply records
of at most 576 bytes, and no stream accumulator. There are no allocations,
threads, wall-clock dependencies, OS calls, Android APIs, external networking or
hidden tunnel callbacks. State is fixed-size and trivially copyable. **The owning
adapter must serialize calls**: this object does not supply locks, owner identity,
shared-memory placement or cross-process access controls.

Each command stages a bounded state copy, checks its entire response/URC credit
requirement, and commits only after reservation. `QueueFull` means **not consumed**;
drain the relevant queue before retrying. Never replay `Accepted` input. Malformed,
unsupported and invalid-state commands may enqueue one ERROR response, but cannot
alter modem power, SIM, registration, operator selection, attachment, contexts,
session or packet state. Invalid input cannot partially execute a command.
Registration transitions reserve all enabled registration URCs before changing
state; no URC is silently dropped. Only `reset()` and `disable()` are explicit
lifecycle barriers that discard old queues without output credits. The adapter
must invoke these intentionally, not treat them as an AT backpressure workaround.

Reset preserves the initial explicit fixture configuration, returns to CFUN 0,
restores the originally configured SIM, disables echo/reporting/attachment and
clears all contexts and queues. Disable wipes configuration and all queues. A
later enable starts a new session. Session counters never wrap; exhaustion rejects
new session operations. Failed reset/enable leave the old state unchanged.

## Strict AT subset

Input is uppercase printable ASCII, at most 160 command bytes, optionally followed
by one CR or CRLF. No trimming, semicolon chaining, internal controls, NUL, bare LF,
extra fields, leading-zero numeric arguments or arbitrary APNs are accepted.
Response records end in CRLF. Echo defaults off; a successful `ATE1` enables it
for subsequent accepted commands. This transport profile is not a general Hayes
line editor. Responses and URCs are separate FIFO records with metadata.

| Commands | Behavior / restriction |
| --- | --- |
| `AT`, `ATE0`, `ATE1` | Local response and echo control |
| `AT+CMEE?`, `=?`, `=0/1/2` | Generic ERROR, numeric CME or verbose CME errors |
| `AT+CFUN?`, `=?`, `=0/1/4` | Local off/full/disabled-RF state; no automatic registration; reset parameter unsupported |
| `AT+CPIN?` | READY only for explicit `VirtualTestSIM`; absent SIM errors; no PIN/card operations |
| `AT+CSQ`, `=?` | Synthetic signal fixture only |
| `AT+CREG/CGREG/CEREG?`, `=?`, `=0/1/2` | Common synthetic registration state, independent reporting controls; query `n,stat`, URC `stat` |
| `AT+COPS?`, `=?`, `=0`, `=2`, `=1,2,"00101"` | Test operator only; auto/manual selection does not register; `=2` deregisters |
| `AT+CGATT?`, `=?`, `=0/1` | Explicit link and registration required for attach; detach clears contexts |
| `AT+CGDCONT?`, `=?`, `=cid,"IP","idroid.simulated"` | CID 1–2, IPv4 only; cannot redefine an active context |
| `AT+CGACT?`, `=?`, `=0/1,cid` | Only a single explicit CID per command; activation has state guards |
| `AT+CGPADDR`, `=?`, `=cid` | Active address or `0.0.0.0`; undefined requested CID errors |

Reporting values 1 and 2 both emit the minimal `stat` URC. This subset deliberately
does not synthesize LAC, TAC, cell identity or roaming. A registered synthetic
state uses stat 1; otherwise stat 0. The extended registration fields from TS
27.007 are not implemented. Test responses do not imply real circuit-switched,
packet-switched or EPS registration.

## Functional packet behavior, not registration constants

All configured addresses must be unicast host addresses in RFC 5737 TEST-NET-1
(`192.0.2.0/24`), TEST-NET-2 (`198.51.100.0/24`) or TEST-NET-3 (`203.0.113.0/24`).
Network/broadcast octets are excluded. The two local CID addresses must not equal
the configured peer; the base address must leave room for CID 2. MTU is 128–576.
The only endpoint is the local synthetic responder; no route or DNS is created.

For an active CID and its current session:

1. Validate an entire IPv4 packet of 20–MTU bytes: IPv4, fixed IHL 5 (no options),
   total length equal to the submitted span, valid header checksum, nonzero TTL,
   no reserved fragment flag, MF or fragment offset (DF is allowed).
2. Require source equal to this CID's configured address and destination equal to
   the configured RFC 5737 peer. No arbitrary/test-range-only forwarding exists.
3. Require protocol ICMP (other valid IPv4 protocols return `Unsupported`), minimum
   total length 28, echo request type 8/code 0 and valid complete ICMP checksum.
4. Reserve one packet slot before producing a reply. Swap the addresses, set TTL
   64 and type 0, recompute both checksums, preserve identifier/sequence/payload,
   and enqueue the reply with source `SIMULATED`, CID and session.

Odd payload lengths and the full 576-byte packet are tested. There are no IP
fragments, TCP, UDP, IPv6, PPP, serial escape sequences, DNS, NAT, real access
network, IMS or external egress. `Unsupported`, malformed, inactive or stale
packets never enqueue a reply or change state. Packet saturation cannot silently
drop or consume a request.

Registration loss, SIM change, CFUN 0/4, COPS deregistration and detach clear
attachment, all context definitions/activation and pending packets, and advance
the session. Deactivating an active CID advances a global session and clears all
pending packets, preserving the other context's configuration/active state. Callers
must refresh the session even for that other CID. Stale packet submissions are
rejected, including after reset or disable/re-enable.

## Adapter boundary: not yet CommCenter

This model is an independent reusable backend. No registry node, launchd job,
Apple QMI message, IOKit private selector or CommCenter transport was changed.
The existing firmware-preparation registry drops baseband and launchd disables
CommCenter: that is **not evidence** that this model can be automatically consumed.
No claim is made that iOS cellular settings, CommCenter or any Apple daemon already
uses it. A future owned iDroid IOKit/real-service adapter needs an explicit opt-in,
a versioned byte format, strict buffer/selector checks, per-owner access controls,
a lock in shared state, propagation of `SIMULATED` metadata and session generation,
and separate guest transport tests. C++ structs containing views/size_t/enums are
not a guest wire ABI and must not be blindly memcpy'd across the boundary.

## Reproducible offline validation

Run from the repair tree on Linux/WSL; no device command or network access is used:

```sh
mkdir -p build/virtual-baseband
g++ -std=c++20 -Wall -Wextra -Werror -O2 \
  tests/host/virtual_baseband_test.cpp -o build/virtual-baseband/test
build/virtual-baseband/test

g++ -std=c++20 -Wall -Wextra -Werror -O1 -g \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  tests/host/virtual_baseband_test.cpp -o build/virtual-baseband/test-sanitized
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  build/virtual-baseband/test-sanitized

CC=/home/wymk/.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang++
"$CC" -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -O2 \
  tests/host/virtual_baseband_test.cpp -o build/virtual-baseband/test-android
file build/virtual-baseband/test-android
```

Actual results: optimized host and ASan/UBSan pass **352,516 checks**, including
50,000 deterministic malformed/mutated AT cases and 50,000 random/mutated IPv4
cases. The supplied NDK r29 compiler linked an Android arm64 PIE executable
(`/system/bin/linker64`). Cross-compilation is verified; device execution and
an iOS adapter are not. Coverage includes absent SIM/no-link guards, registration
URCs, operator selection/deregistration, both CIDs, checksums/address/length/
protocol/fragment rejection, output and packet saturation, invalid-input atomicity,
session staleness and reset/disconnect cleanup.

Public interface references: [3GPP TS 27.007 archive](https://www.3gpp.org/ftp/Specs/archive/27_series/27.007/),
[RFC 791](https://www.rfc-editor.org/rfc/rfc791),
[RFC 792](https://www.rfc-editor.org/rfc/rfc792),
[RFC 5737](https://www.rfc-editor.org/rfc/rfc5737).
