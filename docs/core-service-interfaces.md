<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# securityd / CommCenter: interface evidence and minimum integration gates

This is a **read-only, clean-room interface study**, not an Apple implementation, hardware SEP, radio, Apple identity, or successful Apple login. Only this document is a source deliverable. Collected programs remain in ignored build storage; no firmware, key, certificate, entitlement blob or disassembly is included here. No device operation, executable invocation, signature/entitlement change, TCC change or existing keybag access is part of this study.

Evidence labels: **P** project source, **M** decoded executable metadata, **C** bounded static call/reference facts, **S** string only, **T** runtime observation. A name, import or string is not a complete protocol; daemon entitlements are not proof that a new peer is authorized.

## Measured inputs and decoder verification (M)

The lead collected exactly two system programs, not user Data/keychains/keys. [The collection record](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-services/collection.json#L1-L14>) was read, and the following lengths/hashes were independently reproduced in Node and Python:

| Ignored input | Bytes | SHA-256 |
| --- | ---: | --- |
| [securityd](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-services/securityd.bin>) | 4,217,344 | `ec612e78788787b6dd7ebabb96a1c8d950b44cad41979fef9d875aac5288c58c` |
| [CommCenter](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/device-core-services/CommCenter.bin>) | 40,386,384 | `8370db22b87cfc8e74429773b4b4944ab766599683385c3a342c2a5dfa237cb2` |

Both are thin little-endian Mach-O64 executables, CPU `0x0100000c`, raw subtype `0x80000002` / arm64e, iOS platform2, minimum/SDK **27.2**, and contain no `LC_ENCRYPTION_INFO`/`LC_ENCRYPTION_INFO_64`. LLVM21 independently reproduced CPU/file-type/minimum/SDK headers. UUIDs are respectively `ddbeb2296f663c86aba2c0640a5269d2` and `21303bff57b73fa1b321388408a63204`.

Chained format is **ARM64E_USERLAND24 / 12** in both active segments. securityd uses import format1, 1,896 imports and 36,615 fixup fields; CommCenter uses import format2, 9,237 imports and 192,589 fields. Neither has multi-start pages. CommCenter additionally has **1,826 unauthenticated high8=0x80 tagged rebase fields** in `__const`: they were retained as tagged/unknown, not silently converted to canonical local addresses. They were not needed for selected Objective-C facts. All class/protocol/category slots resolved: securityd **291/76/13**, CommCenter **225/134/19**. Python independently reproduced class names/counts, fixup/tagged totals and selected AKS/Virtual-SIM method encodings.

Both CodeDirectories are v`0x20400`, SHA-256/hashType2, with XML slot5 and DER slot7, plus a CMS-wrapper slot of **eight bytes / empty content**. securityd flags **`0x2002` (`CS_ADHOC` plus `CS_KILL`)**, identifier `com.apple.securityd`; CommCenter flags **`0x2` (`CS_ADHOC`)**, identifier `com.apple.coretelephony`. These are **prepared ad-hoc snapshots**, not intact Apple production CMS signatures or proof of entitlement/trust verification. This study changed no signature.

Selected ordinary entitlement facts only: securityd declares keystore access-keychain-keys/keybag.create/keybag.load/lockassertion and `com.apple.private.applecredentialmanager.allow`; CommCenter declares `com.apple.basebandd.xpc.allow`, AppleBasebandPCI/Control user-access and `com.apple.keystore.sik.access`. These are daemon declarations, not authorization of a surrogate/new client. No complete entitlement blob is a deliverable.

The in-memory decoder was first checked against [the prior itunesstored input](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/round1-services/itunesstored.bin>): 4,002,592 bytes, SHA-256 `7a3cc642880cfc333d0b0c5d3f7bdc804d94ae78592c10d01a11a947e55b484a`; 353 class slots, 48 protocol slots, eight categories and 31,750 fixup fields resolved. This is a decoder cross-check, not evidence about securityd or CommCenter.

Applied verification procedure:

1. Independently measure length/SHA-256; bounds-check Mach-O64 header and every load command; record `LC_BUILD_VERSION`, UUID and encryption-command presence. Map virtual addresses only through file-backed segment ranges.
2. Parse `LC_DYLD_CHAINED_FIXUPS` header/imports/page starts, including multi-start handling. Check actual pointer format before decoding. Resolve each pointer **field address** to either a local rebase target or an imported symbol; do not treat encoded on-disk values as process addresses. Report unsupported/tagged cases rather than silently masking them.
3. Resolve all Objective-C class/protocol/category slots and both class/instance method lists. Relative method fields are relative to their own addresses; indirect selectors require a second selref resolution. Record owner, selector, type encoding and metadata offset. Extended protocol types or an actual block descriptor are needed before assigning NSObject/block parameter types; `@?` alone is insufficient.
4. Parse the signature superblob using big-endian lengths and slot indexes. Record only CodeDirectory/signature structure and selected ordinary interface entitlement names. An empty CMS wrapper and `CS_ADHOC` describe a **prepared ad-hoc input**, not an intact Apple CMS signature or a trust-validation result.
5. Map direct call sites through the indirect-symbol/stub table, cross-check auth-stub GOT bindings, and use function-start metadata or exact Objective-C IMP ownership. Inspect only bounded call-argument/data-reference windows needed for an interface question, not whole-program disassembly. A symbol label near an address is not reliable function ownership.
6. Independently cross-check the headers/signature and selected typed items with Python/LLVM. Preserve a clear `unknown` for peer identity, private crypto semantics and any unproved transport contract.

## Existing model and ABI facts (P)

[The owned wire header](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.hpp#L4-L29>) explicitly distinguishes `iDroidSoftwareSEP` / `iDroidVirtualBaseband` from Apple interfaces. Requests are fixed-width versioned structures without guest-supplied owner/PID; [production routing](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.cpp#L345-L366>) accepts open type zero and derives crypto owner from native process context. The [private worker exchange](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.cpp#L89-L118>) checks software provenance and permanently fails ambiguous/dead channels, rather than claiming hardware protection.

The narrow optional AppleKeyStore test compatibility branch is only the existing synchronous selector 10/11 shape: two scalars, wrap input32/output40/one actual scalar, unwrap input40/output32/no actual scalar; output fields are capacities. [The production decoder](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/software_sep_test.hpp#L25-L58>) rejects nonzero OOL fields, malformed size/domain/capacity and opted-in async message2866. [Its IOKit call site](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/iokit.cpp#L2412-L2431>) is guarded separately by AppleKeyStore class matching. These numbers are **project compatibility facts**, not numeric selector facts independently derived from securityd: its AKS calls import a separate framework.

Only explicit software compatibility startup sends one Boot and verifies powered/locked/not-first-unlocked state; [ordinary owned mode remains OFF](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.cpp#L288-L342>). No initial launchd/system-keybag integration is justified by this test profile. The [legacy AppleKeyStore branch](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/iokit.cpp#L3211-L3252>) still has fixed selector7/17 state responses and the `IDKW` plaintext/class envelope; it is not secure key storage or faithful SEP state.

[The local RFC3394 implementation](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/sepemu/kw.go#L18-L91>) wraps caller-provided data using standard AES-256-KW and an HKDF context bound to native owner, model access class, opaque domain and ephemeral lifecycle. It does not implement an Apple wrap format, persistent user keybag, attestation, UID key or vendor credential. [Local P-256 generation](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/sepemu/crypto.go#L48-L69>) is ordinary software cryptography without certificate/Apple attestation; the model's separate GCM envelopes are iDroid-only and must not be mistaken for the 32→40 compatibility wire.

[The virtual baseband API](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/docs/virtual-baseband.md#L51-L115>) has explicit simulated AT transactions/URCs and TEST-NET ICMP loopback. Registration/SIM inputs are test controls, not real network events. There is no radio, subscriber credential, operator authentication, IMS, phone/SMS or arbitrary egress. An AT parser is not an Apple QMI or CommCenter provider; [the owned baseband wire](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/virtual_core_devices.hpp#L58-L92>) cannot be exposed as a guessed Apple native structure.

## securityd: actual AKS and credential-manager boundary (M/C)

### Typed ownership and framework APIs

All of the following are decoded method metadata, not flat strings. Offsets are **file offsets in the hashed securityd input**; method encodings describe declared arguments, not private crypto semantics.

| Owner / method | Type encoding | Metadata offset |
| --- | --- | ---: |
| `SecAKSObjCWrappers` / `aksEncryptWithKeybag:keyclass:plaintext:outKeyclass:ciphertext:personaId:personaIdLength:error:` | `B72@0:8i16i20@24^i32@40r^v48Q56^@64` | 2,726,744 |
| Same owner / `aksDecryptWithKeybag:keyclass:ciphertext:outKeyclass:plaintext:personaId:personaIdLength:error:` | same encoding | 2,726,756 |
| `SecDbKeychainItemV7` / `wrapToAKS:withKeybag:accessControl:acmContext:error:` | `@52@0:8@16i24^{__SecAccessControl=}28@36^@44` | 2,799,356 |
| Same owner / `unwrapFromAKS:accessControl:acmContext:callerAccessGroups:delete:keyDiversify:error:` | `@64@0:8@16^{__SecAccessControl=}24@32@40B48B52^@56` | 2,799,368 |

`SecDbKeychainMetadataKeyStore` also has typed validate/new/read/write/fetch/key-for-class methods, including actual-keyclass outputs, keybag/specifier and database arguments. This is a keybag/class/access-control/persistence surface, not just a data wrap primitive.

Binding metadata assigns `aks_wrap_key`, `aks_unwrap_key`, `aks_get_lock_state`, `aks_get_device_state`, `aks_get_system`, `aks_generation`, load/unload-bag, bag UUID, backup operations and `aks_ref_key_*`/`aks_params_*` to **AppleKeyStore.framework**. Bounded call facts strengthen the dependency: `SecDbKeychainItemV7 wrapToAKS:...` at IMP `0x10001363c` calls `aks_params_create` / `aks_ref_key_create` / `aks_ref_key_encrypt` / `aks_ref_key_get_blob`; `unwrapFromAKS:...` at IMP `0x10000db8c` calls create-with-blob, external-data, parameter DER, decrypt and delete/free APIs. Separate direct calls to ordinary `aks_wrap_key` / `aks_unwrap_key` occur at `0x10000d50c` / `0x10000d57c`.

`OTAppleKeyStoreActualAdapter` owns events-register/unregister methods which bind `AKSEventsRegister` / `AKSEventsUnregister`. Extended `OTAppleKeyStoreAdapter` protocol metadata (offset2,807,696) specifies a dispatch-queue object and callback encoding `v@?i^{__CFDictionary=}`: event integer plus CFDictionary pointer. Ownership, event enum/dictionary contents, callback lifetime and delivery semantics still need permitted runtime verification.

**Numeric AppleKeyStore/AppleSEPManager IOKit selector mapping remains unknown in this two-executable scope.** The calls above go into the separate AppleKeyStore framework; the executable does not expose their internal user-client mapping. No `AppleSEPManager` matching name was found in securityd. Do not substitute unrelated direct IOKit numbers or infer private AKS formats/classes from import names.

### Direct IOKit calls are AppleCredentialManager, not AKS

A bounded matching/open sequence at `0x100275c8c`–`0x100275cc4` passes the exact C string **`AppleCredentialManager`**, VA `0x1002af3cd` / fileoffset2,814,925, to `IOServiceMatching`, then gets a service and calls `IOServiceOpen` with **type0**. Auth-stub GOT bindings independently agree with the indirect-symbol table.

| Actual service | Call / call site | Verified shape | Not established |
| --- | --- | --- | --- |
| AppleCredentialManager | `IOConnectCallStructMethod`, `0x100275e3c`, selector **0** | input pointer/size; output pointer/in-out size | command payload layout and authentication/crypto meaning |
| Same connection storage | `IOConnectCallScalarMethod`, `0x10009b50c`, selector **2** | no input scalars; one scalar output slot | returned value/policy semantics |

These numbers are **not AppleKeyStore selectors** and must not be added to an AKS backend under those meanings. In particular, a generic success reply from this service would be unsupported authentication behavior.

### Token and local-crypto alternatives

The executable imports Security.framework `SecTokenItemValueCopy` and token-ID attribute constants for AppleKeyStore/SecureEnclave/SecureElement. `CryptoTokenKit` and `UseTokens` are strings at offsets2,848,693/2,848,708; no `tokend` or `TKToken` name was found. There is **no established software-token/tokend provider factory, registration, peer-authentication or request/reply contract** in these inputs. The CryptoTokenKit string is not evidence that an arbitrary software token can replace the securityd keybag backend.

Ordinary `CCCryptorGCM`, P-256 corecrypto generation, `SecKeyRawSign` / `SecKeyRawVerify` and normal SecKey creation/public-key APIs are actual imports/direct dependencies. They support a local-crypto route for **owned synthetic data**, not proof that all keychain/account operations can run without SEP. SecureEnclave attestation key-type constants are present, but no complete attestation-generation contract or trusted Apple identity was established. Private reference-key/access-control/persona semantics remain **unknown**, and the project's native-PID owner/model classes do not by themselves reproduce an Apple system keybag shared across clients.

## CommCenter: real baseband controls, QMI and virtual-SIM boundary (M/C/S)

### Direct IOKit control calls

Five bounded matching sequences use exact **`AppleBaseband`**, VA `0x102157489` / fileoffset34,960,521, not the owned iDroid modem name. Matching/open is confirmed, **open type0**. Indirect symbols and auth-stub GOT bindings agree. The following are only observed call shapes, not permission to implement guessed semantics:

| Call site | Scalar selector | Input / output facts |
| --- | ---: | --- |
| `0x100cea6bc` | forwarded; a tail wrapper at `0x100cea718` supplies **6** | no input or output scalars |
| `0x100cea818` | **7** | no input or output scalars |
| `0x100cea994`, `0x100cea9f8` | **1** | one input scalar, respectively1 then0; no output |
| `0x100ceab6c` | **9** | no input or output scalars |
| `0x100ceae44` | **3** | no input; one scalar output slot |

The last path also registers **`IOGeneralInterest`** (string VA`0x1021574b1`) with `IOServiceAddInterestNotification`. Lifecycle/state/notification values, user-client class and all transport payload semantics remain unknown. None of these call sites is an AT byte stream or QMI message transport. No real service request was sent in this study.

### QMI/command-driver surface is real; software modem is unproved

The executable binds `QMIClientPool::requestClient(qmi::ServiceType, std::string, QMIVirtualClientCallback*, xpc::connection)` and `QMIVirtualClient::{disconnect,disableNasServingSystemIndications}` to **libCommCenterMCommandDrivers.dylib**. Three actual requestClient calls occur at `0x1014f2d84`, `0x1014f2e6c`, `0x1014f2f50`, and their auth-stub binding was cross-checked. This is an internal QMI client/IPC boundary, **not a verified virtual RF/modem surrogate**. The mangled interface does not determine object layout, message IDs/TLV schema, XPC service name, connection ownership, callback lifetime or response semantics.

Other dependencies include `CommandDriversFactory::create(shared_ptr<Registry> const&)` in libCommCenterCommandDrivers, AppleBasebandManager client commands, libQMIParserDynamic, libRemoteTelephonyTransport and libTelephonyBasebandDynamic. The direct `TelephonyBasebandCreateController` call is at `0x101610e1c`. ATCommandStudio imports observed here are thread/mutex/condition/timer utilities, not a proved public AT injection transport. No `AT+...` command string was found in the executable's C-string section. Public 3GPP AT support in the owned model therefore cannot simply be wired to these private APIs.

Exact whole-input ASCII searches found no `VirtualModem`, `virtualModem`, `SoftwareModem`, `softwareModem`, `moduleName` or `ModuleName`. **The selected moduleName, its configuration source and any software-modem provider are unknown**, not proved absent from all dependencies. Do not invent a module name or treat an import containing Virtual as a complete simulation mode.

There is a real typed **virtual-SIM**, not virtual-modem, surface: `CTXPCClientHandler setVirtualSimMode:withDualSim:completion:` (offset28,896,980), type `v32@0:8B16B20@?24`; extended `CTXPCServiceVinylInterface` metadata gives completion `v@?B@"NSError"`. A separate actual import/call to `VinylCommandDriver::setVirtualSimMode(bool,bool,std::function<...>)` confirms the Vinyl command-driver dependency. Peer entitlement, runtime configuration and its SIM/carrier semantics remain unknown. No permission/configuration was changed and this is not a replacement for carrier authentication.

The executable additionally imports/calls AppleKeyStore `aks_system_key_sign` at `0x1011fad64`, consistent with its declared SIK access. A local P-256 key is not this system key or a trusted subscriber/Apple credential. NetworkExtension `NEVirtualInterface*` imports establish virtual-network plumbing dependencies, not a synthetic modem or real cellular registration.

## Minimum verifiable route and remaining gates

1. **Keep the currently running system untouched.** Continue only the already owned, explicit, stateless guest IOKit API and narrow synthetic AppleKeyStore memory profile. The lead reports separate real native guest checks (core266 / AKS66); this researcher performed no device operation. Those checks do not establish securityd/CommCenter runtime attachment, and the original system still uses its previous backend.
2. **AKS next gate is API breadth and semantics, not a fake service-presence result.** Resolve the separate framework's exact numeric selectors, sizes/counts, bag/persona/class handling, reference-key/DER operations and AKS event rules using permitted interface evidence. Create fresh synthetic-only probes with negative/capacity/lock/owner checks. Keep defaults/old IDKW reader unchanged and never attach the ephemeral model to an existing user keybag. Do not reinterpret model Always/class3 as a verified Apple protection class.
3. **Local software cryptography is the achievable safe subgoal.** Owned P-256/sign/verify/wrap tests and explicitly configured test applications can consume the documented iDroid ABI now. A genuine software-token provider would require its actual public/private registration and authorization contract; the two executables do not supply one. Do not modify signing, entitlements, trust or TCC to manufacture access.
4. **CommCenter next gate is a verified driver/provider transport.** The measured AppleBaseband selectors are a bounded control/state surface only. Before any adapter, establish an authorized module/factory selection and exact QMI/IPC request/reply/event/packet boundary, including service discovery, message/TLV IDs, sizes, ownership, callback lifetime, resets and failure behavior. A clean-room surrogate must preserve SIMULATED provenance and errors, never report real radio/carrier authentication or claim phone/SMS/Apple login.
5. **Stop at unknowns.** If peer identity, crypto/access-control semantics, carrier/attestation credentials or provider wire cannot be verified, keep those operations unsupported. Adding truthful unsupported responses is preferable to a success constant. No firmware implementation, real keys/DRM/Apple attestation or carrier credentials should be copied or bypassed.

The executable study is complete at **M/C/S**, with independent metadata checks. It has **no T** for either system daemon. It delivers a narrower, verifiable interface route, not a claim that simulation enables Apple login or that securityd/CommCenter is already repaired.
