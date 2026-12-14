// SPDX-License-Identifier: GPL-3.0-or-later

package sepemu

import (
	"bytes"
	"io"
	"testing"
)

func FuzzRPCFrame(f *testing.F) {
	for _, q := range []RPCFrame{{Operation: RPCInfo, RequestID: 1, Owner: 42}, {Operation: RPCWrapData, RequestID: 2, Owner: 42, Class: 3, Domain: 7, Data: make([]byte, 32)}} {
		var b bytes.Buffer
		_ = WriteRPCFrame(&b, q)
		f.Add(b.Bytes())
	}
	f.Add([]byte("ISSP"))
	f.Fuzz(func(t *testing.T, b []byte) {
		if len(b) > RPCMaxFrameBytes*2 {
			t.Skip()
		}
		r, err := ReadRPCFrame(bytes.NewReader(b))
		if err != nil {
			return
		}
		if len(r.Handle) > 64 || len(r.Data)+len(r.Handle)+RPCHeaderBytes > RPCMaxFrameBytes {
			t.Fatal("unbounded parse")
		}
		m, err := New(Config{MaxKeys: RPCMaxKeys, MaxDataBytes: RPCMaxDataBytes})
		if err != nil {
			t.Fatal(err)
		}
		defer m.PowerOff()
		response := dispatchRPC(m, 42, r)
		if response.Status != RPCOK && (len(response.Data) != 0 || len(response.Handle) != 0) {
			t.Fatal("error payload")
		}
		if err := WriteRPCFrame(io.Discard, response); err != nil {
			t.Fatal("invalid response")
		}
	})
}

func FuzzRPCWorker(f *testing.F) {
	var b bytes.Buffer
	_ = WriteRPCFrame(&b, RPCFrame{Operation: RPCInfo, RequestID: 1, Owner: 42})
	f.Add(b.Bytes())
	f.Add([]byte{})
	f.Fuzz(func(t *testing.T, b []byte) {
		if len(b) > RPCMaxFrameBytes*4 {
			t.Skip()
		}
		var out bytes.Buffer
		_ = RunPrivateWorker(bytes.NewReader(b), &out, 42, false)
		if out.Len() > ((len(b)/RPCHeaderBytes)+1)*RPCMaxFrameBytes {
			t.Fatal("response amplification")
		}
		for out.Len() > 0 {
			r, err := ReadRPCFrame(&out)
			if err != nil {
				t.Fatal("partial response")
			}
			if r.Status != RPCOK && (len(r.Data) > 0 || len(r.Handle) > 0) {
				t.Fatal("error payload")
			}
		}
	})
}
