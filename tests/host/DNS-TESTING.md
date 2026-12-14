# Offline DNS regression tests

Run from a Linux host without DNS access, an Android device or an Apple SDK:

```sh
sh tests/host/run-dns-tests.sh
```

The tests exercise the production helpers used by `kernel/bsd_net.cpp` and
`guest/dns/idroid-dns.c`, including native-order Android error frames,
fragmented socket reads, incomplete replies and list terminators, timeouts,
NO_DATA versus explicit NONAME/NXDOMAIN versus temporary failure, DNS packet
validation, stale output on resolver errors, and failed startup retries before
the first publication. No public DNS server is built in or contacted.

The Android EAI interface cannot expose a DNS RCODE it has already collapsed to
EAI_NODATA; the bridge reports only the distinction Android actually returns.
NODATA is a successful empty result, explicit NONAME is ENOENT, and other
resolver/transport failures remain errors. Once connected to dnsproxyd, an
error never triggers a plaintext UDP fallback. If dnsproxyd cannot be connected,
Android uses only the panel's `network-dns` list, withheld for Private DNS;
standard Linux hosts may additionally use `/etc/resolv.conf`.

For sanitizers, compile these same test sources with
`-fsanitize=address,undefined -fno-omit-frame-pointer` and run the resulting
binaries. Build outputs belong under `build/dns-host-tests`.

These are **not** a cross-build or a live guest/Private DNS test. The complete
daemon and `tests/guest/dnslookup.c` still require the Apple SDK and the existing
`scripts/build-dns.sh` / `scripts/build-guest.sh` build/signing path. On a booted
guest, dnslookup now always prints independent libc, kernel sysctl and local UDP
results, even if libc fails, before its final success/failure summary.
