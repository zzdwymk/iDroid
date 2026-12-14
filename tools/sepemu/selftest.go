// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"errors"
)

// Check contains only a fixed test name and boolean; no key, blob, public key,
// signature, user data, or handle is ever included in the CLI report.
type Check struct {
	Name   string `json:"name"`
	Passed bool   `json:"passed"`
}

type SelfTestReport struct {
	SchemaVersion int     `json:"schemaVersion"`
	Operation     string  `json:"operation"`
	Passed        bool    `json:"passed"`
	Info          Info    `json:"info"`
	Checks        []Check `json:"checks"`
}

// SelfTest is a bounded, local opt-in exercise. It creates a fresh model,
// explicitly authorizes test unlock, and powers off before returning. It does
// not access a device, system keybag, credential, file, network, or radio.
func SelfTest() (report SelfTestReport) {
	report.SchemaVersion = 1
	report.Operation = "selftest"
	report.Passed = true
	report.Checks = make([]Check, 0, 33)
	add := func(name string, passed bool) bool {
		report.Checks = append(report.Checks, Check{Name: name, Passed: passed})
		report.Passed = report.Passed && passed
		return passed
	}
	m, err := New(Config{MaxKeys: 8, MaxDataBytes: 1024, AllowTestUnlock: true})
	if !add("construct", err == nil) {
		return
	}
	defer func() { m.PowerOff(); report.Info = m.Info() }()
	const owner OwnerID = 1 // only this local test's principal, never guest identity
	const class = WhenUnlocked
	_, err = m.GenerateAES256(owner, class)
	add("default_off", errors.Is(err, ErrOff) && !m.Info().Powered)
	if !add("power_on_locked", m.PowerOn() == nil && m.Info().Locked) {
		return
	}
	_, err = m.GenerateAES256(owner, class)
	add("locked_reject", errors.Is(err, ErrLocked))
	if !add("explicit_test_unlock", m.UnlockForTesting() == nil) {
		return
	}
	h, err := m.GenerateAES256(owner, class)
	if !add("generate_aes256", err == nil && h != "") {
		return
	}
	message := []byte("iDroid software SEP self-test data")
	aad := []byte("local-selftest/v1")
	ciphertext, err := m.Encrypt(owner, class, h, message, aad)
	if !add("encrypt_aes256_gcm", err == nil) {
		return
	}
	plaintext, err := m.Decrypt(owner, class, h, ciphertext, aad)
	add("decrypt_roundtrip", err == nil && bytes.Equal(plaintext, message))
	wrap, err := m.WrapKey(owner, class, h)
	if !add("wrap_aes256_gcm", err == nil && len(wrap) == WrappedKeyBytes) {
		return
	}
	restored, err := m.UnwrapKey(owner, class, wrap)
	if !add("unwrap_opaque_handle", err == nil && restored != h && restored != "") {
		return
	}
	plaintext, err = m.Decrypt(owner, class, restored, ciphertext, aad)
	add("restored_key_roundtrip", err == nil && bytes.Equal(plaintext, message))
	tampered := append([]byte(nil), wrap...)
	tampered[len(tampered)-1] ^= 1
	badHandle, err := m.UnwrapKey(owner, class, tampered)
	add("tamper_reject", errors.Is(err, ErrTampered) && badHandle == "")
	_, err = m.UnwrapKey(owner+1, class, wrap)
	add("wrong_owner_reject", errors.Is(err, ErrWrongOwner))
	_, err = m.UnwrapKey(owner, Always, wrap)
	add("wrong_class_reject", errors.Is(err, ErrWrongClass))
	plaintext, err = m.Decrypt(owner, class, h, ciphertext, []byte("wrong AAD"))
	add("wrong_aad_reject", errors.Is(err, ErrTampered) && plaintext == nil)
	kwData := bytes.Repeat([]byte{0x5a}, 32)
	kwWrapped, err := m.WrapDataRFC3394(owner, class, 7, kwData)
	if !add("rfc3394_32_to_40", err == nil && len(kwWrapped) == 40) {
		return
	}
	kwPlain, err := m.UnwrapDataRFC3394(owner, class, 7, kwWrapped)
	add("rfc3394_roundtrip", err == nil && bytes.Equal(kwPlain, kwData))
	kwPlain, err = m.UnwrapDataRFC3394(owner, class, 6, kwWrapped)
	add("rfc3394_wrong_domain_reject", errors.Is(err, ErrTampered) && kwPlain == nil)
	kwPlain, err = m.UnwrapDataRFC3394(owner+1, class, 7, kwWrapped)
	add("rfc3394_wrong_owner_reject", errors.Is(err, ErrTampered) && kwPlain == nil)
	kwBad := append([]byte(nil), kwWrapped...)
	kwBad[len(kwBad)-1] ^= 1
	kwPlain, err = m.UnwrapDataRFC3394(owner, class, 7, kwBad)
	add("rfc3394_tamper_reject", errors.Is(err, ErrTampered) && kwPlain == nil)
	signing, err := m.GenerateP256(owner, class)
	if !add("generate_p256", err == nil) {
		return
	}
	pub, err := m.PublicKeyP256(owner, class, signing)
	if !add("p256_public_only", err == nil && len(pub) == 65) {
		return
	}
	sig, err := m.SignP256(owner, class, signing, message)
	if !add("p256_sign", err == nil) {
		return
	}
	verified, err := VerifyP256(pub, message, sig)
	add("p256_verify", err == nil && verified)
	verified, err = VerifyP256(pub, []byte("different message"), sig)
	add("p256_wrong_message_reject", err == nil && !verified)
	if !add("lock", m.Lock() == nil) {
		return
	}
	_, err = m.SignP256(owner, class, signing, message)
	add("locked_sign_reject", errors.Is(err, ErrLocked))
	if !add("reset_locked", m.Reset() == nil && m.Info().Locked && m.Info().KeyCount == 0) {
		return
	}
	if !add("reset_explicit_test_unlock", m.UnlockForTesting() == nil) {
		return
	}
	_, err = m.WrapKey(owner, class, h)
	add("reset_stale_handle_reject", errors.Is(err, ErrInvalidHandle))
	_, err = m.UnwrapKey(owner, class, wrap)
	add("reset_stale_blob_reject", errors.Is(err, ErrStale))
	kwPlain, err = m.UnwrapDataRFC3394(owner, class, 7, kwWrapped)
	add("rfc3394_reset_reject", errors.Is(err, ErrTampered) && kwPlain == nil)
	m.PowerOff()
	_, err = m.UnwrapKey(owner, class, wrap)
	add("off_reject", errors.Is(err, ErrOff))
	return
}
