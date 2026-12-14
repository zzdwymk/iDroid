# Building the DNS guest on Linux

> Coordinator runtime update: On the authorized PJZ110, the stateless guest completed all 11 libc/CF/XPC/dispatch checks with native exit 0. This does not validate the DNS daemon/configd or arbitrary Darwin ABI. See [coordinator device-runtime results](device-runtime-results.md). Earlier build-agent statements below saying offline/not executed describe their earlier stage, superseded only for these exact tests; full-system/Apple-authentication boundaries remain.


The original `scripts/build-dns.sh` uses Xcode. `scripts/build-dns-linux.sh`
builds the same project-owned DNS source and the stateless
`tests/guest/dnsbridge_smoke.c` on Linux. It does **not** download an Apple SDK,
accept an SDK agreement, copy Apple headers/implementations, or change device
signing policies. Build inputs and outputs stay in ignored
`build/round1-dns-build/`; none of them belong in a patch/commit.

## Two explicitly different modes

- Default: independently written minimal C interface declarations and text link
  stubs generated under `build/round1-dns-build/interfaces/`. They contain only
  API types/names, Darwin layout/constants, and import IDs. They are **not** an
  Apple SDK, replacement runtime libraries, or evidence of ABI compatibility.
- Optional: set `IOS_SDK` to an already legally obtained and authorized local SDK
  and `DNS_IOS_SDK_VERSION` to its version. Merely finding an SDK on the Internet
  does not authorize its use. This script never accepts its agreement for you.

Interface origins: this project's `kernel/darwin.h`, `kernel/bsd_if.cpp`, existing
`guest/dns/idroid-dns.c`, and the import/install-ID metadata of the project's
previously running DNS executable. Public documentation describes
[CFArray callbacks](https://developer.apple.com/documentation/corefoundation/cfarraycallbacks),
[CFDictionary callbacks](https://developer.apple.com/documentation/corefoundation/cfdictionarykeycallbacks),
[XPC dictionaries](https://developer.apple.com/documentation/xpc/xpc_dictionary_create(_:_:_:)),
and [Clang's arm64e ABI](https://clang.llvm.org/docs/PointerAuthentication.html).
CF callback records remain opaque: we pass the addresses of system-provided
callback tables rather than reconstructing or implementing them.

## Toolchain requirements and an important LLVM 21 trap

Use Linux Clang with arm64e support, Python 3, and **an arm64e-capable Mach-O
linker**. NDK 29 Clang 21 works for compilation. Its accompanying LLD 21 does
not work for this link: it accepts `-arch arm64e` but emits subtype `ARM64_ALL`,
and rejects arm64e chained fixups. Do not repair the header manually or describe
that output as arm64e. A header check in the build script rejects it.

LLVM's current [arm64e target](https://github.com/llvm/llvm-project/blob/main/lld/MachO/Arch/ARM64.cpp)
provides the proper subtype and authenticated stubs. The tested linker is the
Ubuntu noble LLVM snapshot from [apt.llvm.org](https://apt.llvm.org/noble/):

| Package | Tested version / SHA-256 |
| --- | --- |
| `lld-24` | `1:24~++20261208082150+5fcc881f8abb-1~exp1~20261208202203.1981` / `c345d92013942b19ff35bfa61dce13ac35b53ac5a17e5bf52c7b9ac61749ff99` |
| `libllvm24` | Same version / `e0b3ab092af0e89262bfcd0fcfac65845ed2fa22529a9c6a975bf70a9e3f84cd` |

The packages were downloaded over HTTPS, checked against the package index's
SHA-256, and extracted with `dpkg-deb -x` into the build directory, **not installed
system-wide**. The package metadata is retained in
`build/round1-dns-build/llvm-nightly/manifest.json`. The host also needed
`libz3-4=4.8.12-3.1build1`, downloaded with Ubuntu's `apt-get download` and
extracted into the same root. Other normal host dependencies are listed in that
manifest. To reproduce the pinned snapshot, download the named `.deb` files from
`https://apt.llvm.org/noble/pool/main/l/llvm-toolchain-snapshot/`, verify the
hashes above, and extract them under `build/round1-dns-build/llvm-nightly/root`.

The linker then is `llvm-nightly/root/usr/bin/ld64.lld-24` beneath the output
directory. Its shared libraries are in `llvm-nightly/root/usr/lib/x86_64-linux-gnu`.
The script uses these local libraries, or an explicit `DNS_LD64` linker path.
It explicitly enables `-fptrauth-calls -fptrauth-intrinsics` for NDK Clang: this
compiler does not enable those features merely because its target says arm64e.
This is normal compiler ABI generation, not disabling pointer authentication.

## Normal ad-hoc signing of our programs

`ldid` is used only as a standalone tool to sign our executable. The tested
[ProcursusTeam ldid](https://github.com/ProcursusTeam/ldid) version is
`2.1.5-procursus8`, commit `18255c55405ab1702d8677bf42018eadc76e0b87` (AGPL-3.0).
Its source is not copied into iDroid. Build it in the ignored directory; no keys
or certificates are used:

```sh
mkdir -p build/round1-dns-build/ldid-deps
cd build/round1-dns-build/ldid-deps
apt-get download libplist-dev=2.3.0-1~exp2build2 libplist-2.0-4=2.3.0-1~exp2build2
for deb in ./*.deb; do dpkg-deb -x "$deb" root; done
cd ..
git clone https://github.com/ProcursusTeam/ldid.git ldid-src
git -C ldid-src checkout --detach 18255c55405ab1702d8677bf42018eadc76e0b87
make -C ldid-src -j2 VERSION=2.1.5-procursus8 \
  LIBPLIST_INCLUDES="-I$PWD/ldid-deps/root/usr/include" \
  LIBPLIST_LIBS="-L$PWD/ldid-deps/root/usr/lib/x86_64-linux-gnu -Wl,-rpath,$PWD/ldid-deps/root/usr/lib/x86_64-linux-gnu -lplist-2.0"
```

This uses already installed host `g++`, `make`, `pkg-config` and OpenSSL
development libraries. The downloaded libplist development/runtime packages
are extracted, not installed. These commands are explicit optional bootstrap
steps; the normal build performs no downloads.

The daemon is signed with `ldid -Cadhoc -Sguest/dns/idroid-dns.entitlements`,
exactly the pre-existing, narrow configd store-key entitlement. No new private
entitlement is invented. The smoke gets `ldid -Cadhoc -S` with **no entitlements**.
`-Cadhoc` matters: this ldid's default CodeDirectory flags are zero even without
a certificate. The resulting regular ad-hoc signature does not authorize
execution on an unmodified physical iOS device or bypass Apple's loading policy.

## Build and inspect

From the repository root on Linux:

```sh
bash scripts/build-dns-linux.sh
# Or override the existing tool paths:
DNS_LLVM_BIN=/path/to/llvm/bin DNS_LD64=/path/to/arm64e/ld64.lld \
  LDID=/path/to/ldid bash scripts/build-dns-linux.sh
# Only with an already authorized SDK:
IOS_SDK=/path/to/iPhoneOS.sdk DNS_IOS_SDK_VERSION=27.2 \
  bash scripts/build-dns-linux.sh
```

Outputs: `idroid-dns`, `dnsbridge_smoke`, their objects, `*.macho.txt`,
`*.imports.txt`, `toolchain.txt`, and `build-report.json`. All are inside the
ignored output directory, not automatically copied into `build/guest-dns` or
packaged/deployed. `DNS_LINUX_OUT` can select another directory **under build**.

The build uses `-Wall -Wextra -Werror`, verifies `MH_EXECUTE`, arm64e subtype,
iOS platform, normal ad-hoc CodeDirectory flags, all code-page hashes and
embedded entitlement/requirements hashes. It compares the daemon's entitlement
plist to the existing source file, and requires that the smoke be unentitled.
It leaves undefined dynamic imports bound to the real system libraries; the
text stubs are never embedded as fake runtime implementations.

The first verified build produced:

| Program | Bytes | SHA-256 |
| --- | ---: | --- |
| `idroid-dns` | 58,288 | `82790d43f3e2cb0044c5514802e3469a31d4e2519468b8b0101af7a8a1570259` |
| `dnsbridge_smoke` | 55,008 | `99de9b975cb6419e0d7e6fba8b2d060d5f492c7f29446e3e6cd09f299a030c37` |

Hashes include debug paths/tool versions and may differ in another checkout.


Offline verification in the repair tree passed:

- Existing `dnsresolvertest`: 183 checks, compiled/run with ASan and UBSan.
- Existing `dnsreplytest`: 76 checks, compiled/run with ASan and UBSan.
- Independent execution of the script's signature validator accepted the signed
  pair, rejected a flipped executable code-page byte, and rejected a substituted
  `ARM64_ALL` subtype.
- An output path outside `build/` was rejected before creating the directory.
- `bash -n scripts/build-dns-linux.sh` and `git diff --check` passed.

The offline harness and logs are build-only material. These checks do not replace
coordinator-run guest execution; no runtime `PASS` is claimed by the build itself.

## Stateless guest verification (separate from compilation)

The smoke checks libc memory/IPv4/errno and compile-time Darwin types, CF UTF-8
strings/`CFSTR`/array/dictionary callbacks, XPC scalar/data/nested dictionary/array
operations, a dispatched by-reference block, and timer firing/cancellation.
It does not resolve DNS, open a Mach listener, change configd, open/write Data
files, scan interfaces, or access real radios. Its two dispatch waits have five
second deadlines. A failed timeout exits without releasing a potentially live
asynchronous object. Expect eleven individual `PASS` lines plus
`dnsbridge_smoke: PASS (0 failures)`, and require an actual exit code of zero.

The device coordinator can stage just the smoke and run it against the existing
root with an **entirely new unique scratch directory**, `--panel-port 0`, no GPU
arguments, and no boot/prepare-data operations:

```sh
# Parameters are the coordinator's existing paths, not instructions to restart iOS.
run-as dev.idroid.panel IKERNEL --root ROOT --scratch UNIQUE_SCRATCH \
  --panel-port 0 --log missing --only dnsbridge_smoke \
  /usr/local/bin/dnsbridge_smoke
```

Do not invoke the generic shell-target `run.sh`: it stops existing guests, and
even its app mode reuses the `files/dev/run` scratch directory. The build agent
does not operate the device. A passed smoke verifies only this component's
interfaces on that guest/runtime, **not** arbitrary Darwin ABI conformance,
configd publication/retry, DNS-SD protocol behavior, packaging/deployment, or
end-to-end App Store/Apple authentication. Those require separate coordinator
tests and must not be inferred from successful compilation.
