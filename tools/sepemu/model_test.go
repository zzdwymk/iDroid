// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"crypto/rand"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strings"
	"sync"
	"testing"
)

func testModel(t testing.TB, cfg Config) *Model {
	t.Helper()
	m, err := New(cfg)
	if err != nil {
		t.Fatal("construct:", err)
	}
	if err := m.PowerOn(); err != nil {
		t.Fatal("power on:", err)
	}
	t.Cleanup(m.PowerOff)
	if cfg.AllowTestUnlock {
		if err := m.UnlockForTesting(); err != nil {
			t.Fatal("test unlock:", err)
		}
	}
	return m
}

func mustAES(t testing.TB, m *Model, owner OwnerID, class KeyClass) Handle {
	t.Helper()
	h, err := m.GenerateAES256(owner, class)
	if err != nil || h == "" {
		t.Fatal("generate AES:", err)
	}
	return h
}

func mustP256(t testing.TB, m *Model, owner OwnerID, class KeyClass) Handle {
	t.Helper()
	h, err := m.GenerateP256(owner, class)
	if err != nil || h == "" {
		t.Fatal("generate P256:", err)
	}
	return h
}

func wantError(t testing.TB, got, want error) {
	t.Helper()
	if !errors.Is(got, want) {
		t.Fatalf("error = %v; want %v", got, want)
	}
}

func TestDefaultOffAndExplicitUnlock(t *testing.T) {
	m, err := New(Config{})
	if err != nil {
		t.Fatal(err)
	}
	i := m.Info()
	if i.Powered || !i.Locked || i.FirstUnlock || i.TestUnlockAuthorized || i.Generation != 0 || i.KeyCount != 0 {
		t.Fatal("default state is not OFF/locked")
	}
	if i.Source != "SOFTWARE_SIMULATED" || i.HardwareProtected || i.AppleUIDKey || i.AppleAttestation {
		t.Fatal("misleading security claim")
	}
	_, err = m.GenerateAES256(1, Always)
	wantError(t, err, ErrOff)
	_, err = m.GenerateP256(1, Always)
	wantError(t, err, ErrOff)
	_, err = m.WrapKey(1, Always, "")
	wantError(t, err, ErrOff)
	_, err = m.UnwrapKey(1, Always, nil)
	wantError(t, err, ErrOff)
	_, err = m.Encrypt(1, Always, "", nil, nil)
	wantError(t, err, ErrOff)
	_, err = m.Decrypt(1, Always, "", nil, nil)
	wantError(t, err, ErrOff)
	_, err = m.PublicKeyP256(1, Always, "")
	wantError(t, err, ErrOff)
	_, err = m.SignP256(1, Always, "", nil)
	wantError(t, err, ErrOff)
	wantError(t, m.DeleteKey(1, Always, ""), ErrOff)
	wantError(t, m.Reset(), ErrOff)
	wantError(t, m.Lock(), ErrOff)
	wantError(t, m.UnlockForTesting(), ErrOff)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	wantError(t, m.UnlockForTesting(), ErrTestUnlockDisabled)
	if !m.Info().Locked || m.Info().FirstUnlock {
		t.Fatal("unauthorized test unlock altered state")
	}
	_, err = m.GenerateAES256(1, WhenUnlocked)
	wantError(t, err, ErrLocked)
	_, err = m.GenerateAES256(1, AfterFirstUnlock)
	wantError(t, err, ErrLocked)
	mustAES(t, m, 1, Always)
	generation := m.Info().Generation
	if err := m.PowerOn(); err != nil || m.Info().Generation != generation || m.Info().KeyCount != 1 {
		t.Fatal("PowerOn must be idempotent")
	}
	m.PowerOff()
	m.PowerOff()
	if m.Info().Powered || m.Info().KeyCount != 0 {
		t.Fatal("power off did not clear state")
	}
}

func TestClassLifecycle(t *testing.T) {
	m, err := New(Config{AllowTestUnlock: true})
	if err != nil {
		t.Fatal(err)
	}
	defer m.PowerOff()
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	always := mustAES(t, m, 1, Always)
	_, err = m.GenerateAES256(1, AfterFirstUnlock)
	wantError(t, err, ErrLocked)
	if err := m.UnlockForTesting(); err != nil {
		t.Fatal(err)
	}
	unlocked := mustAES(t, m, 1, WhenUnlocked)
	after := mustAES(t, m, 1, AfterFirstUnlock)
	if err := m.Lock(); err != nil {
		t.Fatal(err)
	}
	if !m.Info().FirstUnlock || !m.Info().Locked {
		t.Fatal("lock forgot first-unlock state")
	}
	_, err = m.WrapKey(1, WhenUnlocked, unlocked)
	wantError(t, err, ErrLocked)
	_, err = m.WrapKey(1, AfterFirstUnlock, after)
	if err != nil {
		t.Fatal(err)
	}
	_, err = m.WrapKey(1, Always, always)
	if err != nil {
		t.Fatal(err)
	}
	_, err = m.GenerateAES256(1, WhenUnlocked)
	wantError(t, err, ErrLocked)
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	if m.Info().FirstUnlock || !m.Info().Locked {
		t.Fatal("reset did not restore lock classes")
	}
	_, err = m.GenerateAES256(1, AfterFirstUnlock)
	wantError(t, err, ErrLocked)
	_, err = m.GenerateAES256(1, WhenUnlocked)
	wantError(t, err, ErrLocked)
}

func TestOwnerClassAndTypeIsolation(t *testing.T) {
	m := testModel(t, Config{AllowTestUnlock: true})
	a := mustAES(t, m, 7, WhenUnlocked)
	p := mustP256(t, m, 7, WhenUnlocked)
	for _, tc := range []struct {
		name  string
		owner OwnerID
		class KeyClass
		want  error
	}{
		{"owner", 8, WhenUnlocked, ErrWrongOwner},
		{"class", 7, Always, ErrWrongClass},
		{"owner_zero", 0, WhenUnlocked, ErrInvalidInput},
		{"class_zero", 7, 0, ErrInvalidInput},
		{"class_unknown", 7, 255, ErrInvalidInput},
	} {
		t.Run(tc.name, func(t *testing.T) {
			_, err := m.WrapKey(tc.owner, tc.class, a)
			wantError(t, err, tc.want)
			_, err = m.Encrypt(tc.owner, tc.class, a, nil, nil)
			wantError(t, err, tc.want)
			_, err = m.Decrypt(tc.owner, tc.class, a, nil, nil)
			wantError(t, err, tc.want)
			_, err = m.PublicKeyP256(tc.owner, tc.class, p)
			wantError(t, err, tc.want)
			_, err = m.SignP256(tc.owner, tc.class, p, nil)
			wantError(t, err, tc.want)
			wantError(t, m.DeleteKey(tc.owner, tc.class, a), tc.want)
		})
	}
	_, err := m.GenerateAES256(0, Always)
	wantError(t, err, ErrInvalidInput)
	_, err = m.GenerateP256(7, 99)
	wantError(t, err, ErrInvalidInput)
	_, err = m.WrapKey(7, WhenUnlocked, Handle(strings.Repeat("a", 64)))
	wantError(t, err, ErrInvalidHandle)
	_, err = m.WrapKey(7, WhenUnlocked, "short")
	wantError(t, err, ErrInvalidHandle)
	_, err = m.Encrypt(7, WhenUnlocked, p, nil, nil)
	wantError(t, err, ErrKeyType)
	_, err = m.Decrypt(7, WhenUnlocked, p, nil, nil)
	wantError(t, err, ErrKeyType)
	_, err = m.SignP256(7, WhenUnlocked, a, nil)
	wantError(t, err, ErrKeyType)
	_, err = m.PublicKeyP256(7, WhenUnlocked, a)
	wantError(t, err, ErrKeyType)
	if m.Info().KeyCount != 2 {
		t.Fatal("rejection changed key count")
	}
}

func TestCapacityAndDelete(t *testing.T) {
	m := testModel(t, Config{MaxKeys: 2})
	h := mustAES(t, m, 1, Always)
	mustP256(t, m, 1, Always)
	blob, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	_, err = m.GenerateAES256(1, Always)
	wantError(t, err, ErrCapacity)
	_, err = m.GenerateP256(1, Always)
	wantError(t, err, ErrCapacity)
	restored, err := m.UnwrapKey(1, Always, blob)
	wantError(t, err, ErrCapacity)
	if restored != "" || m.Info().KeyCount != 2 {
		t.Fatal("capacity rejection allocated key")
	}
	oldMaterial := m.keys[h].material
	if err := m.DeleteKey(1, Always, h); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(oldMaterial, make([]byte, len(oldMaterial))) {
		t.Fatal("owned byte buffer not wiped")
	}
	wantError(t, m.DeleteKey(1, Always, h), ErrInvalidHandle)
	restored, err = m.UnwrapKey(1, Always, blob)
	if err != nil || restored == "" {
		t.Fatal("delete should free capacity; wrapped copy still valid:", err)
	}
	if m.Info().KeyCount != 2 {
		t.Fatal("wrong key count after restore")
	}
}

func TestResetOffAndCrossInstance(t *testing.T) {
	m := testModel(t, Config{})
	h := mustAES(t, m, 1, Always)
	wrap, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	data, err := m.Encrypt(1, Always, h, []byte("data"), nil)
	if err != nil {
		t.Fatal(err)
	}
	oldRoot := m.root
	oldMaterial := m.keys[h].material
	before := m.Info().Generation
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	if m.Info().Generation != before+1 || m.Info().KeyCount != 0 || !m.Info().Locked {
		t.Fatal("wrong reset state")
	}
	if bytes.Equal(m.root[:], oldRoot[:]) {
		t.Fatal("reset did not replace root")
	}
	if !bytes.Equal(oldMaterial, make([]byte, len(oldMaterial))) {
		t.Fatal("reset did not wipe owned material")
	}
	_, err = m.WrapKey(1, Always, h)
	wantError(t, err, ErrInvalidHandle)
	_, err = m.UnwrapKey(1, Always, wrap)
	wantError(t, err, ErrStale)
	newKey := mustAES(t, m, 1, Always)
	plain, err := m.Decrypt(1, Always, newKey, data, nil)
	wantError(t, err, ErrStale)
	if plain != nil {
		t.Fatal("stale ciphertext exposed plaintext")
	}
	m.PowerOff()
	if m.root != [32]byte{} || m.epoch != [16]byte{} || m.noncePrefix != [4]byte{} {
		t.Fatal("power off retained owned root buffers")
	}
	_, err = m.UnwrapKey(1, Always, wrap)
	wantError(t, err, ErrOff)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	_, err = m.UnwrapKey(1, Always, wrap)
	wantError(t, err, ErrStale)
	_, err = m.WrapKey(1, Always, newKey)
	wantError(t, err, ErrInvalidHandle)
	other := testModel(t, Config{})
	_, err = other.UnwrapKey(1, Always, wrap)
	wantError(t, err, ErrStale)
}

type failingReader struct{}

func (failingReader) Read([]byte) (int, error) { return 0, io.ErrUnexpectedEOF }

func TestEntropyFailuresFailClosed(t *testing.T) {
	m, err := New(Config{})
	if err != nil {
		t.Fatal(err)
	}
	m.entropy = failingReader{}
	wantError(t, m.PowerOn(), ErrEntropy)
	if m.Info().Powered || m.Info().KeyCount != 0 || m.root != [32]byte{} || m.Info().Generation != 0 {
		t.Fatal("failed boot altered state")
	}
	m.entropy = rand.Reader
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	h := mustAES(t, m, 1, Always)
	blob, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	m.entropy = failingReader{}
	_, err = m.GenerateAES256(1, Always)
	wantError(t, err, ErrEntropy)
	_, err = m.GenerateP256(1, Always)
	wantError(t, err, ErrEntropy)
	_, err = m.UnwrapKey(1, Always, blob)
	wantError(t, err, ErrEntropy)
	if m.Info().KeyCount != 1 {
		t.Fatal("entropy failure allocated a handle")
	}
	oldMaterial := m.keys[h].material
	wantError(t, m.Reset(), ErrEntropy)
	if m.Info().Powered || m.Info().KeyCount != 0 || m.root != [32]byte{} || !bytes.Equal(oldMaterial, make([]byte, 32)) {
		t.Fatal("failed reset must destroy old state and leave OFF")
	}
	m.entropy = rand.Reader
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	_, err = m.UnwrapKey(1, Always, blob)
	wantError(t, err, ErrStale)
	m.PowerOff()
	// Failure after the handle's 24 random bytes, during AES material acquisition.
	m.entropy = rand.Reader
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	m.entropy = bytes.NewReader(make([]byte, 24+16))
	_, err = m.GenerateAES256(1, Always)
	wantError(t, err, ErrEntropy)
	if m.Info().KeyCount != 0 {
		t.Fatal("partial entropy failure committed a key")
	}
	m.PowerOff()
}

func TestCollisionAndRepeatedEntropyReset(t *testing.T) {
	m, err := New(Config{})
	if err != nil {
		t.Fatal(err)
	}
	defer m.PowerOff()
	seed := bytes.Repeat([]byte{0x42}, 2048)
	m.entropy = bytes.NewReader(seed)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	h := mustAES(t, m, 1, Always)
	blob, err := m.WrapKey(1, Always, h)
	if err != nil {
		t.Fatal(err)
	}
	_, err = m.GenerateAES256(1, Always)
	wantError(t, err, ErrEntropy)
	if m.Info().KeyCount != 1 {
		t.Fatal("collision replaced original key")
	}
	m.entropy = bytes.NewReader(seed)
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	next := mustAES(t, m, 1, Always)
	if h == next {
		t.Fatal("repeated test entropy reused handle across reset")
	}
	_, err = m.UnwrapKey(1, Always, blob)
	wantError(t, err, ErrStale)
	_, err = m.WrapKey(1, Always, h)
	wantError(t, err, ErrInvalidHandle)
}

func TestConfigBounds(t *testing.T) {
	for _, cfg := range []Config{{MaxKeys: -1}, {MaxKeys: absoluteMaxKeys + 1}, {MaxDataBytes: -1}, {MaxDataBytes: absoluteMaxDataBytes + 1}} {
		m, err := New(cfg)
		wantError(t, err, ErrInvalidInput)
		if m != nil {
			t.Fatal("invalid configuration returned model")
		}
	}
	m, err := New(Config{MaxKeys: absoluteMaxKeys, MaxDataBytes: absoluteMaxDataBytes})
	if err != nil || m.Info().MaxKeys != absoluteMaxKeys {
		t.Fatal("valid maximum rejected:", err)
	}
}

func TestGCMAndGenerationCeilings(t *testing.T) {
	m := testModel(t, Config{})
	h := mustAES(t, m, 1, Always)
	m.seals = maxSealsPerLifecycle - 1
	if _, err := m.WrapKey(1, Always, h); err != nil {
		t.Fatal("last permitted seal:", err)
	}
	_, err := m.WrapKey(1, Always, h)
	wantError(t, err, ErrCapacity)
	_, err = m.Encrypt(1, Always, h, nil, nil)
	wantError(t, err, ErrCapacity)
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	mustAES(t, m, 1, Always)
	m.generation = ^uint64(0)
	wantError(t, m.Reset(), ErrCapacity)
	if m.Info().Powered || m.Info().KeyCount != 0 {
		t.Fatal("generation exhaustion must fail closed")
	}
}

func TestNoSecretFormattingOrJSON(t *testing.T) {
	m := testModel(t, Config{})
	mustAES(t, m, 1, Always)
	mustP256(t, m, 1, Always)
	for _, format := range []string{"%v", "%+v", "%#v", "%s", "%x"} {
		got := fmt.Sprintf(format, m)
		if got != "sepemu.Model{SOFTWARE_SIMULATED; secrets redacted}" {
			t.Fatal("model formatting not redacted")
		}
	}
	b, err := json.Marshal(m)
	if err != nil || string(b) != "{}" {
		t.Fatal("model JSON must not expose secret state")
	}
	b, err = json.Marshal(m.Info())
	if err != nil || !bytes.Contains(b, []byte(`"hardwareProtected":false`)) || !bytes.Contains(b, []byte(`"AppleAttestation":false`)) {
		t.Fatal("invalid nonsecret Info JSON")
	}
}

func TestConcurrentLifecycleAndOperations(t *testing.T) {
	m := testModel(t, Config{MaxKeys: 64, AllowTestUnlock: true})
	allowed := func(err error) bool {
		return err == nil || errors.Is(err, ErrOff) || errors.Is(err, ErrInvalidHandle) || errors.Is(err, ErrStale) || errors.Is(err, ErrCapacity)
	}
	var wg sync.WaitGroup
	for worker := 0; worker < 12; worker++ {
		wg.Add(1)
		go func(owner OwnerID) {
			defer wg.Done()
			for iteration := 0; iteration < 100; iteration++ {
				h, err := m.GenerateAES256(owner, Always)
				if !allowed(err) {
					t.Error("unexpected concurrent generate error:", err)
					return
				}
				if err != nil {
					continue
				}
				blob, err := m.WrapKey(owner, Always, h)
				if !allowed(err) {
					t.Error("unexpected concurrent wrap error:", err)
					return
				}
				if err == nil {
					r, err := m.UnwrapKey(owner, Always, blob)
					if !allowed(err) {
						t.Error("unexpected concurrent unwrap error:", err)
						return
					}
					if err == nil && !allowed(m.DeleteKey(owner, Always, r)) {
						t.Error("unexpected concurrent restore delete error")
					}
				}
				data, err := m.Encrypt(owner, Always, h, []byte("bounded concurrency test"), nil)
				if !allowed(err) {
					t.Error("unexpected concurrent encrypt error:", err)
					return
				}
				if err == nil {
					_, err = m.Decrypt(owner, Always, h, data, nil)
					if !allowed(err) {
						t.Error("unexpected concurrent decrypt error:", err)
						return
					}
				}
				if !allowed(m.DeleteKey(owner, Always, h)) {
					t.Error("unexpected concurrent delete error")
				}
				if m.Info().KeyCount > 64 {
					t.Error("concurrent capacity exceeded")
				}
			}
		}(OwnerID(worker + 1))
	}
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 100; i++ {
			if err := m.Reset(); !allowed(err) {
				t.Error("concurrent reset:", err)
			}
			m.PowerOff()
			if err := m.PowerOn(); err != nil {
				t.Error("concurrent power on:", err)
			}
			if err := m.Lock(); err != nil {
				t.Error("concurrent lock:", err)
			}
			if err := m.UnlockForTesting(); err != nil {
				t.Error("concurrent unlock:", err)
			}
		}
	}()
	wg.Wait()
	m.PowerOff()
	if m.Info().Powered || m.Info().KeyCount != 0 {
		t.Fatal("concurrent final power off failed")
	}
}

func TestSelfTestReport(t *testing.T) {
	r := SelfTest()
	if !r.Passed || r.SchemaVersion != 1 || r.Operation != "selftest" || len(r.Checks) != 33 {
		t.Fatal("selftest report failed")
	}
	for _, c := range r.Checks {
		if !c.Passed {
			t.Error("failed check:", c.Name)
		}
	}
	if r.Info.Powered || r.Info.KeyCount != 0 || r.Info.Source != "SOFTWARE_SIMULATED" {
		t.Fatal("selftest did not shut down")
	}
}
