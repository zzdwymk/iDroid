<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Local virtual serial number

`fwprep` can set a **local virtual identifier** on an existing, privately owned iDroid
root without unpacking firmware or preparing its Data volume again. This is not an
Apple-issued serial, an Apple account credential, or proof of a physical device.
It does not enable Bluetooth, activation, App Store authentication, or other Apple
services. It does not change the existing App Store recovery policy.

## Set an existing root

Stop the guest before editing its root. Do not run another install, registry refresh,
or serial update concurrently. Use the host `fwprep` binary built from this version:

```sh
# Explicitly select the synthetic default; no user-supplied value is needed.
build/host/fwprep registry -root /path/to/private/root -serial-default

# Or choose a different local test identifier.
build/host/fwprep registry -root /path/to/private/root -serial IDROID000042
```

The default is `IDROID000001`. It is deliberately synthetic and not globally unique.
A custom value must contain **8–32 uppercase ASCII letters or digits**. Lowercase,
spaces, punctuation, Unicode, NULs, and line breaks are rejected, not silently
normalized. An explicitly empty `-serial` is an error. Use exactly one serial option,
with `-root` and no DeviceTree argument or `-camera` option.

This command requires a valid, existing `fwprep`-generated `registry.bin`; it does not
create a new root. It works for legacy roots without a retained DeviceTree or a current
registry version stamp. It does **not** invoke `install`, `data`, `job`, or a general
registry migration. A corrupt or ambiguous registry is rejected without changing files.

## What changes

The narrow operation preserves the registry's ordered values, numeric widths, nodes,
IDs, device model/board/type, UUIDs, MLB, chip/MAC identifiers, and all unrelated
properties. It synchronizes:

- The IODeviceTree root's `serial-number`: OSData containing the selected ASCII value
  followed by one NUL. Existing `serial-number` properties elsewhere in that DeviceTree
  plane are synchronized as well; unrelated IOService serials are left alone.
- The AppleARMPE platform expert's `IOPlatformSerialNumber`: an OSString without a NUL.

It writes only `System/Library/Caches/idroid/registry.bin` and a private, newline-terminated
`System/Library/Caches/idroid/serial-number` configuration file (mode `0600`). The
registry's existing file permissions are preserved. `registry.version`, `DeviceTree`,
`identity`, Data-volume contents, and launchd configuration are not modified by this
operation. Repeating the same request does not rewrite files or alter modification times.

No serial option on an already-current root retains its existing identifier unless a
stored override exists. Newly generated registries use `IDROID000001` by default for
phone, watch, iPad, and Mac roots; this does not change their models or version stamps.
Registry versions are not bumped merely to force existing roots to adopt a new serial.

## Persistence and recovery

Normal `fwprep registry -root ROOT [DEVICETREE]` refreshes, reinstalls, and legacy
registry migrations read the private config and retain the selected override. Even
when the registry version is current, refresh reapplies a stored value if a previous
interruption left the registry out of sync. A general refresh still performs its usual
registry regeneration or service migration when needed; preservation of arbitrary
custom properties across that unrelated regeneration is not promised. The explicit
serial command is the narrow, property-preserving operation.

The root and its registry directories must be real directories, not symbolic links.
The config and registry must be regular files. The config must be private (no group or
other permissions), at most 33 bytes, and contain exactly one validated value followed
by a newline. An invalid config causes both updates and refreshes to fail before writing.
Repair an invalid config offline after verifying that the selected root and file are
indeed yours; the tool never guesses a replacement for corrupted configuration.

Writes use a synced temporary file followed by rename. The config is committed first:
if the registry write reports an ordinary error, the old config is restored (or the
new config removed). A rollback failure is explicitly reported. There is no multi-file
transaction across a process crash or power loss; on the next successful refresh the
stored config is authoritative and is reapplied. Use only a private offline root,
not a directory concurrently writable by an untrusted guest. This feature does not
provide a lock against concurrent root writers.

Removing the config alone only removes persistence; it does not revert the serial
already present in `registry.bin`. To select another serial, rerun the explicit command.

## Host fixture tests

No firmware or attached device is required. Use Go 1.26 or newer and a host C compiler
(the complete `fwprep` package uses cgo):

```sh
cd tools/fwprep
GOTOOLCHAIN=local go test -run '^TestSerial' -count=1 .
```

The synthetic fixtures exercise both property representations, unknown-property and
identity preservation, legacy no-tree roots, CLI validation, no-write failures,
permission/symlink rejection, repeated-operation idempotence, refresh/reinstall/crash
recovery, write-failure rollback, and phone/watch/iPad/Mac generation.
