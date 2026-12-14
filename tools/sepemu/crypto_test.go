// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/sha256"
	"errors"
	mathrand "math/rand/v2"
	"testing"
)

func TestAESGCMStandardInteroperabilityAndNonceUniqueness(t *testing.T) {
	m := testModel(t, Config{})
	h := mustAES(t, m, 1, Always)
	message := []byte("bounded user plaintext, not a key")
	aad := []byte("caller AAD")
	data, err := m.Encrypt(1, Always, h, message, aad)
	if err != nil {
		t.Fatal(err)
	}
	block, err := aes.NewCipher(m.keys[h].material)
	if err != nil {
		t.Fatal(err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		t.Fatal(err)
	}
	bound := append(append([]byte(nil), data[:headerBytes]...), aad...)
	plain, err := gcm.Open(nil, data[headerBytes:headerBytes+nonceBytes], data[headerBytes+nonceBytes:], bound)
	if err != nil || !bytes.Equal(plain, message) {
		t.Fatal("standard AES-256-GCM could not open envelope:", err)
	}
	wrap, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	rootBlock, err := aes.NewCipher(m.root[:])
	if err != nil {
		t.Fatal(err)
	}
	rootGCM, err := cipher.NewGCM(rootBlock)
	if err != nil {
		t.Fatal(err)
	}
	material, err := rootGCM.Open(nil, wrap[headerBytes:headerBytes+nonceBytes], wrap[headerBytes+nonceBytes:], wrap[:headerBytes])
	defer wipe(material)
	if err != nil || len(material) != 32 || !bytes.Equal(material, m.keys[h].material) {
		t.Fatal("wrapped key not standard AES-256-GCM:", err)
	}
	seen := map[string]bool{string(data[headerBytes : headerBytes+nonceBytes]): true, string(wrap[headerBytes : headerBytes+nonceBytes]): true}
	if len(seen) != 2 {
		t.Fatal("data and wrap reused nonce")
	}
	for i := 0; i < 100; i++ {
		blob, err := m.WrapKey(1, Always, h)
		if err != nil {
			t.Fatal(err)
		}
		nonce := string(blob[headerBytes : headerBytes+nonceBytes])
		if seen[nonce] {
			t.Fatal("nonce reuse")
		}
		seen[nonce] = true
	}
}

func TestWrapUnwrapAESAndP256(t *testing.T) {
	m := testModel(t, Config{})
	for _, kind := range []keyKind{kindAES256, kindP256} {
		var h Handle
		if kind == kindAES256 {
			h = mustAES(t, m, 42, Always)
		} else {
			h = mustP256(t, m, 42, Always)
		}
		blob, err := m.WrapKey(42, Always, h)
		if err != nil {
			t.Fatal(err)
		}
		if len(blob) != WrappedKeyBytes || string(blob[:4]) != "SSEK" {
			t.Fatal("unexpected wrap format")
		}
		r, err := m.UnwrapKey(42, Always, blob)
		if err != nil || r == "" || r == h {
			t.Fatal("unwrap must return new opaque handle:", err)
		}
		if m.keys[r].kind != kind || !bytes.Equal(m.keys[r].material, m.keys[h].material) {
			t.Fatal("restored key differs")
		}
		message := []byte("same-key roundtrip")
		if kind == kindAES256 {
			data, err := m.Encrypt(42, Always, h, message, nil)
			if err != nil {
				t.Fatal(err)
			}
			plain, err := m.Decrypt(42, Always, r, data, nil)
			if err != nil || !bytes.Equal(plain, message) {
				t.Fatal("restored AES key cannot decrypt:", err)
			}
		} else {
			pub, err := m.PublicKeyP256(42, Always, h)
			if err != nil {
				t.Fatal(err)
			}
			sig, err := m.SignP256(42, Always, r, message)
			if err != nil {
				t.Fatal(err)
			}
			ok, err := VerifyP256(pub, message, sig)
			if err != nil || !ok {
				t.Fatal("restored P256 key cannot sign:", err)
			}
		}
	}
}

func TestEveryWrapByteTamperAndMalformedInput(t *testing.T) {
	m := testModel(t, Config{AllowTestUnlock: true})
	h := mustAES(t, m, 17, WhenUnlocked)
	blob, err := m.WrapKey(17, WhenUnlocked, h)
	if err != nil {
		t.Fatal(err)
	}
	for offset := range blob {
		bad := append([]byte(nil), blob...)
		bad[offset] ^= 1
		r, err := m.UnwrapKey(17, WhenUnlocked, bad)
		if err == nil || r != "" {
			t.Fatalf("tampered wrap byte %d accepted", offset)
		}
	}
	for length := 0; length < len(blob); length++ {
		r, err := m.UnwrapKey(17, WhenUnlocked, blob[:length])
		if !errors.Is(err, ErrTampered) || r != "" {
			t.Fatalf("truncated wrap length %d accepted", length)
		}
	}
	_, err = m.UnwrapKey(17, WhenUnlocked, append(append([]byte(nil), blob...), 0))
	wantError(t, err, ErrTampered)
	_, err = m.UnwrapKey(18, WhenUnlocked, blob)
	wantError(t, err, ErrWrongOwner)
	_, err = m.UnwrapKey(17, Always, blob)
	wantError(t, err, ErrWrongClass)
	// Forging metadata to match a different caller still fails GCM authentication.
	bad := append([]byte(nil), blob...)
	bad[39] = 18
	_, err = m.UnwrapKey(18, WhenUnlocked, bad)
	wantError(t, err, ErrTampered)
	bad = append([]byte(nil), blob...)
	bad[6] = byte(Always)
	_, err = m.UnwrapKey(17, Always, bad)
	wantError(t, err, ErrTampered)
	bad = append([]byte(nil), blob...)
	bad[5] = byte(kindP256)
	_, err = m.UnwrapKey(17, WhenUnlocked, bad)
	wantError(t, err, ErrTampered)
	if m.Info().KeyCount != 1 {
		t.Fatal("tamper/malformed input allocated keys")
	}
}

func TestEveryDataByteTamperWrongKeyAADAndBounds(t *testing.T) {
	m := testModel(t, Config{MaxDataBytes: 32})
	h := mustAES(t, m, 1, Always)
	other := mustAES(t, m, 1, Always)
	message := bytes.Repeat([]byte{0x33}, 32)
	aad := bytes.Repeat([]byte{0x11}, 32)
	blob, err := m.Encrypt(1, Always, h, message, aad)
	if err != nil {
		t.Fatal(err)
	}
	for offset := range blob {
		bad := append([]byte(nil), blob...)
		bad[offset] ^= 1
		plain, err := m.Decrypt(1, Always, h, bad, aad)
		if err == nil || plain != nil {
			t.Fatalf("tampered data byte %d exposed plaintext", offset)
		}
	}
	for length := 0; length < len(blob); length++ {
		plain, err := m.Decrypt(1, Always, h, blob[:length], aad)
		if err == nil || plain != nil {
			t.Fatalf("truncated data length %d exposed plaintext", length)
		}
	}
	plain, err := m.Decrypt(1, Always, other, blob, aad)
	wantError(t, err, ErrTampered)
	if plain != nil {
		t.Fatal("wrong key exposed plaintext")
	}
	plain, err = m.Decrypt(1, Always, h, blob, []byte("wrong"))
	wantError(t, err, ErrTampered)
	if plain != nil {
		t.Fatal("wrong AAD exposed plaintext")
	}
	_, err = m.Encrypt(1, Always, h, make([]byte, 33), nil)
	wantError(t, err, ErrInvalidInput)
	_, err = m.Encrypt(1, Always, h, nil, make([]byte, 33))
	wantError(t, err, ErrInvalidInput)
	_, err = m.Decrypt(1, Always, h, blob, make([]byte, 33))
	wantError(t, err, ErrInvalidInput)
	_, err = m.Decrypt(1, Always, h, make([]byte, 33+envelopeOverhead), nil)
	wantError(t, err, ErrInvalidInput)
	empty, err := m.Encrypt(1, Always, h, nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	plain, err = m.Decrypt(1, Always, h, empty, nil)
	if err != nil || len(plain) != 0 {
		t.Fatal("empty user plaintext roundtrip failed:", err)
	}
	wrap, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	_, err = m.Decrypt(1, Always, h, wrap, nil)
	wantError(t, err, ErrTampered)
	_, err = m.UnwrapKey(1, Always, empty)
	wantError(t, err, ErrTampered)
}

func TestP256StandardVerificationAndBadSignatures(t *testing.T) {
	m := testModel(t, Config{MaxDataBytes: 32})
	h := mustP256(t, m, 1, Always)
	other := mustP256(t, m, 1, Always)
	pub, err := m.PublicKeyP256(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	if len(pub) != 65 || pub[0] != 4 {
		t.Fatal("not SEC1 uncompressed P256 public key")
	}
	message := []byte("P256 standard self-test")
	sig, err := m.SignP256(1, Always, h, message)
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ecdsa.ParseUncompressedPublicKey(elliptic.P256(), pub)
	if err != nil {
		t.Fatal(err)
	}
	digest := sha256.Sum256(message)
	if !ecdsa.VerifyASN1(parsed, digest[:], sig) {
		t.Fatal("standard ECDSA verification failed")
	}
	sig2, err := m.SignP256(1, Always, h, message)
	if err != nil || !bytes.Equal(sig, sig2) {
		t.Fatal("standard deterministic ECDSA changed signature:", err)
	}
	otherPub, err := m.PublicKeyP256(1, Always, other)
	if err != nil {
		t.Fatal(err)
	}
	ok, err := VerifyP256(otherPub, message, sig)
	if err != nil || ok {
		t.Fatal("wrong public key accepted")
	}
	ok, err = VerifyP256(pub, []byte("different"), sig)
	if err != nil || ok {
		t.Fatal("wrong message accepted")
	}
	for offset := range sig {
		bad := append([]byte(nil), sig...)
		bad[offset] ^= 1
		ok, _ := VerifyP256(pub, message, bad)
		if ok {
			t.Fatalf("tampered signature byte %d accepted", offset)
		}
	}
	for _, args := range []struct{ pub, message, signature []byte }{
		{nil, message, sig}, {make([]byte, 65), message, sig}, {pub, message, nil},
		{pub, message, make([]byte, 73)}, {pub, make([]byte, absoluteMaxDataBytes+1), sig},
	} {
		ok, err := VerifyP256(args.pub, args.message, args.signature)
		wantError(t, err, ErrInvalidInput)
		if ok {
			t.Fatal("invalid signature input accepted")
		}
	}
	_, err = m.SignP256(1, Always, h, make([]byte, 33))
	wantError(t, err, ErrInvalidInput)
	m.PowerOff()
	ok, err = VerifyP256(pub, message, sig)
	if err != nil || !ok {
		t.Fatal("public verification should remain stateless while model OFF")
	}
}

func FuzzUnwrapEnvelope(f *testing.F) {
	m := testModel(f, Config{MaxKeys: 4})
	// Test-only deterministic state makes authenticated seeds portable to fuzz workers.
	m.entropy = mathrand.NewChaCha8([32]byte{1})
	if err := m.Reset(); err != nil {
		f.Fatal(err)
	}
	h := mustAES(f, m, 1, Always)
	valid, err := m.WrapKey(1, Always, h)
	if err != nil {
		f.Fatal(err)
	}
	f.Add(valid)
	f.Add([]byte{})
	f.Add([]byte("IDKW"))
	f.Add(make([]byte, WrappedKeyBytes))
	f.Fuzz(func(t *testing.T, blob []byte) {
		r, err := m.UnwrapKey(1, Always, blob)
		if err != nil {
			if r != "" {
				t.Fatal("failed unwrap returned handle")
			}
			return
		}
		if r == "" {
			t.Fatal("successful unwrap returned empty handle")
		}
		if err := m.DeleteKey(1, Always, r); err != nil {
			t.Fatal(err)
		}
		if m.Info().KeyCount != 1 {
			t.Fatal("fuzz operation leaked key capacity")
		}
	})
}

func FuzzDecryptEnvelope(f *testing.F) {
	m := testModel(f, Config{MaxDataBytes: 1024})
	// Test-only deterministic state makes authenticated seeds portable to fuzz workers.
	m.entropy = mathrand.NewChaCha8([32]byte{1})
	if err := m.Reset(); err != nil {
		f.Fatal(err)
	}
	h := mustAES(f, m, 1, Always)
	valid, err := m.Encrypt(1, Always, h, []byte("fuzz data"), nil)
	if err != nil {
		f.Fatal(err)
	}
	f.Add(valid, []byte{})
	f.Add([]byte{}, []byte{})
	f.Add([]byte("IDKW"), []byte("AAD"))
	f.Fuzz(func(t *testing.T, blob, aad []byte) {
		plain, err := m.Decrypt(1, Always, h, blob, aad)
		if err != nil && plain != nil {
			t.Fatal("authentication failure exposed plaintext")
		}
		if err == nil && !bytes.Equal(plain, []byte("fuzz data")) {
			t.Fatal("unexpected authenticated plaintext")
		}
	})
}
