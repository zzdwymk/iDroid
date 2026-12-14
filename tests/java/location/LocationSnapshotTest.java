// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.Arrays;

/** Offline synthetic fixtures only. Never a source of coordinates for the production bridge. */
public final class LocationSnapshotTest {
    private static final long NOW = 20_000_000_000L;
    private static final long SAMPLE = 19_000_000_000L;
    private static final long UNIX = 1_700_000_000_000L;
    private static int assertions;

    private static void check(boolean condition, String message) {
        ++assertions;
        if (!condition) throw new AssertionError(message);
    }

    private static void reject(Runnable action, String message) {
        ++assertions;
        try { action.run(); }
        catch (IllegalArgumentException expected) { return; }
        throw new AssertionError("Accepted " + message);
    }

    private static LocationSnapshot fixture() {
        return LocationSnapshot.create(LocationSnapshot.NETWORK, true, false, NOW, SAMPLE,
                UNIX, 12.5, -45.25, 1000, 7);
    }

    private static byte[] change(int offset, long value) {
        byte[] bytes = fixture().bytes();
        ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).putLong(offset, value);
        return bytes;
    }

    private static void bad(byte[] bytes, String message) {
        reject(() -> LocationSnapshot.decode(bytes, NOW, 7), message);
    }

    public static void main(String[] args) throws Exception {
        LocationSnapshot s = fixture();
        byte[] bytes = s.bytes();
        check(bytes.length == 80, "fixed length");
        check(Arrays.equals(Arrays.copyOf(bytes, 4), new byte[]{'I', 'D', 'L', 'C'}), "wire magic");
        check((bytes[4] & 255) == 1 && (bytes[6] & 255) == 80, "version and length");
        LocationSnapshot decoded = LocationSnapshot.decode(bytes, NOW, 7);
        check(decoded.latitude == 12.5 && decoded.longitude == -45.25, "coordinates round-trip");
        check(decoded.coarse && decoded.provider == LocationSnapshot.NETWORK, "coarse provenance preserved");
        check(decoded.accuracyMeters == 1000 && decoded.unixMs == UNIX, "accuracy and wall timestamp");
        check(decoded.sampleElapsedNs == SAMPLE && decoded.capturedElapsedNs == NOW, "separate sample/capture times");
        check(decoded.expiresElapsedNs == SAMPLE + LocationSnapshot.MAX_AGE_NS, "TTL starts at sample, not receipt");
        check(s.fresh(SAMPLE + LocationSnapshot.MAX_AGE_NS - 1, 7), "last fresh nanosecond");
        check(!s.fresh(SAMPLE + LocationSnapshot.MAX_AGE_NS, 7), "exact TTL expires");
        check(!s.fresh(NOW - 1, 7), "future capture rejected");
        check(!s.fresh(NOW, 8), "boot count mismatch");
        reject(() -> LocationSnapshot.decode(bytes, NOW, 8), "reboot replay");
        reject(() -> LocationSnapshot.decode(bytes, NOW - 1, 7), "future capture replay");
        reject(() -> LocationSnapshot.decode(bytes, SAMPLE + LocationSnapshot.MAX_AGE_NS, 7), "expired replay");
        bad(null, "null");
        bad(Arrays.copyOf(bytes, 79), "truncation");
        bad(Arrays.copyOf(bytes, 81), "extra data");
        byte[] wrongMagic = bytes.clone(); wrongMagic[0] = 'X'; bad(wrongMagic, "magic");
        byte[] wrongVersion = bytes.clone(); wrongVersion[4] = 2; bad(wrongVersion, "version");
        byte[] wrongLength = bytes.clone(); wrongLength[6] = 79; bad(wrongLength, "declared length");
        byte[] flags = bytes.clone(); flags[8] = 2; bad(flags, "unknown flags/mock bit");
        byte[] provider = bytes.clone(); provider[12] = 3; bad(provider, "provider");
        provider = bytes.clone(); provider[12] = 1; bad(provider, "coarse GPS");
        bad(change(16, SAMPLE - 1), "capture before sample");
        bad(change(16, -1), "negative capture");
        bad(change(24, 0), "missing elapsed timestamp");
        bad(change(24, Long.MAX_VALUE), "sample time overflow");
        bad(change(32, 0), "missing wall timestamp");
        bad(change(32, Long.MAX_VALUE), "unsupported wall timestamp");
        bad(change(40, Double.doubleToRawLongBits(Double.NaN)), "NaN latitude");
        bad(change(40, Double.doubleToRawLongBits(90.0001)), "latitude range");
        bad(change(48, Double.doubleToRawLongBits(Double.NEGATIVE_INFINITY)), "infinite longitude");
        bad(change(48, Double.doubleToRawLongBits(-180.0001)), "longitude range");
        bad(change(56, Double.doubleToRawLongBits(-1)), "negative accuracy");
        bad(change(56, Double.doubleToRawLongBits(Double.POSITIVE_INFINITY)), "infinite accuracy");
        bad(change(64, s.expiresElapsedNs + 1), "extended TTL");
        bad(change(72, -1), "missing boot count");
        reject(() -> LocationSnapshot.create(1, false, true, NOW, SAMPLE, UNIX, 0, 0, 1, 7), "mock sample");
        reject(() -> LocationSnapshot.create(1, false, false, NOW, NOW + 1, UNIX, 0, 0, 1, 7), "future sample");
        reject(() -> LocationSnapshot.create(1, false, false, NOW, NOW - LocationSnapshot.MAX_AGE_NS,
                UNIX, 0, 0, 1, 7), "cached stale sample");
        reject(() -> LocationSnapshot.create(1, false, false, Long.MAX_VALUE, Long.MAX_VALUE - 1,
                UNIX, 0, 0, 1, 7), "overflow TTL");
        LocationSnapshot edge = LocationSnapshot.create(1, false, false, NOW, NOW, UNIX, -90, 180, 0, 0);
        check(edge.fresh(NOW, 0), "coordinate endpoints and zero accuracy retained");
        if (args.length == 1) Files.write(Paths.get(args[0]), bytes); // Cross-language test fixture.
        System.out.println("LocationSnapshotTest: " + assertions + " assertions passed");
    }
}
