// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** A real Android location sample, not an iOS location provider or a simulated GPS fix. */
final class LocationSnapshot {
    static final int SIZE = 80;
    static final int MAGIC = 0x434c4449; // 'IDLC', little-endian
    static final int VERSION = 1;
    static final int COARSE = 1;
    static final int GPS = 1, NETWORK = 2;
    static final long MAX_AGE_NS = 15_000_000_000L;
    private static final long MAX_UNIX_MS = 253402300799999L; // Before year 10000.

    final int provider;
    final boolean coarse;
    final long capturedElapsedNs, sampleElapsedNs, unixMs, expiresElapsedNs, bootCount;
    final double latitude, longitude, accuracyMeters;

    private LocationSnapshot(int provider, boolean coarse, long capturedElapsedNs,
            long sampleElapsedNs, long unixMs, double latitude, double longitude,
            double accuracyMeters, long expiresElapsedNs, long bootCount) {
        this.provider = provider;
        this.coarse = coarse;
        this.capturedElapsedNs = capturedElapsedNs;
        this.sampleElapsedNs = sampleElapsedNs;
        this.unixMs = unixMs;
        this.latitude = latitude;
        this.longitude = longitude;
        this.accuracyMeters = accuracyMeters;
        this.expiresElapsedNs = expiresElapsedNs;
        this.bootCount = bootCount;
    }

    /** No cached, future, mock, missing-accuracy or invalid-coordinate sample is published. */
    static LocationSnapshot create(int provider, boolean coarse, boolean mock,
            long nowElapsedNs, long sampleElapsedNs, long unixMs, double latitude,
            double longitude, double accuracyMeters, long bootCount) {
        if (mock || sampleElapsedNs <= 0 || sampleElapsedNs > Long.MAX_VALUE - MAX_AGE_NS)
            throw new IllegalArgumentException("Unusable Android location sample");
        LocationSnapshot s = new LocationSnapshot(provider, coarse, nowElapsedNs,
                sampleElapsedNs, unixMs, latitude, longitude, accuracyMeters,
                sampleElapsedNs + MAX_AGE_NS, bootCount);
        s.validate();
        if (!s.fresh(nowElapsedNs, bootCount))
            throw new IllegalArgumentException("Expired Android location sample");
        return s;
    }

    private void validate() {
        if ((provider != GPS && provider != NETWORK) || (coarse && provider == GPS)
                || sampleElapsedNs <= 0 || capturedElapsedNs < sampleElapsedNs
                || sampleElapsedNs > Long.MAX_VALUE - MAX_AGE_NS
                || expiresElapsedNs != sampleElapsedNs + MAX_AGE_NS
                || capturedElapsedNs >= expiresElapsedNs || bootCount < 0
                || unixMs <= 0 || unixMs > MAX_UNIX_MS
                || !Double.isFinite(latitude) || latitude < -90 || latitude > 90
                || !Double.isFinite(longitude) || longitude < -180 || longitude > 180
                || !Double.isFinite(accuracyMeters) || accuracyMeters < 0)
            throw new IllegalArgumentException("Invalid location snapshot");
    }

    /** Must use Android's elapsedRealtimeNanos clock and independently known boot count. */
    boolean fresh(long nowElapsedNs, long expectedBootCount) {
        return expectedBootCount == bootCount && nowElapsedNs >= capturedElapsedNs
                && nowElapsedNs < expiresElapsedNs;
    }

    byte[] bytes() {
        ByteBuffer b = ByteBuffer.allocate(SIZE).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(MAGIC).putShort((short) VERSION).putShort((short) SIZE);
        b.putInt(coarse ? COARSE : 0).putInt(provider);
        b.putLong(capturedElapsedNs).putLong(sampleElapsedNs).putLong(unixMs);
        b.putDouble(latitude).putDouble(longitude).putDouble(accuracyMeters);
        b.putLong(expiresElapsedNs).putLong(bootCount);
        return b.array();
    }

    /** Strict reader used by offline tests and future authenticated guest transport. */
    static LocationSnapshot decode(byte[] bytes, long nowElapsedNs, long expectedBootCount) {
        if (bytes == null || bytes.length != SIZE)
            throw new IllegalArgumentException("Wrong location snapshot size");
        ByteBuffer b = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt() != MAGIC || Short.toUnsignedInt(b.getShort()) != VERSION
                || Short.toUnsignedInt(b.getShort()) != SIZE)
            throw new IllegalArgumentException("Unknown location snapshot format");
        int flags = b.getInt();
        if ((flags & ~COARSE) != 0) throw new IllegalArgumentException("Unknown location flags");
        LocationSnapshot s = new LocationSnapshot(b.getInt(), (flags & COARSE) != 0,
                b.getLong(), b.getLong(), b.getLong(), b.getDouble(), b.getDouble(),
                b.getDouble(), b.getLong(), b.getLong());
        s.validate();
        if (!s.fresh(nowElapsedNs, expectedBootCount))
            throw new IllegalArgumentException("Expired or wrong-boot location snapshot");
        return s;
    }
}
