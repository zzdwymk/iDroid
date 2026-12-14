// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	mathrand "math/rand/v2"
	"testing"
)

func TestRFC3394HKDFDomainSeparationAndRepeatedEntropyReset(t *testing.T) {
	m, err := New(Config{})
	if err != nil {
		t.Fatal(err)
	}
	defer m.PowerOff()
	seed := bytes.Repeat([]byte{0x71}, 52)
	m.entropy = bytes.NewReader(seed)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	base, err := m.domainKEK(1, Always, 7)
	if err != nil {
		t.Fatal(err)
	}
	defer wipe(base)
	for _, tc := range []struct {
		owner  OwnerID
		class  KeyClass
		domain WrappingDomain
	}{{2, Always, 7}, {1, WhenUnlocked, 7}, {1, Always, 6}} {
		other, err := m.domainKEK(tc.owner, tc.class, tc.domain)
		if err != nil || bytes.Equal(base, other) {
			t.Fatal("standard HKDF context separation failed")
		}
		wipe(other)
	}
	data := make([]byte, 32)
	old, err := m.WrapDataRFC3394(1, Always, 7, data)
	if err != nil {
		t.Fatal(err)
	}
	m.entropy = bytes.NewReader(seed) // testing only: repeat root/epoch on reset
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	newKEK, err := m.domainKEK(1, Always, 7)
	if err != nil || bytes.Equal(base, newKEK) {
		t.Fatal("generation failed to separate repeated test entropy")
	}
	wipe(newKEK)
	plain, err := m.UnwrapDataRFC3394(1, Always, 7, old)
	wantError(t, err, ErrTampered)
	if plain != nil {
		t.Fatal("reset returned data from old RFC3394 ciphertext")
	}
}

func FuzzRFC3394Envelope(f *testing.F) {
	m := testModel(f, Config{MaxDataBytes: 64})
	// Test-only reproducibility across fuzz workers; production has no weak-reader API.
	m.entropy = mathrand.NewChaCha8([32]byte{2})
	if err := m.Reset(); err != nil {
		f.Fatal(err)
	}
	message := bytes.Repeat([]byte{0x51}, 32)
	valid, err := m.WrapDataRFC3394(1, Always, 7, message)
	if err != nil {
		f.Fatal(err)
	}
	f.Add(valid, uint64(1), uint32(7))
	f.Add([]byte{}, uint64(1), uint32(7))
	f.Add(make([]byte, 40), uint64(2), uint32(6))
	f.Fuzz(func(t *testing.T, wrapped []byte, owner uint64, domain uint32) {
		plain, err := m.UnwrapDataRFC3394(OwnerID(owner), Always, WrappingDomain(domain), wrapped)
		if err != nil && plain != nil {
			t.Fatal("failed RFC3394 integrity check returned caller data")
		}
		if err == nil && !bytes.Equal(plain, message) {
			t.Fatal("unexpected authenticated RFC3394 data")
		}
	})
}
