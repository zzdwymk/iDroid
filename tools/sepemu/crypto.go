// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"crypto"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
)

// Envelope v1 is an iDroid-only format, never an Apple/IDKW keybag format.
// Header: magic(4), version(1), kind(1), class(1), reserved(1), generation(8),
// random epoch(16), owner(8). Then GCM nonce(12), ciphertext, GCM tag(16).
// Header is authenticated AAD; every field and caller-supplied AAD is bound.
const (
	headerBytes      = 40
	nonceBytes       = 12
	tagBytes         = 16
	envelopeOverhead = headerBytes + nonceBytes + tagBytes
	WrappedKeyBytes  = envelopeOverhead + 32
)

// GenerateAES256 creates key material locally and returns only its opaque handle.
func (m *Model) GenerateAES256(owner OwnerID, class KeyClass) (Handle, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if err := m.access(owner, class); err != nil {
		return "", err
	}
	h, err := m.newHandle()
	if err != nil {
		return "", err
	}
	material := make([]byte, 32)
	if err := m.random(material); err != nil {
		return "", err
	}
	m.keys[h] = &keyRecord{owner: owner, class: class, kind: kindAES256, material: material}
	return h, nil
}

// GenerateP256 uses the standard library's local P-256 key generator. There is
// no certificate, Apple attestation, device UID, or vendor signature attached.
func (m *Model) GenerateP256(owner OwnerID, class KeyClass) (Handle, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if err := m.access(owner, class); err != nil {
		return "", err
	}
	h, err := m.newHandle()
	if err != nil {
		return "", err
	}
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return "", ErrEntropy
	}
	material, err := priv.Bytes()
	if err != nil {
		return "", ErrInternal
	}
	m.keys[h] = &keyRecord{owner: owner, class: class, kind: kindP256, material: material}
	return h, nil
}

// WrapKey exports only an AES-256-GCM ciphertext of the internal key material.
// It can be restored only into this powered lifecycle with the same owner/class.
func (m *Model) WrapKey(owner OwnerID, class KeyClass, handle Handle) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return nil, err
	}
	return m.seal("SSEK", k.kind, owner, class, m.root[:], k.material, nil)
}

// UnwrapKey authenticates before allocating a handle or exposing any material.
// A restored key gets a new handle; no raw key/private scalar is returned.
func (m *Model) UnwrapKey(owner OwnerID, class KeyClass, blob []byte) (Handle, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if err := m.access(owner, class); err != nil {
		return "", err
	}
	if len(blob) != WrappedKeyBytes {
		return "", ErrTampered
	}
	kind, err := m.checkHeader("SSEK", owner, class, blob)
	if err != nil {
		return "", err
	}
	material, err := m.open(m.root[:], blob, nil)
	if err != nil {
		return "", err
	}
	defer func() {
		if material != nil {
			wipe(material)
		}
	}()
	if len(material) != 32 {
		return "", ErrTampered
	}
	if kind == kindP256 {
		if _, err := ecdsa.ParseRawPrivateKey(elliptic.P256(), material); err != nil {
			return "", ErrTampered
		}
	}
	h, err := m.newHandle()
	if err != nil {
		return "", err
	}
	m.keys[h] = &keyRecord{owner: owner, class: class, kind: kind, material: material}
	material = nil // ownership transferred to the model, not the caller
	return h, nil
}

// Encrypt uses an internally generated AES-256 key and authenticated envelope.
// Plaintext and caller AAD must each fit MaxDataBytes. No file is written.
func (m *Model) Encrypt(owner OwnerID, class KeyClass, handle Handle, plaintext, aad []byte) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return nil, err
	}
	if k.kind != kindAES256 {
		return nil, ErrKeyType
	}
	if len(plaintext) > m.cfg.MaxDataBytes || len(aad) > m.cfg.MaxDataBytes {
		return nil, ErrInvalidInput
	}
	return m.seal("SSED", kindAES256, owner, class, k.material, plaintext, aad)
}

// Decrypt returns user data, never AES key material. Authentication failure
// always returns nil plaintext. Ciphertexts are owner/class/lifecycle bound.
func (m *Model) Decrypt(owner OwnerID, class KeyClass, handle Handle, blob, aad []byte) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return nil, err
	}
	if k.kind != kindAES256 {
		return nil, ErrKeyType
	}
	if len(aad) > m.cfg.MaxDataBytes || len(blob) > m.cfg.MaxDataBytes+envelopeOverhead {
		return nil, ErrInvalidInput
	}
	kind, err := m.checkHeader("SSED", owner, class, blob)
	if err != nil {
		return nil, err
	}
	if kind != kindAES256 {
		return nil, ErrTampered
	}
	return m.open(k.material, blob, aad)
}

func (m *Model) seal(magic string, kind keyKind, owner OwnerID, class KeyClass, key, plaintext, aad []byte) ([]byte, error) {
	if m.seals >= maxSealsPerLifecycle {
		return nil, ErrCapacity
	}
	aead, err := makeGCM(key)
	if err != nil {
		return nil, err
	}
	header := make([]byte, headerBytes)
	copy(header[:4], magic)
	header[4] = 1
	header[5] = byte(kind)
	header[6] = byte(class)
	binary.BigEndian.PutUint64(header[8:16], m.generation)
	copy(header[16:32], m.epoch[:])
	binary.BigEndian.PutUint64(header[32:40], uint64(owner))
	m.seals++ // never reuse a nonce, even if an operation is later abandoned
	var nonce [nonceBytes]byte
	copy(nonce[:4], m.noncePrefix[:])
	binary.BigEndian.PutUint64(nonce[4:], m.seals)
	boundAAD := bindAAD(header, aad)
	out := make([]byte, 0, envelopeOverhead+len(plaintext))
	out = append(out, header...)
	out = append(out, nonce[:]...)
	return aead.Seal(out, nonce[:], plaintext, boundAAD), nil
}

func (m *Model) checkHeader(magic string, owner OwnerID, class KeyClass, blob []byte) (keyKind, error) {
	if len(blob) < envelopeOverhead || string(blob[:4]) != magic || blob[4] != 1 || blob[7] != 0 {
		return 0, ErrTampered
	}
	kind := keyKind(blob[5])
	if kind != kindAES256 && kind != kindP256 {
		return 0, ErrTampered
	}
	if !KeyClass(blob[6]).valid() {
		return 0, ErrTampered
	}
	if binary.BigEndian.Uint64(blob[8:16]) != m.generation || subtle.ConstantTimeCompare(blob[16:32], m.epoch[:]) != 1 {
		return 0, ErrStale
	}
	if OwnerID(binary.BigEndian.Uint64(blob[32:40])) != owner {
		return 0, ErrWrongOwner
	}
	if KeyClass(blob[6]) != class {
		return 0, ErrWrongClass
	}
	return kind, nil
}

func (m *Model) open(key, blob, aad []byte) ([]byte, error) {
	aead, err := makeGCM(key)
	if err != nil {
		return nil, err
	}
	plaintext, err := aead.Open(nil, blob[headerBytes:headerBytes+nonceBytes], blob[headerBytes+nonceBytes:], bindAAD(blob[:headerBytes], aad))
	if err != nil {
		return nil, ErrTampered
	}
	return plaintext, nil
}

func makeGCM(key []byte) (cipher.AEAD, error) {
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, ErrInternal
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		return nil, ErrInternal
	}
	return aead, nil
}

func bindAAD(header, aad []byte) []byte {
	// The fixed-size header prevents ambiguity when concatenating caller AAD.
	out := make([]byte, 0, len(header)+len(aad))
	out = append(out, header...)
	return append(out, aad...)
}

// PublicKeyP256 returns only the standard SEC1 uncompressed public key (65 bytes).
func (m *Model) PublicKeyP256(owner OwnerID, class KeyClass, handle Handle) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return nil, err
	}
	if k.kind != kindP256 {
		return nil, ErrKeyType
	}
	priv, err := ecdsa.ParseRawPrivateKey(elliptic.P256(), k.material)
	if err != nil {
		return nil, ErrInternal
	}
	return priv.PublicKey.Bytes()
}

// SignP256 hashes the bounded message with SHA-256, then uses Go's standard
// deterministic RFC 6979 ECDSA implementation. It returns an ASN.1 DER signature,
// not a vendor attestation or biometric/authentication success assertion.
func (m *Model) SignP256(owner OwnerID, class KeyClass, handle Handle, message []byte) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return nil, err
	}
	if k.kind != kindP256 {
		return nil, ErrKeyType
	}
	if len(message) > m.cfg.MaxDataBytes {
		return nil, ErrInvalidInput
	}
	priv, err := ecdsa.ParseRawPrivateKey(elliptic.P256(), k.material)
	if err != nil {
		return nil, ErrInternal
	}
	digest := sha256.Sum256(message)
	sig, err := priv.Sign(nil, digest[:], crypto.SHA256)
	if err != nil {
		return nil, ErrInternal
	}
	return sig, nil
}

// VerifyP256 verifies a public signature only. It confers no identity, certificate,
// permission, or Apple authentication. It is stateless and usable while OFF.
func VerifyP256(publicKey, message, signature []byte) (bool, error) {
	if len(publicKey) != 65 || len(message) > absoluteMaxDataBytes || len(signature) == 0 || len(signature) > 72 {
		return false, ErrInvalidInput
	}
	pub, err := ecdsa.ParseUncompressedPublicKey(elliptic.P256(), publicKey)
	if err != nil {
		return false, ErrInvalidInput
	}
	digest := sha256.Sum256(message)
	return ecdsa.VerifyASN1(pub, digest[:], signature), nil
}
