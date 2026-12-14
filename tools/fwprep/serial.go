// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"fmt"
	"io"
	"os"
	"path/filepath"
)

// A local test identifier, not an Apple-issued serial or an authentication credential.
const defaultSerialNumber = "IDROID000001"
const serialConfigFile = "serial-number"

func validateSerialNumber(serial string) error {
	if len(serial) < 8 || len(serial) > 32 {
		return fmt.Errorf("virtual serial must contain 8-32 uppercase ASCII letters or digits")
	}
	for _, c := range []byte(serial) {
		if !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
			return fmt.Errorf("virtual serial must contain only uppercase ASCII letters or digits")
		}
	}
	return nil
}

// Reject links within the selected root before touching the persistent override. This
// command is for a private, offline root, not an arbitrary guest-controlled path.
func checkSerialDir(dir string) error {
	for i := 0; i < 5; i++ {
		info, err := os.Lstat(dir)
		if err != nil {
			return err
		}
		if !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("serial override directory must be a real directory: %s", dir)
		}
		dir = filepath.Dir(dir)
	}
	return nil
}

func readSerialConfig(dir string) (string, error) {
	path := filepath.Join(dir, serialConfigFile)
	info, err := os.Lstat(path)
	if os.IsNotExist(err) {
		return "", nil
	}
	if err != nil {
		return "", err
	}
	if err := checkSerialDir(dir); err != nil {
		return "", err
	}
	if !info.Mode().IsRegular() || info.Mode().Perm()&0o077 != 0 || info.Size() > 33 {
		return "", fmt.Errorf("serial config must be a private regular file of at most 33 bytes: %s", path)
	}
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	b, err := io.ReadAll(io.LimitReader(f, 34))
	closeErr := f.Close()
	if err != nil {
		return "", err
	}
	if closeErr != nil {
		return "", closeErr
	}
	if len(b) == 0 || b[len(b)-1] != '\n' {
		return "", fmt.Errorf("serial config must contain exactly one newline-terminated serial")
	}
	serial := string(b[:len(b)-1])
	if err := validateSerialNumber(serial); err != nil {
		return "", fmt.Errorf("invalid serial config: %w", err)
	}
	return serial, nil
}

func serialNode(v value) (vDict, vDict, vArray, uint64, error) {
	node, children, ok := registryNodes(v)
	if !ok {
		return nil, nil, nil, 0, fmt.Errorf("invalid registry node for serial override")
	}
	seen := map[string]bool{}
	for _, e := range node {
		if seen[e.k] {
			return nil, nil, nil, 0, fmt.Errorf("duplicate registry key %q", e.k)
		}
		seen[e.k] = true
	}
	p, _ := node.get("props")
	props, ok := p.(vDict)
	if !ok {
		return nil, nil, nil, 0, fmt.Errorf("invalid registry properties for serial override")
	}
	seen = map[string]bool{}
	for _, e := range props {
		if seen[e.k] {
			return nil, nil, nil, 0, fmt.Errorf("duplicate registry property %q", e.k)
		}
		seen[e.k] = true
	}
	pl, _ := node.get("planes")
	var planes uint64
	switch x := pl.(type) {
	case vNum:
		planes = uint64(x)
	case vU32:
		planes = uint64(x)
	default:
		return nil, nil, nil, 0, fmt.Errorf("invalid registry planes for serial override")
	}
	return node, props, children, planes, nil
}

// Work on the parsed ordered values, never reconstruct the registry's services, IDs,
// UUIDs, MLB, device identity or stamp. Only the DeviceTree root (and existing serial
// properties inside that plane) and the platform expert's string are changed.
func applyRegistrySerial(v value, serial string) error {
	if err := validateSerialNumber(serial); err != nil {
		return err
	}
	_, _, children, _, err := serialNode(v)
	if err != nil {
		return err
	}
	var platform, tree value
	for _, child := range children {
		node, _, _, planes, err := serialNode(child)
		if err != nil {
			return err
		}
		class, _ := node.get("class")
		if class == vStr("AppleARMPE") && planes&1 != 0 {
			if platform != nil {
				return fmt.Errorf("ambiguous platform expert for serial override")
			}
			platform = child
		}
		if planes&2 != 0 {
			if tree != nil {
				return fmt.Errorf("ambiguous DeviceTree root for serial override")
			}
			tree = child
		}
	}
	if platform == nil || tree == nil {
		return fmt.Errorf("serial override requires one AppleARMPE and one DeviceTree root")
	}
	var updateTree func(value, bool) error
	updateTree = func(v value, root bool) error {
		node, props, children, planes, err := serialNode(v)
		if err != nil {
			return err
		}
		if planes&2 != 0 {
			old, index := props.get("serial-number")
			if index >= 0 {
				if _, ok := old.(vData); !ok {
					return fmt.Errorf("DeviceTree serial-number is not data")
				}
			}
			if root || index >= 0 {
				props.set("serial-number", vData(serial+"\x00"))
				node.set("props", props)
			}
		}
		for _, child := range children {
			if err := updateTree(child, false); err != nil {
				return err
			}
		}
		return nil
	}
	if err := updateTree(tree, true); err != nil {
		return err
	}
	node, props, _, _, _ := serialNode(platform)
	old, index := props.get("IOPlatformSerialNumber")
	if index >= 0 {
		if _, ok := old.(vStr); !ok {
			return fmt.Errorf("IOPlatformSerialNumber is not a string")
		}
	}
	props.set("IOPlatformSerialNumber", vStr(serial))
	node.set("props", props)
	return nil
}

func refreshSerialOverride(dir, serial string) (bool, error) {
	if serial == "" {
		return false, nil
	}
	if err := checkSerialDir(dir); err != nil {
		return false, err
	}
	path := filepath.Join(dir, registryFile)
	mode, err := serialRegistryMode(path)
	if err != nil {
		return false, err
	}
	v, err := readRegistry(path)
	if err != nil {
		return false, err
	}
	before := serializeRegistry(v)
	if err := applyRegistrySerial(v, serial); err != nil {
		return false, err
	}
	after := serializeRegistry(v)
	if bytes.Equal(before, after) {
		return false, nil
	}
	return true, writeFileAtomicMode(path, after, mode)
}

func serialRegistryMode(path string) (os.FileMode, error) {
	info, err := os.Lstat(path)
	if err != nil {
		return 0, err
	}
	if !info.Mode().IsRegular() {
		return 0, fmt.Errorf("serial override requires a regular registry file: %s", path)
	}
	return info.Mode().Perm(), nil
}

func setRegistrySerial(root, serial string) (bool, error) {
	// Validate first: bad input must not modify, create, or even replace any file.
	if err := validateSerialNumber(serial); err != nil {
		return false, err
	}
	root, err := filepath.Abs(root)
	if err != nil {
		return false, err
	}
	dir := filepath.Join(root, registryDir)
	if err := checkSerialDir(dir); err != nil {
		return false, err
	}
	configured, err := readSerialConfig(dir)
	if err != nil {
		return false, err
	}
	path := filepath.Join(dir, registryFile)
	mode, err := serialRegistryMode(path)
	if err != nil {
		return false, err
	}
	v, err := readRegistry(path)
	if err != nil {
		return false, err
	}
	before := serializeRegistry(v)
	if err := applyRegistrySerial(v, serial); err != nil {
		return false, err
	}
	after := serializeRegistry(v)
	registryChanged := !bytes.Equal(before, after)
	if err := commitSerialOverride(dir, configured, serial, after, mode, registryChanged, writeFileAtomicMode); err != nil {
		return false, err
	}
	return configured != serial || registryChanged, nil
}

// The injected writer permits offline tests of the second-write failure. Config first
// also repairs a process/host interruption on the next refresh. Ordinary write errors
// roll the config back; no two-file atomicity can be promised across a power loss.
func commitSerialOverride(dir, configured, serial string, registry []byte, mode os.FileMode, registryChanged bool,
	write func(string, []byte, os.FileMode) error) error {
	configPath := filepath.Join(dir, serialConfigFile)
	configChanged := configured != serial
	if configChanged {
		if err := write(configPath, []byte(serial+"\n"), 0o600); err != nil {
			return err
		}
	}
	if !registryChanged {
		return nil
	}
	if err := write(filepath.Join(dir, registryFile), registry, mode); err != nil {
		if configChanged {
			var rollbackErr error
			if configured == "" {
				rollbackErr = os.Remove(configPath)
			} else {
				rollbackErr = write(configPath, []byte(configured+"\n"), 0o600)
			}
			if rollbackErr != nil {
				return fmt.Errorf("registry write failed: %w; serial config rollback failed: %v (refresh will reapply the stored selection)", err, rollbackErr)
			}
		}
		return err
	}
	return nil
}
