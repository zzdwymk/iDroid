// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"crypto/aes"
	"crypto/hkdf"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
)

// ErrUnsupported distinguishes unsupported RFC 3394 lengths from tampering.
// RFC 5649 padding and undocumented Apple wrapping formats are not implemented.
var ErrUnsupported = errors.New("unsupported key-wrap length or operation")

// WrappingDomain is a nonzero adapter-defined context ID, not an Apple key class
// interpretation. A trusted future adapter can bind distinct known wire class
// IDs (such as 7 versus 6) without guessing their lock-policy semantics.
type WrappingDomain uint32

// WrapDataRFC3394 wraps caller-provided data with standard AES-256-KW (RFC 3394).
// It does not export a model-generated key. Data must be >=16 bytes and a multiple
// of 8; output is exactly len(data)+8 (32 -> 40). There is no Apple/IDKW envelope.
// The internal KEK is separated by owner, model access class, domain and lifecycle
// using standard HKDF-SHA256. This deterministic format reveals data equality
// within a context and has RFC 3394's 64-bit integrity check, not a GCM tag.
func (m *Model) WrapDataRFC3394(owner OwnerID, class KeyClass, domain WrappingDomain, data []byte) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if err := m.access(owner, class); err != nil {
		return nil, err
	}
	if domain == 0 {
		return nil, ErrInvalidInput
	}
	if len(data) > m.cfg.MaxDataBytes {
		return nil, ErrInvalidInput
	}
	if len(data) < 16 || len(data)%8 != 0 {
		return nil, ErrUnsupported
	}
	kek, err := m.domainKEK(owner, class, domain)
	if err != nil {
		return nil, err
	}
	defer wipe(kek)
	return rfc3394Wrap(kek, data)
}

// UnwrapDataRFC3394 returns only the originally caller-provided data after the
// constant-time RFC 3394 integrity check. It never returns a model-generated key
// or KEK. Wrong owner/class/domain and reset/off/reboot reject old ciphertext;
// the headerless RFC format reports integrity failures as ErrTampered, not Stale.
func (m *Model) UnwrapDataRFC3394(owner OwnerID, class KeyClass, domain WrappingDomain, wrapped []byte) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if err := m.access(owner, class); err != nil {
		return nil, err
	}
	if domain == 0 {
		return nil, ErrInvalidInput
	}
	if len(wrapped) > m.cfg.MaxDataBytes+8 {
		return nil, ErrInvalidInput
	}
	if len(wrapped) < 24 || len(wrapped)%8 != 0 {
		return nil, ErrUnsupported
	}
	kek, err := m.domainKEK(owner, class, domain)
	if err != nil {
		return nil, err
	}
	defer wipe(kek)
	return rfc3394Unwrap(kek, wrapped)
}

func (m *Model) domainKEK(owner OwnerID, class KeyClass, domain WrappingDomain) ([]byte, error) {
	var context [21]byte
	binary.BigEndian.PutUint64(context[:8], uint64(owner))
	context[8] = byte(class)
	binary.BigEndian.PutUint32(context[9:13], uint32(domain))
	binary.BigEndian.PutUint64(context[13:21], m.generation)
	info := "iDroid/software-sep/rfc3394/v1\x00" + string(context[:])
	kek, err := hkdf.Key(sha256.New, m.root[:], m.epoch[:], info, 32)
	if err != nil {
		return nil, ErrInternal
	}
	return kek, nil
}

// Clean-room implementation of RFC 3394 sections 2.2.1/2.2.2/2.2.3.1,
// https://www.rfc-editor.org/rfc/rfc3394.html, using Go's standard AES primitive.
// No alternative IV, padding, vendor credential or proprietary format is used.
const kwIV uint64 = 0xa6a6a6a6a6a6a6a6

func rfc3394Wrap(kek, data []byte) ([]byte, error) {
	if len(data) < 16 || len(data)%8 != 0 {
		return nil, ErrUnsupported
	}
	block, err := aes.NewCipher(kek)
	if err != nil {
		return nil, ErrInternal
	}
	n := len(data) / 8
	r := append([]byte(nil), data...)
	defer wipe(r)
	a := kwIV
	var b [16]byte
	defer wipe(b[:])
	for j := 0; j < 6; j++ {
		for i := 0; i < n; i++ {
			binary.BigEndian.PutUint64(b[:8], a)
			copy(b[8:], r[i*8:(i+1)*8])
			block.Encrypt(b[:], b[:])
			a = binary.BigEndian.Uint64(b[:8]) ^ uint64(n*j+i+1)
			copy(r[i*8:(i+1)*8], b[8:])
		}
	}
	out := make([]byte, len(data)+8)
	binary.BigEndian.PutUint64(out[:8], a)
	copy(out[8:], r)
	return out, nil
}

func rfc3394Unwrap(kek, wrapped []byte) ([]byte, error) {
	if len(wrapped) < 24 || len(wrapped)%8 != 0 {
		return nil, ErrUnsupported
	}
	block, err := aes.NewCipher(kek)
	if err != nil {
		return nil, ErrInternal
	}
	n := len(wrapped)/8 - 1
	r := append([]byte(nil), wrapped[8:]...)
	a := binary.BigEndian.Uint64(wrapped[:8])
	var b [16]byte
	defer wipe(b[:])
	for j := 5; j >= 0; j-- {
		for i := n - 1; i >= 0; i-- {
			binary.BigEndian.PutUint64(b[:8], a^uint64(n*j+i+1))
			copy(b[8:], r[i*8:(i+1)*8])
			block.Decrypt(b[:], b[:])
			a = binary.BigEndian.Uint64(b[:8])
			copy(r[i*8:(i+1)*8], b[8:])
		}
	}
	var check, expected [8]byte
	binary.BigEndian.PutUint64(check[:], a)
	binary.BigEndian.PutUint64(expected[:], kwIV)
	if subtle.ConstantTimeCompare(check[:], expected[:]) != 1 {
		wipe(r)
		return nil, ErrTampered
	}
	return r, nil
}
