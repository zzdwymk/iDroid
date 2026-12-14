// SPDX-License-Identifier: GPL-3.0-or-later

// Package sepemu implements an opt-in, in-memory software security-chip model.
// It is not Apple's SEP, a hardware confidentiality boundary, or an Apple
// authentication implementation. OwnerID must come from a trusted local adapter,
// not a caller's unverified claim. No system passcode, keybag, or TCC is touched.
package sepemu

import (
	"crypto/rand"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"sync"
)

var (
	ErrOff                = errors.New("software SEP is powered off")
	ErrLocked             = errors.New("key class is locked")
	ErrTestUnlockDisabled = errors.New("test unlock is not explicitly authorized")
	ErrInvalidInput       = errors.New("invalid or oversized input")
	ErrInvalidHandle      = errors.New("unknown or stale key handle")
	ErrWrongOwner         = errors.New("key owner mismatch")
	ErrWrongClass         = errors.New("key class mismatch")
	ErrKeyType            = errors.New("key type mismatch")
	ErrCapacity           = errors.New("software SEP capacity exhausted")
	ErrEntropy            = errors.New("entropy acquisition failed")
	ErrTampered           = errors.New("invalid authenticated envelope")
	ErrStale              = errors.New("envelope belongs to another lifecycle")
	ErrInternal           = errors.New("standard cryptography operation failed")
)

// OwnerID is an adapter-assigned principal, not a user-authentication mechanism.
// Zero is invalid. A future adapter must derive it from the authenticated kernel
// connection/process, keep this library private, and enforce its own permissions.
type OwnerID uint64

// KeyClass controls access within this model only; these are not Apple keybag IDs.
type KeyClass uint8

const (
	WhenUnlocked     KeyClass = 1
	AfterFirstUnlock KeyClass = 2
	Always           KeyClass = 3
)

func (c KeyClass) valid() bool { return c >= WhenUnlocked && c <= Always }

// Handle is an opaque identifier, not key material or a bearer authorization.
// Possession is insufficient: every operation also checks OwnerID and KeyClass.
type Handle string

type keyKind uint8

const (
	kindAES256           keyKind = 1
	kindP256             keyKind = 2
	defaultMaxKeys               = 64
	defaultMaxDataBytes          = 64 * 1024
	absoluteMaxKeys              = 1024
	absoluteMaxDataBytes         = 1024 * 1024
	// Conservative aggregate GCM invocation ceiling per powered lifecycle.
	maxSealsPerLifecycle uint64 = 1 << 32
)

// Config does not start the model. Zero limits select bounded defaults.
// AllowTestUnlock is local, explicit test authorization for this instance;
// it must never be inferred from a guest passcode or biometric result.
type Config struct {
	MaxKeys         int
	MaxDataBytes    int
	AllowTestUnlock bool
}

type keyRecord struct {
	owner    OwnerID
	class    KeyClass
	kind     keyKind
	material []byte
}

// Model serializes all state and crypto operations. It contains secrets and must
// not be logged, marshaled, exposed to an untrusted process, or copied after use.
type Model struct {
	mu          sync.Mutex
	cfg         Config
	entropy     io.Reader // private; no production API can install weak randomness
	powered     bool
	locked      bool
	firstUnlock bool
	generation  uint64
	epoch       [16]byte
	root        [32]byte
	noncePrefix [4]byte
	seals       uint64
	keys        map[Handle]*keyRecord
}

// Format prevents accidental fmt logging of the root/private buffers, including
// %+v and %#v. Deliberate unsafe/reflection memory inspection is not prevented.
func (*Model) Format(state fmt.State, _ rune) {
	_, _ = io.WriteString(state, "sepemu.Model{SOFTWARE_SIMULATED; secrets redacted}")
}

// Info is deliberately non-secret and never claims Apple or hardware security.
type Info struct {
	Source               string `json:"source"`
	HardwareProtected    bool   `json:"hardwareProtected"`
	AppleUIDKey          bool   `json:"AppleUIDKey"`
	AppleAttestation     bool   `json:"AppleAttestation"`
	Powered              bool   `json:"powered"`
	Locked               bool   `json:"locked"`
	FirstUnlock          bool   `json:"firstUnlock"`
	TestUnlockAuthorized bool   `json:"testUnlockAuthorized"`
	Generation           uint64 `json:"generation"`
	KeyCount             int    `json:"keyCount"`
	MaxKeys              int    `json:"maxKeys"`
	MaxDataBytes         int    `json:"maxDataBytes"`
}

// New returns a powered-off model without acquiring entropy or accessing files.
func New(cfg Config) (*Model, error) {
	if cfg.MaxKeys == 0 {
		cfg.MaxKeys = defaultMaxKeys
	}
	if cfg.MaxDataBytes == 0 {
		cfg.MaxDataBytes = defaultMaxDataBytes
	}
	if cfg.MaxKeys < 1 || cfg.MaxKeys > absoluteMaxKeys || cfg.MaxDataBytes < 1 || cfg.MaxDataBytes > absoluteMaxDataBytes {
		return nil, ErrInvalidInput
	}
	return &Model{cfg: cfg, entropy: rand.Reader, locked: true, keys: make(map[Handle]*keyRecord)}, nil
}

func (m *Model) Info() Info {
	m.mu.Lock()
	defer m.mu.Unlock()
	return Info{Source: "SOFTWARE_SIMULATED", Powered: m.powered, Locked: m.locked,
		FirstUnlock: m.firstUnlock, TestUnlockAuthorized: m.cfg.AllowTestUnlock,
		Generation: m.generation, KeyCount: len(m.keys), MaxKeys: m.cfg.MaxKeys, MaxDataBytes: m.cfg.MaxDataBytes}
}

// PowerOn is explicit and idempotent while already powered. Every fresh power-on
// starts locked, with a new ephemeral root and no previously usable keys/blobs.
func (m *Model) PowerOn() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.powered {
		return nil
	}
	return m.startLocked()
}

// Reset invalidates every key handle and envelope, and returns to powered/locked.
// It does not power on an off model. Entropy failure leaves the model OFF with no
// surviving secrets; callers must explicitly PowerOn again after fixing entropy.
func (m *Model) Reset() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if !m.powered {
		return ErrOff
	}
	m.clearLocked()
	return m.startLocked()
}

// PowerOff is idempotent and performs best-effort zeroing of owned byte buffers.
// Go/OS/runtime copies are not guaranteed erased: this is not hardware protection.
func (m *Model) PowerOff() {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.clearLocked()
}

func (m *Model) Lock() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if !m.powered {
		return ErrOff
	}
	m.locked = true
	return nil
}

// UnlockForTesting only unlocks this model when its creator explicitly opted in.
// It does not authenticate a person, simulate biometric success, or change any
// host/guest system security state. It is unsuitable as a production passcode API.
func (m *Model) UnlockForTesting() error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if !m.powered {
		return ErrOff
	}
	if !m.cfg.AllowTestUnlock {
		return ErrTestUnlockDisabled
	}
	m.locked = false
	m.firstUnlock = true
	return nil
}

func (m *Model) startLocked() error {
	if m.generation == ^uint64(0) {
		return ErrCapacity
	}
	var seed [52]byte // independent wrapping key, epoch, and nonce prefix
	if err := m.random(seed[:]); err != nil {
		wipe(seed[:])
		return err
	}
	copy(m.root[:], seed[:32])
	copy(m.epoch[:], seed[32:48])
	copy(m.noncePrefix[:], seed[48:52])
	wipe(seed[:])
	m.generation++
	m.seals = 0
	m.powered = true
	m.locked = true
	m.firstUnlock = false
	return nil
}

func (m *Model) clearLocked() {
	for h, k := range m.keys {
		wipe(k.material)
		delete(m.keys, h)
	}
	wipe(m.root[:])
	wipe(m.epoch[:])
	wipe(m.noncePrefix[:])
	m.seals = 0
	m.powered = false
	m.locked = true
	m.firstUnlock = false
}

func wipe(b []byte) { clear(b) }

func (m *Model) random(b []byte) error {
	if _, err := io.ReadFull(m.entropy, b); err != nil {
		wipe(b)
		return ErrEntropy
	}
	return nil
}

func (m *Model) access(owner OwnerID, class KeyClass) error {
	if !m.powered {
		return ErrOff
	}
	if owner == 0 || !class.valid() {
		return ErrInvalidInput
	}
	if (class == WhenUnlocked && m.locked) || (class == AfterFirstUnlock && !m.firstUnlock) {
		return ErrLocked
	}
	return nil
}

func (m *Model) lookup(owner OwnerID, class KeyClass, handle Handle) (*keyRecord, error) {
	if err := m.access(owner, class); err != nil {
		return nil, err
	}
	if len(handle) != 64 {
		return nil, ErrInvalidHandle
	}
	k, ok := m.keys[handle]
	if !ok {
		return nil, ErrInvalidHandle
	}
	if k.owner != owner {
		return nil, ErrWrongOwner
	}
	if k.class != class {
		return nil, ErrWrongClass
	}
	return k, nil
}

func (m *Model) newHandle() (Handle, error) {
	if len(m.keys) >= m.cfg.MaxKeys {
		return "", ErrCapacity
	}
	// Generation prevents reuse across resets even if a test entropy source repeats.
	// The remaining 192 random bits make the identifier opaque/unpredictable.
	var raw [32]byte
	binary.BigEndian.PutUint64(raw[:8], m.generation)
	for attempt := 0; attempt < 8; attempt++ {
		if err := m.random(raw[8:]); err != nil {
			return "", err
		}
		h := Handle(hex.EncodeToString(raw[:]))
		if _, exists := m.keys[h]; !exists {
			return h, nil
		}
	}
	return "", ErrEntropy // bounded collision rejection, never overwrite a key
}

// DeleteKey never exports material; an old handle is rejected after deletion.
// Existing wrapped copies of that key remain usable within this lifecycle.
// Reset/PowerOff, not DeleteKey, revokes all existing envelopes.
func (m *Model) DeleteKey(owner OwnerID, class KeyClass, handle Handle) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	k, err := m.lookup(owner, class, handle)
	if err != nil {
		return err
	}
	wipe(k.material)
	delete(m.keys, handle)
	return nil
}
