<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Device-service interfaces: measured facts and integration gates

This is local read-only interface research, not Apple implementation or runtime success. Firmware binaries, complete entitlement blobs, keys/certificates and disassembly remain outside Git. The user subsequently prioritized SEP/security-chip/baseband; the Bluetooth/location observations below are archival interface evidence, not the current implementation target.

## Evidence and inputs

L = launchd declaration, R = registry, M = Mach-O/Objective-C metadata, C = limited static call/data-reference evidence, S = string only. This research has no runtime T evidence. Typed names or metadata do not alone prove a working attachment.

The four [collected executable inputs](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/build/round1-services/collection.json>) were independently read and their hashes/lengths matched: appstored 7,873,792 bytes, itunesstored 4,002,592, bluetoothd 13,160,160, locationd 40,271,920. They are thin little-endian arm64e executables, iOS platform/minimum/SDK 27.2, with ARM64E_USERLAND24 chained pointers and no LC_ENCRYPTION_INFO_64 command. All class slots resolved (700/353/101/666); BTVCHciManager's 76-method table and CLSimulationControllerAdapter's 29-method table were reproduced by an independent decoder.

Every collected CodeDirectory is v0x20400, flags0x2/CS_ADHOC, hashType2, with XML/DER slots and an empty CMS wrapper. These are prepared guest-root snapshots, **not intact Apple production CMS signatures or proof of trust verification**. No signing changes were performed by the researcher.

The saved registry consumed 284,296 bytes, 15,527 objects and 372 nodes using the [project format](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/fwprep/registry.go>). No raw firmware property dump is a source deliverable.

## SEP, security chip and baseband: current known compatibility

[Current IOKit implementation](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/kernel/iokit.cpp>) originally accepts AppleSEPManager without a full command backend. AppleKeyStore selector7 returns fixed no-passcode/open flags6; selectors10/11 use IDKW/class/plaintext envelope; selector17 emits sls=3. These are compatibility responses, not hardware isolation, AES wrapping, real password protection or Apple identity. [The persona memory test](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tests/guest/persona.c#L81-L105>) tests the known wrap32→40→32 shape and wrong-class rejection. SMC similarly enumerates no keys and returns explicit missing-key results; it is not SEP.

[Registry preparation](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/tools/fwprep/registry.go>) removes baseband; CommCenter is disabled by the service policy. No secd/CommCenter executable or runtime request trace was collected, so full private SEP/baseband wire behavior is unestablished. The new software models and iDroid-owned interfaces must not be presented as a complete Apple firmware/CommCenter implementation.

## App Store dependency evidence (L/M)

Saved jobs retain appstored/itunesstored/amsaccountsd; akd/appleaccountd/amsengagementd were disabled. Retention is not liveness. Both executables load Accounts/AuthKit/AppleMediaServices/StoreServices/iTunesStore/CFNetwork/Security/SystemConfiguration/MobileInstallation/IOKit. appstored also imports AppStoreFoundation/AppStoreUtilities/InstallCoordination and binds ACAccountStore, ASDRequestBroker, network reachability and SecTrustEvaluateWithError. itunesstored binds AMSAuthenticateTask, AKAppleIDAuthenticationErrorDomain, SSAccountStore and SSVFairPlaySAPSession; ServerAuthenticationOperation and AuthorizeMachineOperation are actual classes, and SecKeyCopyAttestationKey/SecKeyCreateAttestation are static dependencies.

This strengthens an account/authentication/personalization risk, **not the cause of the reported failure**. Observe actual service availability, peer rejection, DNS/TLS/server response and account errors separately. Do not bypass trust, FairPlay, attestation or purchase authorization. A virtual serial/local P256 key is not an Apple credential.

## Bluetooth transport evidence (R/M/C; archived)

Only two BT-named nodes exist in the saved registry, both DeviceTree-plane IOService nodes without IOUserClientClass; they are not a working controller. Strings/metadata identify AppleBluetoothModule, AppleBTMgmt and AppleBTHci. Limited call evidence confirms module matching/open(type0), and three scalar-management calls using selectors5/4/3 with no inputs/outputs; semantic names and HCI private ABI remain unknown. These numbers must not be used as guessed HCI selectors.

A real in-process virtual path exists: BTVirtualTransportRegisterCBs (string fileoffset10,754,929) registers a five-callback table, whose create wrapper invokes BTVCHciManager activate and its event/data completion setters. The write wrapper calls transportWriteCmd:length:amountWritten:dtor: / transportWriteData:... (B44@0:8*16S24^S28^?36). The command writer reads LE opcode bytes0..1, parameter length byte2, then parameters at+3: **no H4 type byte**. The actual event/ACL callback block signature is v24@?0i8^v12I20: int status, void* buffer, uint32 length. Callback/destructor lifetime, mode selection and runtime attachment remain unverified. No implementation/disassembly was copied into source.

## Location simulation evidence (M/C; archived)

CLSimulationXPCServerInterface inherits CLSimulationLocationProtocol. Typed methods include start/stopLocationSimulation, appendSimulatedLocations:(NSArray), setSimulationScenario:(NSURL), flushWithReply:/isSimulationRunningWithReply:(void,bool block), and byte/double behavior parameters whose valid enums/units are unknown.

Static call/data-reference evidence confirms listener:shouldAcceptNewConnection: checks the **peer** entitlement com.apple.locationd.simulation as NSNumber/bool and rejects the negative path; it constructs the actual protocol interface and allows NSArray/CLLocation for appendSimulatedLocations:, argument0, not a reply. This is stronger than the provider's own entitlement metadata, but **does not grant a new client permission**. Do not bypass the gate, manufacture trust, or assume runtime source/accuracy/privacy semantics. An authorized status query would still prove only query compatibility.

EAAccessory NMEA notifications, CLAccessoryObserver and CLNmeaProvider/CoreGPS symbols are present; no arbitrary NMEA fd/file/provider ABI was established. A local NMEA generator is not evidence that Maps consumes it.

## Completion boundary

Local executable-interface research is complete. Native adapter/runtime validation is not. Required remaining evidence includes permitted guest execution, exact relevant client/transport behavior, original framework callbacks and actual App Store failing requests. [Core IOKit simulation](<//wsl.localhost/Ubuntu-24.04/home/wymk/idroid/fix-connectivity-v071/docs/virtual-core-iokit.md>) is a separate explicitly software, ephemeral, iDroid-owned implementation; its host tests are not Apple identity or real SEP/baseband runtime proof.
