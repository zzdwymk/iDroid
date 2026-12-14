// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"encoding/json"
	"io"
	"os"
	"strings"
	"syscall"
	"testing"

	"idroid.local/sepemu"
)

func TestDefaultCLIIsOff(t *testing.T) {
	for _, args := range [][]string{nil, {"info"}} {
		var out bytes.Buffer
		if code := run(args, &out); code != 0 {
			t.Fatal("info exit code:", code)
		}
		var report struct {
			SchemaVersion int         `json:"schemaVersion"`
			Operation     string      `json:"operation"`
			Info          sepemu.Info `json:"info"`
		}
		if err := json.Unmarshal(out.Bytes(), &report); err != nil {
			t.Fatal(err)
		}
		if report.SchemaVersion != 1 || report.Operation != "info" || report.Info.Powered || report.Info.TestUnlockAuthorized || report.Info.Source != "SOFTWARE_SIMULATED" {
			t.Fatal("CLI default is not OFF")
		}
	}
}

func TestSelfTestCLIIsBoundedAndNonSecret(t *testing.T) {
	var out bytes.Buffer
	if code := run([]string{"selftest"}, &out); code != 0 {
		t.Fatal("selftest exit code:", code)
	}
	if out.Len() > 4096 {
		t.Fatal("selftest output is not bounded")
	}
	var report sepemu.SelfTestReport
	if err := json.Unmarshal(out.Bytes(), &report); err != nil {
		t.Fatal(err)
	}
	if !report.Passed || report.Info.Powered || report.Info.KeyCount != 0 || len(report.Checks) != 33 {
		t.Fatal("selftest report failed")
	}
	for _, forbidden := range []string{`"handle"`, `"material"`, `"root"`, `"privateKey"`, `"signature"`, `"blob"`, `"plaintext"`} {
		if strings.Contains(out.String(), forbidden) {
			t.Fatal("secret/data-bearing field in CLI report")
		}
	}
}

func TestCLIRejectsServerAndExtraArguments(t *testing.T) {
	for _, args := range [][]string{{"serve"}, {"unlock"}, {"selftest", "--owner=1"}, {"info", "--export"}} {
		var out bytes.Buffer
		if code := run(args, &out); code != 2 {
			t.Fatal("invalid command accepted")
		}
		if !json.Valid(out.Bytes()) || out.Len() > 512 {
			t.Fatal("invalid usage report")
		}
	}
}

type brokenWriter struct{}

func (brokenWriter) Write([]byte) (int, error) { return 0, io.ErrClosedPipe }

func TestCLIOutputError(t *testing.T) {
	if run(nil, brokenWriter{}) != 1 || run([]string{"selftest"}, brokenWriter{}) != 1 {
		t.Fatal("output error ignored")
	}
}

func TestPrivateWorkerPipes(t *testing.T) {
	for _, allow := range []bool{false, true} {
		inR, inW, err := os.Pipe()
		if err != nil {
			t.Fatal(err)
		}
		outR, outW, err := os.Pipe()
		if err != nil {
			t.Fatal(err)
		}
		defer inR.Close()
		defer outR.Close()
		defer outW.Close()
		if err := sepemu.WriteRPCFrame(inW, sepemu.RPCFrame{Operation: sepemu.RPCInfo, RequestID: 1, Owner: 42}); err != nil {
			t.Fatal(err)
		}
		inW.Close()
		args := []string{"--private-worker", "--broker-owner", "42"}
		if allow {
			args = append(args, "--allow-test-unlock")
		}
		if code := runWorker(args, inR, outW); code != 0 {
			t.Fatal("pipe worker", code)
		}
		outW.Close()
		r, err := sepemu.ReadRPCFrame(outR)
		if err != nil || r.Status != sepemu.RPCOK || len(r.Data) != 64 {
			t.Fatal("invalid worker output", err)
		}
		if (r.Data[38] == 1) != allow || r.Data[35] != 0 || r.Data[36] != 1 {
			t.Fatal("unexpected default state")
		}
		if _, err := sepemu.ReadRPCFrame(outR); err != io.EOF {
			t.Fatal("non-protocol stdout", err)
		}
	}
}

func TestPrivateWorkerSocketpair(t *testing.T) {
	fds, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	worker := os.NewFile(uintptr(fds[0]), "private-worker")
	parent := os.NewFile(uintptr(fds[1]), "private-parent")
	defer worker.Close()
	defer parent.Close()
	if err := sepemu.WriteRPCFrame(parent, sepemu.RPCFrame{Operation: sepemu.RPCInfo, RequestID: 1, Owner: 42}); err != nil {
		t.Fatal(err)
	}
	if err := syscall.Shutdown(fds[1], syscall.SHUT_WR); err != nil {
		t.Fatal(err)
	}
	if code := runWorker([]string{"--private-worker", "--broker-owner", "42"}, worker, worker); code != 0 {
		t.Fatal("socket worker", code)
	}
	r, err := sepemu.ReadRPCFrame(parent)
	if err != nil || r.Status != sepemu.RPCOK {
		t.Fatal(err)
	}
}

func TestPrivateWorkerRejectsInvalidArgsAndFiles(t *testing.T) {
	inR, inW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer inR.Close()
	defer inW.Close()
	outR, outW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer outR.Close()
	defer outW.Close()
	for _, args := range [][]string{
		nil, {"--private-worker"}, {"--private-worker", "--broker-owner"},
		{"--private-worker", "--broker-owner", "0"}, {"--private-worker", "--broker-owner", "-1"},
		{"--private-worker", "--broker-owner", "2147483648"}, {"--private-worker", "--broker-owner", "x"},
		{"--private-worker", "--owner", "42"}, {"--private-worker", "--broker-owner", "42", "--unlock"},
		{"--private-worker", "--broker-owner", "42", "--allow-test-unlock", "extra"},
	} {
		if code := runWorker(args, inR, outW); code != 2 {
			t.Fatal("invalid worker args accepted", code)
		}
	}
	regular, err := os.CreateTemp(t.TempDir(), "not-channel")
	if err != nil {
		t.Fatal(err)
	}
	defer regular.Close()
	args := []string{"--private-worker", "--broker-owner", "42"}
	if runWorker(args, regular, outW) != 2 || runWorker(args, inR, regular) != 2 || runWorker(args, nil, outW) != 2 || runWorker(args, inR, nil) != 2 {
		t.Fatal("file/nil descriptors accepted")
	}
	regular.Close()
	if inheritedChannel(regular) {
		t.Fatal("closed descriptor accepted")
	}
	outW.Close()
	b, err := io.ReadAll(outR)
	if err != nil || len(b) != 0 {
		t.Fatal("usage contaminated protocol stdout", err)
	}
}

func TestPrivateWorkerTruncatedFrameFails(t *testing.T) {
	inR, inW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer inR.Close()
	outR, outW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer outR.Close()
	defer outW.Close()
	inW.Write([]byte("ISSP"))
	inW.Close()
	if runWorker([]string{"--private-worker", "--broker-owner", "42"}, inR, outW) != 1 {
		t.Fatal("partial frame ignored")
	}
	outW.Close()
	b, _ := io.ReadAll(outR)
	if len(b) != 0 {
		t.Fatal("partial error printed to stdout")
	}
}

func TestRejectNamedAndDatagramChannels(t *testing.T) {
	fifo := t.TempDir() + "/named-fifo"
	if err := syscall.Mkfifo(fifo, 0600); err != nil {
		t.Fatal(err)
	}
	f, err := os.OpenFile(fifo, os.O_RDWR, 0600)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if inheritedChannel(f) {
		t.Fatal("named FIFO accepted")
	}
	for _, family := range []int{syscall.AF_UNIX, syscall.AF_INET} {
		fd, err := syscall.Socket(family, syscall.SOCK_DGRAM, 0)
		if err != nil {
			t.Fatal(err)
		}
		f := os.NewFile(uintptr(fd), "not-private-stream")
		if inheritedChannel(f) {
			f.Close()
			t.Fatal("datagram/network socket accepted")
		}
		f.Close()
	}
	fd, err := syscall.Socket(syscall.AF_INET, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	network := os.NewFile(uintptr(fd), "not-local")
	defer network.Close()
	if inheritedChannel(network) {
		t.Fatal("network stream accepted")
	}
	fd, err = syscall.Socket(syscall.AF_UNIX, syscall.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	named := os.NewFile(uintptr(fd), "named-local")
	defer named.Close()
	if err := syscall.Bind(fd, &syscall.SockaddrUnix{Name: t.TempDir() + "/named-socket"}); err != nil {
		t.Fatal(err)
	}
	if inheritedChannel(named) {
		t.Fatal("named Unix socket accepted")
	}
}
