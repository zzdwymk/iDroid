// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"encoding/hex"
	"errors"
	"sync"
	"testing"
)

func decodeHex(t testing.TB, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestRFC3394KnownAnswerVectors(t *testing.T) {
	// Public NIST AES-WRAP test vectors reproduced as numeric test data from
	// RFC 3394 sections 4.1 through 4.6, not firmware keys/vendor credentials.
	// https://www.rfc-editor.org/rfc/rfc3394.html#section-4
	for _, tc := range []struct{ name, kek, data, wrapped string }{
		{"4.1_AES128_128", "000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"},
		{"4.2_AES192_128", "000102030405060708090a0b0c0d0e0f1011121314151617", "00112233445566778899aabbccddeeff", "96778b25ae6ca435f92b5b97c050aed2468ab8a17ad84e5d"},
		{"4.3_AES256_128", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff", "64e8c3f9ce0f5ba263e9777905818a2a93c8191e7d6e8ae7"},
		{"4.4_AES192_192", "000102030405060708090a0b0c0d0e0f1011121314151617", "00112233445566778899aabbccddeeff0001020304050607", "031d33264e15d33268f24ec260743edce1c6c7ddee725a936ba814915c6762d2"},
		{"4.5_AES256_192", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff0001020304050607", "a8f9bc1612c68b3ff6e6f4fbe30e71e4769c8b80a32cb8958cd5d17d6b254da1"},
		{"4.6_AES256_256", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff000102030405060708090a0b0c0d0e0f", "28c9f404c4b810f4cbccb35cfb87f8263f5786e2d80ed326cbc7f0e71a99f43bfb988b9b7a02dd21"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			kek, data, expected := decodeHex(t, tc.kek), decodeHex(t, tc.data), decodeHex(t, tc.wrapped)
			wrapped, err := rfc3394Wrap(kek, data)
			if err != nil || !bytes.Equal(wrapped, expected) {
				t.Fatal("RFC3394 known-answer wrap mismatch:", err)
			}
			plain, err := rfc3394Unwrap(kek, expected)
			if err != nil || !bytes.Equal(plain, data) {
				t.Fatal("RFC3394 known-answer unwrap mismatch:", err)
			}
		})
	}
}

func TestRFC3394ContextIsolationTamperAndLifecycle(t *testing.T) {
	m := testModel(t, Config{AllowTestUnlock: true})
	data := bytes.Repeat([]byte{0x53}, 32)
	original := append([]byte(nil), data...)
	wrapped, err := m.WrapDataRFC3394(11, Always, 7, data)
	if err != nil || len(wrapped) != 40 || !bytes.Equal(data, original) {
		t.Fatal("32->40 wrap failed or modified caller data:", err)
	}
	plain, err := m.UnwrapDataRFC3394(11, Always, 7, wrapped)
	if err != nil || !bytes.Equal(plain, data) {
		t.Fatal("RFC3394 roundtrip failed:", err)
	}
	for _, tc := range []struct {
		owner  OwnerID
		class  KeyClass
		domain WrappingDomain
	}{{12, Always, 7}, {11, WhenUnlocked, 7}, {11, Always, 6}} {
		plain, err = m.UnwrapDataRFC3394(tc.owner, tc.class, tc.domain, wrapped)
		wantError(t, err, ErrTampered)
		if plain != nil {
			t.Fatal("wrong context returned caller data")
		}
	}
	for offset := range wrapped {
		bad := append([]byte(nil), wrapped...)
		bad[offset] ^= 1
		plain, err = m.UnwrapDataRFC3394(11, Always, 7, bad)
		wantError(t, err, ErrTampered)
		if plain != nil {
			t.Fatalf("tampered RFC3394 byte %d returned data", offset)
		}
	}
	same, err := m.WrapDataRFC3394(11, Always, 7, data)
	if err != nil || !bytes.Equal(same, wrapped) {
		t.Fatal("RFC3394 must be deterministic within context")
	}
	if err := m.Lock(); err != nil {
		t.Fatal(err)
	}
	_, err = m.WrapDataRFC3394(11, WhenUnlocked, 7, data)
	wantError(t, err, ErrLocked)
	_, err = m.UnwrapDataRFC3394(11, WhenUnlocked, 7, wrapped)
	wantError(t, err, ErrLocked)
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	plain, err = m.UnwrapDataRFC3394(11, Always, 7, wrapped)
	wantError(t, err, ErrTampered)
	if plain != nil {
		t.Fatal("reset accepted old RFC3394 ciphertext")
	}
	m.PowerOff()
	_, err = m.WrapDataRFC3394(11, Always, 7, data)
	wantError(t, err, ErrOff)
	_, err = m.UnwrapDataRFC3394(11, Always, 7, wrapped)
	wantError(t, err, ErrOff)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	_, err = m.UnwrapDataRFC3394(11, Always, 7, wrapped)
	wantError(t, err, ErrTampered)
	other := testModel(t, Config{})
	_, err = other.UnwrapDataRFC3394(11, Always, 7, wrapped)
	wantError(t, err, ErrTampered)
	if m.Info().KeyCount != 0 {
		t.Fatal("RFC3394 should not allocate opaque-key records")
	}
}

func TestRFC3394UnsupportedBoundsAndInvalidContexts(t *testing.T) {
	m := testModel(t, Config{MaxDataBytes: 64})
	for _, length := range []int{0, 1, 8, 15, 17, 23, 31, 63} {
		_, err := m.WrapDataRFC3394(1, Always, 7, make([]byte, length))
		wantError(t, err, ErrUnsupported)
	}
	for _, length := range []int{0, 8, 16, 23, 25, 31, 39, 71} {
		_, err := m.UnwrapDataRFC3394(1, Always, 7, make([]byte, length))
		wantError(t, err, ErrUnsupported)
	}
	for _, length := range []int{16, 24, 32, 64} {
		data := make([]byte, length)
		wrapped, err := m.WrapDataRFC3394(1, Always, 7, data)
		if err != nil {
			t.Fatal(err)
		}
		plain, err := m.UnwrapDataRFC3394(1, Always, 7, wrapped)
		if err != nil || !bytes.Equal(plain, data) {
			t.Fatal("supported length failed:", err)
		}
	}
	_, err := m.WrapDataRFC3394(1, Always, 7, make([]byte, 72))
	wantError(t, err, ErrInvalidInput)
	_, err = m.UnwrapDataRFC3394(1, Always, 7, make([]byte, 80))
	wantError(t, err, ErrInvalidInput)
	for _, tc := range []struct {
		owner  OwnerID
		class  KeyClass
		domain WrappingDomain
	}{{0, Always, 7}, {1, 0, 7}, {1, Always, 0}} {
		_, err = m.WrapDataRFC3394(tc.owner, tc.class, tc.domain, make([]byte, 32))
		wantError(t, err, ErrInvalidInput)
		_, err = m.UnwrapDataRFC3394(tc.owner, tc.class, tc.domain, make([]byte, 40))
		wantError(t, err, ErrInvalidInput)
	}
	_, err = rfc3394Wrap(nil, make([]byte, 16))
	wantError(t, err, ErrInternal)
	_, err = rfc3394Unwrap(nil, make([]byte, 24))
	wantError(t, err, ErrInternal)
	_, err = rfc3394Wrap(make([]byte, 32), nil)
	wantError(t, err, ErrUnsupported)
	_, err = rfc3394Unwrap(make([]byte, 32), nil)
	wantError(t, err, ErrUnsupported)
}

func TestRFC3394ConcurrentReset(t *testing.T) {
	m := testModel(t, Config{})
	var wg sync.WaitGroup
	for worker := 0; worker < 8; worker++ {
		wg.Add(1)
		go func(owner OwnerID) {
			defer wg.Done()
			for i := 0; i < 100; i++ {
				data := make([]byte, 32)
				wrapped, err := m.WrapDataRFC3394(owner, Always, 7, data)
				if err != nil {
					t.Error(err)
					return
				}
				plain, err := m.UnwrapDataRFC3394(owner, Always, 7, wrapped)
				if err != nil && !errors.Is(err, ErrTampered) {
					t.Error(err)
					return
				}
				if err != nil && plain != nil {
					t.Error("concurrent reset exposed unauthenticated data")
				}
				if err == nil && !bytes.Equal(plain, data) {
					t.Error("concurrent RFC3394 data mismatch")
				}
			}
		}(OwnerID(worker + 1))
	}
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 100; i++ {
			if err := m.Reset(); err != nil {
				t.Error(err)
			}
		}
	}()
	wg.Wait()
}
