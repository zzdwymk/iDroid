// SPDX-License-Identifier: GPL-3.0-or-later

// sepemu defaults to bounded info/selftest. Its explicit private worker accepts
// only inherited pipe/socket stdio; it is not a public secure service.
package main

import (
	"encoding/json"
	"io"
	"os"
	"strconv"
	"strings"
	"syscall"

	"idroid.local/sepemu"
)

func main() {
	if len(os.Args) > 1 && os.Args[1] == "--private-worker" {
		os.Exit(runWorker(os.Args[1:], os.Stdin, os.Stdout))
	}
	os.Exit(run(os.Args[1:], os.Stdout))
}

func inheritedChannel(f *os.File) bool {
	if f == nil {
		return false
	}
	s, err := f.Stat()
	if err != nil {
		return false
	}
	if s.Mode()&os.ModeNamedPipe != 0 {
		// Linux/Android anonymous pipe descriptors, not filesystem FIFOs.
		target, err := os.Readlink("/proc/self/fd/" + strconv.FormatUint(uint64(f.Fd()), 10))
		return err == nil && strings.HasPrefix(target, "pipe:[") && strings.HasSuffix(target, "]")
	}
	if s.Mode()&os.ModeSocket == 0 {
		return false
	}
	addr, err := syscall.Getsockname(int(f.Fd()))
	unix, ok := addr.(*syscall.SockaddrUnix)
	// Go syscall normalizes an all-zero Linux Unix path to "@".
	if err != nil || !ok || (unix.Name != "" && unix.Name != "@") {
		return false
	}
	kind, err := syscall.GetsockoptInt(int(f.Fd()), syscall.SOL_SOCKET, syscall.SO_TYPE)
	return err == nil && kind == syscall.SOCK_STREAM
}

func runWorker(args []string, in, out *os.File) int {
	// Rejected worker invocations remain silent on the binary stdout channel.
	if len(args) < 3 || len(args) > 4 || args[0] != "--private-worker" || args[1] != "--broker-owner" {
		return 2
	}
	n, err := strconv.ParseUint(args[2], 10, 32)
	if err != nil || n == 0 || n > 0x7fffffff {
		return 2
	}
	allow := len(args) == 4 && args[3] == "--allow-test-unlock"
	if len(args) == 4 && !allow {
		return 2
	}
	if !inheritedChannel(in) || !inheritedChannel(out) {
		return 2
	}
	if sepemu.RunPrivateWorker(in, out, sepemu.OwnerID(n), allow) != nil {
		return 1
	}
	return 0
}

func run(args []string, out io.Writer) int {
	operation := "info"
	if len(args) == 1 {
		operation = args[0]
	}
	if len(args) > 1 || (operation != "info" && operation != "selftest") {
		_ = json.NewEncoder(out).Encode(struct {
			SchemaVersion int    `json:"schemaVersion"`
			Error         string `json:"error"`
		}{1, "usage: sepemu [info|selftest]; no server or key export is supported"})
		return 2
	}
	if operation == "selftest" {
		report := sepemu.SelfTest()
		if err := json.NewEncoder(out).Encode(report); err != nil {
			return 1
		}
		if !report.Passed {
			return 1
		}
		return 0
	}
	m, err := sepemu.New(sepemu.Config{})
	if err != nil {
		return 1
	}
	if err := json.NewEncoder(out).Encode(struct {
		SchemaVersion int         `json:"schemaVersion"`
		Operation     string      `json:"operation"`
		Info          sepemu.Info `json:"info"`
	}{1, operation, m.Info()}); err != nil {
		return 1
	}
	return 0
}
