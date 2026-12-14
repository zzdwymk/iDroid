// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"io"
	"testing"
)

func rpcBytes(t *testing.T, f RPCFrame) []byte {
	t.Helper()
	var b bytes.Buffer
	if err := WriteRPCFrame(&b, f); err != nil {
		t.Fatal(err)
	}
	return b.Bytes()
}

func TestRPCGoldenInfo(t *testing.T) {
	q := RPCFrame{Operation: RPCInfo, RequestID: 0x0102030405060708, Owner: 42}
	const golden = "495353500100010008070605040302012a00000000000000000000000000000000000000000000000000000000000000"
	encoded := rpcBytes(t, q)
	if hex.EncodeToString(encoded) != golden {
		t.Fatalf("header mismatch: %x", encoded)
	}
	var out bytes.Buffer
	if err := RunPrivateWorker(bytes.NewReader(encoded), &out, 42, false); err != nil {
		t.Fatal(err)
	}
	const goldenResponse = "495353500100010008070605040302012a00000000000000000000000000000000004000000000000000000000000000534f4654574152455f53494d554c4154454400000000000000000000000000000000000001000000000000000000000000000000400000000001000000000100"
	if hex.EncodeToString(out.Bytes()) != goldenResponse {
		t.Fatal("golden response mismatch")
	}
	r, err := ReadRPCFrame(&out)
	if err != nil {
		t.Fatal(err)
	}
	if r.Operation != q.Operation || r.RequestID != q.RequestID || r.Owner != q.Owner || r.Status != RPCOK || len(r.Data) != 64 {
		t.Fatal("response metadata")
	}
	if string(bytes.TrimRight(r.Data[:32], "\x00")) != "SOFTWARE_SIMULATED" || !bytes.Equal(r.Data[32:40], []byte{0, 0, 0, 0, 1, 0, 0, 0}) ||
		binary.LittleEndian.Uint32(r.Data[52:56]) != 64 || binary.LittleEndian.Uint32(r.Data[56:60]) != 256 || binary.LittleEndian.Uint32(r.Data[60:64]) != 65536 {
		t.Fatal("information claim or bounds")
	}
}

type oneByteReader struct{ r io.Reader }

func (r oneByteReader) Read(b []byte) (int, error) {
	if len(b) > 1 {
		b = b[:1]
	}
	return r.r.Read(b)
}

type oneByteWriter struct{ b bytes.Buffer }

func (w *oneByteWriter) Write(b []byte) (int, error) {
	if len(b) > 1 {
		b = b[:1]
	}
	return w.b.Write(b)
}

type rpcBadWriter struct {
	n   int
	err error
}

func (w rpcBadWriter) Write([]byte) (int, error) { return w.n, w.err }

func TestRPCPartialIOAndTruncation(t *testing.T) {
	q := RPCFrame{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3, Domain: 7, Data: bytes.Repeat([]byte{1}, 32)}
	w := &oneByteWriter{}
	if err := WriteRPCFrame(w, q); err != nil {
		t.Fatal(err)
	}
	full := w.b.Bytes()
	f, err := ReadRPCFrame(oneByteReader{bytes.NewReader(full)})
	if err != nil || !bytes.Equal(q.Data, f.Data) {
		t.Fatal("partial read/write failed", err)
	}
	for i := 0; i < len(full); i++ {
		_, err := ReadRPCFrame(bytes.NewReader(full[:i]))
		want := io.ErrUnexpectedEOF
		if i == 0 {
			want = io.EOF
		}
		if !errors.Is(err, want) {
			t.Fatalf("truncation %d: %v", i, err)
		}
	}
	for _, w := range []rpcBadWriter{{0, nil}, {-1, nil}, {2048, nil}, {1, io.ErrClosedPipe}} {
		if err := WriteRPCFrame(w, q); err == nil {
			t.Fatal("invalid writer accepted")
		}
	}
	for _, q := range []RPCFrame{{Handle: Handle(string(bytes.Repeat([]byte{'0'}, 65)))}, {Data: make([]byte, 977)}, {Status: RPCWrongOwner, Data: []byte{1}}} {
		if err := WriteRPCFrame(io.Discard, q); !errors.Is(err, ErrRPCFrame) {
			t.Fatal(err)
		}
	}
}

func TestRPCMalformedHeadersAreTerminal(t *testing.T) {
	base := rpcBytes(t, RPCFrame{Operation: RPCInfo, RequestID: 1, Owner: 42})
	mutations := []func([]byte){func(b []byte) { b[0] ^= 1 }, func(b []byte) { b[4] = 2 }, func(b []byte) { b[40] = 1 }, func(b []byte) { binary.LittleEndian.PutUint16(b[32:34], 65) }, func(b []byte) { binary.LittleEndian.PutUint16(b[34:36], 977) }, func(b []byte) { binary.LittleEndian.PutUint16(b[34:36], 65535) }}
	for _, mutate := range mutations {
		b := bytes.Clone(base)
		mutate(b)
		var out bytes.Buffer
		if err := RunPrivateWorker(bytes.NewReader(append(b, base...)), &out, 42, false); !errors.Is(err, ErrRPCFrame) || out.Len() != 0 {
			t.Fatal("malformed frame resynchronized", err)
		}
	}
	q := RPCFrame{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3, Domain: 7, Data: make([]byte, 32)}
	var out bytes.Buffer
	if err := RunPrivateWorker(bytes.NewReader(rpcBytes(t, q)[:48]), &out, 42, false); !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatal("missing body mistaken for clean EOF", err)
	}
	if err := RunPrivateWorker(bytes.NewReader(base), rpcBadWriter{1, io.ErrClosedPipe}, 42, false); !errors.Is(err, io.ErrClosedPipe) {
		t.Fatal(err)
	}
	if err := RunPrivateWorker(bytes.NewReader(nil), io.Discard, 0, false); !errors.Is(err, ErrInvalidInput) {
		t.Fatal(err)
	}
}

func rpcModel(t *testing.T, allow bool) *Model {
	t.Helper()
	m, err := New(Config{MaxKeys: RPCMaxKeys, MaxDataBytes: RPCMaxDataBytes, AllowTestUnlock: allow})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(m.PowerOff)
	return m
}

func TestRPCWrapLifecycleOwnerAndPolicy(t *testing.T) {
	m := rpcModel(t, true)
	call := func(op RPCOperation, class, domain uint32, data []byte, owner OwnerID) RPCFrame {
		return dispatchRPC(m, 42, RPCFrame{Operation: op, RequestID: 1, Owner: owner, Class: class, Domain: domain, Data: data})
	}
	data := bytes.Repeat([]byte{0x21}, 32)
	if r := call(RPCWrapData, 3, 7, data, 42); r.Status != RPCPoweredOff {
		t.Fatal(r.Status)
	}
	if r := call(RPCBoot, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	if r := call(RPCWrapData, 1, 7, data, 42); r.Status != RPCLocked {
		t.Fatal(r.Status)
	}
	for _, op := range []RPCOperation{RPCBoot, RPCOff, RPCLock, RPCTestUnlock, RPCReset} {
		if r := call(op, 0, 0, nil, 43); r.Status != RPCWrongOwner {
			t.Fatal(op, r.Status)
		}
	}
	if r := call(RPCTestUnlock, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	wrapped := call(RPCWrapData, 1, 7, data, 42)
	if wrapped.Status != RPCOK || len(wrapped.Data) != 40 {
		t.Fatal("32->40 wrap failed")
	}
	if r := call(RPCUnwrapData, 1, 7, wrapped.Data, 42); r.Status != RPCOK || !bytes.Equal(r.Data, data) {
		t.Fatal("unwrap mismatch")
	}
	for _, c := range []struct {
		class, domain uint32
		owner         OwnerID
	}{{1, 6, 42}, {2, 7, 42}, {1, 7, 43}} {
		if r := call(RPCUnwrapData, c.class, c.domain, wrapped.Data, c.owner); r.Status != RPCTampered || len(r.Data) != 0 {
			t.Fatal("wrong context accepted", r.Status)
		}
	}
	tamper := bytes.Clone(wrapped.Data)
	tamper[20] ^= 1
	if r := call(RPCUnwrapData, 1, 7, tamper, 42); r.Status != RPCTampered || len(r.Data) != 0 {
		t.Fatal("tamper accepted")
	}
	if r := call(RPCLock, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	if r := call(RPCUnwrapData, 1, 7, wrapped.Data, 42); r.Status != RPCLocked {
		t.Fatal(r.Status)
	}
	if r := call(RPCWrapData, 2, 7, data, 42); r.Status != RPCOK {
		t.Fatal("first unlock policy", r.Status)
	}
	if r := call(RPCReset, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	if r := call(RPCUnwrapData, 3, 7, wrapped.Data, 42); r.Status != RPCTampered {
		t.Fatal("reset envelope accepted", r.Status)
	}
	if r := call(RPCOff, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	if r := call(RPCReset, 0, 0, nil, 42); r.Status != RPCPoweredOff {
		t.Fatal(r.Status)
	}
	if r := call(RPCOff, 0, 0, nil, 42); r.Status != RPCOK {
		t.Fatal("idempotent off")
	}
	m2 := rpcModel(t, false)
	_ = m2.PowerOn()
	if r := dispatchRPC(m2, 42, RPCFrame{Operation: RPCTestUnlock, RequestID: 1, Owner: 42}); r.Status != RPCTestUnlockDisabled {
		t.Fatal(r.Status)
	}
}

func TestRPCP256ActualCryptoAndOwnership(t *testing.T) {
	m := rpcModel(t, true)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	q := RPCFrame{Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3}
	r := dispatchRPC(m, 42, q)
	if r.Status != RPCOK || !rpcHandleValid(r.Handle) || len(r.Data) != 0 {
		t.Fatal("generation failed")
	}
	q.Handle = r.Handle
	q.Operation = RPCPublicKeyP256
	pub := dispatchRPC(m, 42, q)
	if pub.Status != RPCOK || len(pub.Data) != 65 || pub.Data[0] != 4 {
		t.Fatal("public key")
	}
	q.Operation = RPCSignP256
	q.Data = []byte("bounded local signature, not an identity")
	sig := dispatchRPC(m, 42, q)
	if sig.Status != RPCOK || len(sig.Data) > 72 {
		t.Fatal("signature", sig.Status)
	}
	valid, err := VerifyP256(pub.Data, q.Data, sig.Data)
	if err != nil || !valid {
		t.Fatal("signature did not verify", err)
	}
	pack := make([]byte, 4)
	binary.LittleEndian.PutUint16(pack[:2], uint16(len(q.Data)))
	binary.LittleEndian.PutUint16(pack[2:4], uint16(len(sig.Data)))
	pack = append(pack, q.Data...)
	pack = append(pack, sig.Data...)
	q.Operation = RPCVerifyOwnedP256
	q.Data = pack
	if r := dispatchRPC(m, 42, q); r.Status != RPCOK || !bytes.Equal(r.Data, []byte{1}) {
		t.Fatal("owned verification")
	}
	q.Data = bytes.Clone(pack)
	q.Data[4] ^= 1
	if r := dispatchRPC(m, 42, q); r.Status != RPCOK || !bytes.Equal(r.Data, []byte{0}) {
		t.Fatal("bad signature reported valid")
	}
	q.Data = pack
	q.Owner = 43
	if r := dispatchRPC(m, 42, q); r.Status != RPCWrongOwner || len(r.Data) != 0 {
		t.Fatal("ownership", r.Status)
	}
	q.Owner = 42
	q.Class = 2
	if err := m.UnlockForTesting(); err != nil {
		t.Fatal(err)
	}
	if r := dispatchRPC(m, 42, q); r.Status != RPCWrongClass {
		t.Fatal("class mismatch", r.Status)
	}
	q.Class = 3
	q.Operation = RPCDeleteKey
	q.Data = nil
	if r := dispatchRPC(m, 42, q); r.Status != RPCOK {
		t.Fatal(r.Status)
	}
	if r := dispatchRPC(m, 42, q); r.Status != RPCInvalidHandle {
		t.Fatal("deleted handle usable", r.Status)
	}
	q.Operation = RPCGenerateP256
	q.Handle = ""
	r = dispatchRPC(m, 42, q)
	q.Handle = r.Handle
	q.Operation = RPCPublicKeyP256
	if err := m.Reset(); err != nil {
		t.Fatal(err)
	}
	if r := dispatchRPC(m, 42, q); r.Status != RPCInvalidHandle {
		t.Fatal("reset handle usable", r.Status)
	}
}

func TestRPCStrictArgumentsAndErrorEnum(t *testing.T) {
	m := rpcModel(t, false)
	_ = m.PowerOn()
	h := Handle(string(bytes.Repeat([]byte{'0'}, 64)))
	cases := []RPCFrame{
		{Operation: RPCInfo, Owner: 42}, {Operation: RPCInfo, RequestID: 1}, {Operation: RPCInfo, RequestID: 1, Owner: 42, Status: RPCInternal},
		{Operation: RPCInfo, RequestID: 1, Owner: 42, Class: 1}, {Operation: RPCBoot, RequestID: 1, Owner: 42, Data: []byte{1}},
		{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 257, Domain: 7}, {Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3},
		{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3, Domain: 7, Handle: h}, {Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3, Domain: 7},
		{Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3, Handle: h}, {Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3, Data: []byte{1}},
		{Operation: RPCPublicKeyP256, RequestID: 1, Owner: 42, Class: 3, Handle: h, Data: []byte{1}},
		{Operation: RPCVerifyOwnedP256, RequestID: 1, Owner: 42, Class: 3, Handle: h, Data: []byte{0}}, {Operation: RPCVerifyOwnedP256, RequestID: 1, Owner: 42, Class: 3, Handle: h, Data: make([]byte, 257)},
		{Operation: RPCVerifyOwnedP256, RequestID: 1, Owner: 42, Class: 3, Handle: h, Data: []byte{181, 0, 1, 0, 1}}, {Operation: RPCVerifyOwnedP256, RequestID: 1, Owner: 42, Class: 3, Handle: h, Data: []byte{0, 0, 73, 0, 1}},
	}
	for i, q := range cases {
		if r := dispatchRPC(m, 42, q); r.Status != RPCInvalidInput || len(r.Data) != 0 || len(r.Handle) != 0 {
			t.Fatal(i, r.Status)
		}
	}
	for _, h := range []Handle{"short", Handle(string(bytes.Repeat([]byte{'g'}, 64))), Handle(string(bytes.Repeat([]byte{'A'}, 64)))} {
		if r := dispatchRPC(m, 42, RPCFrame{Operation: RPCSignP256, RequestID: 1, Owner: 42, Class: 3, Handle: h}); r.Status != RPCInvalidHandle {
			t.Fatal(r.Status)
		}
	}
	if r := dispatchRPC(m, 42, RPCFrame{Operation: 999, RequestID: 1, Owner: 42}); r.Status != RPCUnsupported {
		t.Fatal(r.Status)
	}
	for _, p := range []struct {
		e error
		s RPCStatus
	}{{nil, RPCOK}, {ErrUnsupported, RPCUnsupported}, {ErrInvalidInput, RPCInvalidInput}, {ErrOff, RPCPoweredOff}, {ErrLocked, RPCLocked}, {ErrTestUnlockDisabled, RPCTestUnlockDisabled}, {ErrInvalidHandle, RPCInvalidHandle}, {ErrWrongOwner, RPCWrongOwner}, {ErrWrongClass, RPCWrongClass}, {ErrKeyType, RPCKeyType}, {ErrCapacity, RPCCapacity}, {ErrEntropy, RPCEntropy}, {ErrTampered, RPCTampered}, {ErrStale, RPCStale}, {ErrInternal, RPCInternal}, {io.ErrClosedPipe, RPCInternal}} {
		if rpcStatus(p.e) != p.s {
			t.Fatal("status enum")
		}
	}
}

func TestRPCStreamErrorsContinueAndLimits(t *testing.T) {
	var in, out bytes.Buffer
	for _, op := range []RPCOperation{999, RPCInfo} {
		_ = WriteRPCFrame(&in, RPCFrame{Operation: op, RequestID: 1, Owner: 42})
	}
	if err := RunPrivateWorker(&in, &out, 42, false); err != nil {
		t.Fatal(err)
	}
	a, _ := ReadRPCFrame(&out)
	b, _ := ReadRPCFrame(&out)
	if a.Status != RPCUnsupported || b.Status != RPCOK {
		t.Fatal("recoverable status stopped stream")
	}
	m := rpcModel(t, false)
	_ = m.PowerOn()
	for i := 0; i < RPCMaxKeys; i++ {
		if r := dispatchRPC(m, 42, RPCFrame{Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3}); r.Status != RPCOK {
			t.Fatal(r.Status)
		}
	}
	if r := dispatchRPC(m, 42, RPCFrame{Operation: RPCGenerateP256, RequestID: 1, Owner: 42, Class: 3}); r.Status != RPCCapacity {
		t.Fatal("unbounded keys")
	}
	for _, n := range []int{16, 256} {
		q := RPCFrame{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3, Domain: 7, Data: make([]byte, n)}
		r := dispatchRPC(m, 42, q)
		if r.Status != RPCOK || len(r.Data) != n+8 {
			t.Fatal("wrap boundary")
		}
		q.Operation = RPCUnwrapData
		q.Data = r.Data
		if r := dispatchRPC(m, 42, q); r.Status != RPCOK || len(r.Data) != n {
			t.Fatal("unwrap boundary")
		}
	}
	for _, n := range []int{0, 8, 17, 257} {
		r := dispatchRPC(m, 42, RPCFrame{Operation: RPCWrapData, RequestID: 1, Owner: 42, Class: 3, Domain: 7, Data: make([]byte, n)})
		if r.Status == RPCOK || len(r.Data) != 0 {
			t.Fatal("bad data size")
		}
	}
	frame := rpcBytes(t, RPCFrame{Operation: RPCInfo, RequestID: 1, Owner: 42})
	in.Reset()
	in.Write(bytes.Repeat(frame, RPCMaxMessages+1))
	out.Reset()
	if err := RunPrivateWorker(&in, &out, 42, false); !errors.Is(err, ErrCapacity) {
		t.Fatal("message ceiling", err)
	}
	for i := 0; i <= RPCMaxMessages; i++ {
		r, err := ReadRPCFrame(&out)
		if err != nil {
			t.Fatal(err)
		}
		want := RPCOK
		if i == RPCMaxMessages {
			want = RPCCapacity
		}
		if r.Status != want {
			t.Fatal("limit status", r.Status)
		}
	}
	if out.Len() != 0 {
		t.Fatal("unexpected extra output")
	}
}

func TestRPCExactFrameBoundaryAndModelErrors(t *testing.T) {
	q := RPCFrame{Operation: RPCInfo, RequestID: 1, Owner: 42, Data: make([]byte, RPCMaxFrameBytes-RPCHeaderBytes)}
	b := rpcBytes(t, q)
	if len(b) != RPCMaxFrameBytes {
		t.Fatal("frame bound")
	}
	r, err := ReadRPCFrame(bytes.NewReader(b))
	if err != nil || len(r.Data) != 976 {
		t.Fatal("exact frame bound", err)
	}
	m := rpcModel(t, false)
	m.entropy = brokenEntropy{}
	if r := dispatchRPC(m, 42, RPCFrame{Operation: RPCBoot, RequestID: 1, Owner: 42}); r.Status != RPCEntropy || len(r.Data) != 0 {
		t.Fatal("entropy error", r.Status)
	}
	m = rpcModel(t, false)
	if err := m.PowerOn(); err != nil {
		t.Fatal(err)
	}
	aes, err := m.GenerateAES256(42, Always)
	if err != nil {
		t.Fatal(err)
	}
	if r := dispatchRPC(m, 42, RPCFrame{Operation: RPCPublicKeyP256, RequestID: 1, Owner: 42, Class: 3, Handle: aes}); r.Status != RPCKeyType {
		t.Fatal("key type", r.Status)
	}
}

type brokenEntropy struct{}

func (brokenEntropy) Read([]byte) (int, error) { return 0, io.ErrUnexpectedEOF }
