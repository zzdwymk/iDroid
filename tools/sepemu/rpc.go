// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"encoding/binary"
	"errors"
	"io"
)

// ISSP is an iDroid-only private-parent channel, not a public authenticated
// service or a hardware security boundary. Owner is trusted broker metadata:
// never forward a guest-supplied owner or expose this stream to guests.
const (
	RPCMagic         = "ISSP"
	RPCVersion       = 1
	RPCHeaderBytes   = 48
	RPCMaxFrameBytes = 1024
	RPCMaxDataBytes  = 256
	RPCMaxKeys       = 64
	RPCMaxMessages   = 65536
)

type RPCOperation uint16

const (
	RPCInfo RPCOperation = iota + 1
	RPCBoot
	RPCOff
	RPCLock
	RPCTestUnlock
	RPCReset
	RPCWrapData
	RPCUnwrapData
	RPCGenerateP256
	RPCSignP256
	RPCPublicKeyP256
	RPCDeleteKey
	RPCVerifyOwnedP256
)

type RPCStatus uint32

const (
	RPCOK RPCStatus = iota
	RPCBadFrame
	RPCUnsupported
	RPCInvalidInput
	RPCPoweredOff
	RPCLocked
	RPCTestUnlockDisabled
	RPCInvalidHandle
	RPCWrongOwner
	RPCWrongClass
	RPCKeyType
	RPCCapacity
	RPCEntropy
	RPCTampered
	RPCStale
	RPCInternal
)

var ErrRPCFrame = errors.New("invalid private SEP frame")

// RPCFrame uses LE integers; Handle is an opaque 64-character lowercase hex
// identifier, never key material. Data can contain caller data/public outputs.
// Do not log frames. Errors have no handle or data payload.
type RPCFrame struct {
	Operation RPCOperation
	RequestID uint64
	Owner     OwnerID
	Class     uint32
	Domain    uint32
	Status    RPCStatus
	Handle    Handle
	Data      []byte
}

// ReadRPCFrame reads exactly one bounded frame, including partial stream reads.
// EOF at a frame boundary is clean; a partial header/body is unexpected EOF.
// A malformed header is terminal: callers must not attempt resynchronization.
func ReadRPCFrame(r io.Reader) (RPCFrame, error) {
	var h [RPCHeaderBytes]byte
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return RPCFrame{}, err
	}
	f := RPCFrame{Operation: RPCOperation(binary.LittleEndian.Uint16(h[6:8])),
		RequestID: binary.LittleEndian.Uint64(h[8:16]), Owner: OwnerID(binary.LittleEndian.Uint64(h[16:24])),
		Class: binary.LittleEndian.Uint32(h[24:28]), Domain: binary.LittleEndian.Uint32(h[28:32]),
		Status: RPCStatus(binary.LittleEndian.Uint32(h[36:40]))}
	nh, nd := int(binary.LittleEndian.Uint16(h[32:34])), int(binary.LittleEndian.Uint16(h[34:36]))
	if string(h[:4]) != RPCMagic || binary.LittleEndian.Uint16(h[4:6]) != RPCVersion ||
		binary.LittleEndian.Uint64(h[40:48]) != 0 || RPCHeaderBytes+nh+nd > RPCMaxFrameBytes || nh > 64 {
		return RPCFrame{}, ErrRPCFrame
	}
	var body [RPCMaxFrameBytes - RPCHeaderBytes]byte
	defer clear(body[:])
	if _, err := io.ReadFull(r, body[:nh+nd]); err != nil {
		if err == io.EOF {
			err = io.ErrUnexpectedEOF
		}
		return RPCFrame{}, err
	}
	f.Handle = Handle(string(body[:nh]))
	f.Data = append([]byte(nil), body[nh:nh+nd]...)
	clear(body[:])
	return f, nil
}

// WriteRPCFrame performs strict full writes; zero-progress or invalid writer
// results fail rather than loop or report an untransmitted operation as success.
func WriteRPCFrame(w io.Writer, f RPCFrame) error {
	if len(f.Handle) > 64 || RPCHeaderBytes+len(f.Handle)+len(f.Data) > RPCMaxFrameBytes ||
		(f.Status != RPCOK && (len(f.Handle) != 0 || len(f.Data) != 0)) {
		return ErrRPCFrame
	}
	var b [RPCMaxFrameBytes]byte
	defer clear(b[:])
	copy(b[:4], RPCMagic)
	binary.LittleEndian.PutUint16(b[4:6], RPCVersion)
	binary.LittleEndian.PutUint16(b[6:8], uint16(f.Operation))
	binary.LittleEndian.PutUint64(b[8:16], f.RequestID)
	binary.LittleEndian.PutUint64(b[16:24], uint64(f.Owner))
	binary.LittleEndian.PutUint32(b[24:28], f.Class)
	binary.LittleEndian.PutUint32(b[28:32], f.Domain)
	binary.LittleEndian.PutUint16(b[32:34], uint16(len(f.Handle)))
	binary.LittleEndian.PutUint16(b[34:36], uint16(len(f.Data)))
	binary.LittleEndian.PutUint32(b[36:40], uint32(f.Status))
	copy(b[RPCHeaderBytes:], f.Handle)
	copy(b[RPCHeaderBytes+len(f.Handle):], f.Data)
	remaining := b[:RPCHeaderBytes+len(f.Handle)+len(f.Data)]
	for len(remaining) != 0 {
		n, err := w.Write(remaining)
		if n < 0 || n > len(remaining) {
			return io.ErrShortWrite
		}
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		remaining = remaining[n:]
	}
	return nil
}

func rpcStatus(err error) RPCStatus {
	if err == nil {
		return RPCOK
	}
	for _, pair := range []struct {
		err    error
		status RPCStatus
	}{
		{ErrUnsupported, RPCUnsupported}, {ErrInvalidInput, RPCInvalidInput},
		{ErrOff, RPCPoweredOff}, {ErrLocked, RPCLocked}, {ErrTestUnlockDisabled, RPCTestUnlockDisabled},
		{ErrInvalidHandle, RPCInvalidHandle}, {ErrWrongOwner, RPCWrongOwner}, {ErrWrongClass, RPCWrongClass},
		{ErrKeyType, RPCKeyType}, {ErrCapacity, RPCCapacity}, {ErrEntropy, RPCEntropy},
		{ErrTampered, RPCTampered}, {ErrStale, RPCStale}, {ErrInternal, RPCInternal},
	} {
		if errors.Is(err, pair.err) {
			return pair.status
		}
	}
	return RPCInternal
}

func rpcHandleValid(h Handle) bool {
	if len(h) != 64 {
		return false
	}
	for _, c := range h {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	return true
}

func rpcInfoData(m *Model) []byte {
	i := m.Info()
	b := make([]byte, 64)
	copy(b[:32], "SOFTWARE_SIMULATED") // hardware/Apple flags remain zero always
	if i.Powered {
		b[35] = 1
	}
	if i.Locked {
		b[36] = 1
	}
	if i.FirstUnlock {
		b[37] = 1
	}
	if i.TestUnlockAuthorized {
		b[38] = 1
	}
	binary.LittleEndian.PutUint64(b[40:48], i.Generation)
	binary.LittleEndian.PutUint32(b[48:52], uint32(i.KeyCount))
	binary.LittleEndian.PutUint32(b[52:56], uint32(i.MaxKeys))
	binary.LittleEndian.PutUint32(b[56:60], uint32(i.MaxDataBytes))
	binary.LittleEndian.PutUint32(b[60:64], RPCMaxMessages)
	return b
}

func dispatchRPC(m *Model, broker OwnerID, q RPCFrame) RPCFrame {
	r := RPCFrame{Operation: q.Operation, RequestID: q.RequestID, Owner: q.Owner, Class: q.Class, Domain: q.Domain}
	fail := func(s RPCStatus) RPCFrame { r.Status = s; r.Handle = ""; clear(r.Data); r.Data = nil; return r }
	if q.RequestID == 0 || q.Owner == 0 || q.Status != RPCOK {
		return fail(RPCInvalidInput)
	}
	if q.Operation < RPCInfo || q.Operation > RPCVerifyOwnedP256 {
		return fail(RPCUnsupported)
	}
	cryptoOp := q.Operation >= RPCWrapData
	if cryptoOp {
		if q.Class < 1 || q.Class > 3 {
			return fail(RPCInvalidInput)
		}
	} else if q.Class != 0 || q.Domain != 0 || len(q.Handle) != 0 || len(q.Data) != 0 {
		return fail(RPCInvalidInput)
	}
	if q.Operation == RPCWrapData || q.Operation == RPCUnwrapData {
		if q.Domain == 0 || len(q.Handle) != 0 {
			return fail(RPCInvalidInput)
		}
	} else if cryptoOp && q.Domain != 0 {
		return fail(RPCInvalidInput)
	}
	if q.Operation >= RPCSignP256 {
		if !rpcHandleValid(q.Handle) {
			return fail(RPCInvalidHandle)
		}
	} else if cryptoOp && len(q.Handle) != 0 {
		return fail(RPCInvalidInput)
	}
	if q.Operation == RPCGenerateP256 || q.Operation == RPCPublicKeyP256 || q.Operation == RPCDeleteKey {
		if len(q.Data) != 0 {
			return fail(RPCInvalidInput)
		}
	}
	if q.Operation >= RPCBoot && q.Operation <= RPCReset {
		if q.Owner != broker {
			return fail(RPCWrongOwner)
		}
	}
	var err error
	class := KeyClass(q.Class)
	switch q.Operation {
	case RPCInfo:
		r.Data = rpcInfoData(m)
	case RPCBoot:
		err = m.PowerOn()
	case RPCOff:
		m.PowerOff()
	case RPCLock:
		err = m.Lock()
	case RPCTestUnlock:
		err = m.UnlockForTesting()
	case RPCReset:
		err = m.Reset()
	case RPCWrapData:
		r.Data, err = m.WrapDataRFC3394(q.Owner, class, WrappingDomain(q.Domain), q.Data)
	case RPCUnwrapData:
		r.Data, err = m.UnwrapDataRFC3394(q.Owner, class, WrappingDomain(q.Domain), q.Data)
	case RPCGenerateP256:
		r.Handle, err = m.GenerateP256(q.Owner, class)
	case RPCSignP256:
		r.Data, err = m.SignP256(q.Owner, class, q.Handle, q.Data)
	case RPCPublicKeyP256:
		r.Data, err = m.PublicKeyP256(q.Owner, class, q.Handle)
	case RPCDeleteKey:
		err = m.DeleteKey(q.Owner, class, q.Handle)
	case RPCVerifyOwnedP256:
		if len(q.Data) < 4 || len(q.Data) > RPCMaxDataBytes {
			return fail(RPCInvalidInput)
		}
		nm, ns := int(binary.LittleEndian.Uint16(q.Data[:2])), int(binary.LittleEndian.Uint16(q.Data[2:4]))
		if nm > 180 || ns < 1 || ns > 72 || 4+nm+ns != len(q.Data) {
			return fail(RPCInvalidInput)
		}
		var pub []byte
		pub, err = m.PublicKeyP256(q.Owner, class, q.Handle)
		if err == nil {
			var valid bool
			valid, err = VerifyP256(pub, q.Data[4:4+nm], q.Data[4+nm:])
			if err == nil {
				r.Data = []byte{0}
				if valid {
					r.Data[0] = 1
				}
			}
		}
	}
	if err != nil {
		return fail(rpcStatus(err))
	}
	return r
}

// RunPrivateWorker owns one ephemeral model until EOF/error/message exhaustion.
// brokerOwner must be an explicit trusted parent principal. This function does
// not validate an OS descriptor: CLI additionally requires inherited pipes or
// unnamed socketpair endpoints. A private parent channel is not hardware safety.
// Normal model errors return explicit statuses and continue; framing errors and
// partial IO terminate. No logging, persistence, network, key export or keybag IO.
func RunPrivateWorker(in io.Reader, out io.Writer, brokerOwner OwnerID, allowTestUnlock bool) error {
	if brokerOwner == 0 {
		return ErrInvalidInput
	}
	m, err := New(Config{MaxKeys: RPCMaxKeys, MaxDataBytes: RPCMaxDataBytes, AllowTestUnlock: allowTestUnlock})
	if err != nil {
		return err
	}
	defer m.PowerOff()
	for count := 0; ; count++ {
		q, err := ReadRPCFrame(in)
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if count == RPCMaxMessages {
			r := RPCFrame{Operation: q.Operation, RequestID: q.RequestID, Owner: q.Owner, Class: q.Class, Domain: q.Domain, Status: RPCCapacity}
			clear(q.Data)
			if err := WriteRPCFrame(out, r); err != nil {
				return err
			}
			return ErrCapacity
		}
		r := dispatchRPC(m, brokerOwner, q)
		clear(q.Data)
		err = WriteRPCFrame(out, r)
		clear(r.Data)
		if err != nil {
			return err
		}
	}
}
