// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

// Entirely synthetic fixtures: no firmware, device operations, or Apple credentials.
func serialFixture(serial string) *regNode {
	return &regNode{name: "Root", class: "IORegistryEntry", planes: 3, id: 10,
		props: vDict{{"unknown-root", vDict{{"u32", vU32(7)}, {"u64", vNum(9)}, {"bool", vBool(true)}}}},
		children: []*regNode{
			{name: "FIXTUREBOARD", class: "AppleARMPE", chain: []string{"AppleARMPE", "IOPlatformExpert"}, planes: 1, id: 11,
				props: vDict{{"IOPlatformSerialNumber", vStr(serial)}, {"IOPlatformUUID", vStr("FIXTURE-UUID-UNCHANGED")},
					{"model", vData("FixtureDevice1,1\x00")}, {"custom", vArray{vStr("keep"), vData{1, 2, 0}}}},
				children: []*regNode{{name: "service", class: "FixtureService", planes: 1, id: 13,
					props: vDict{{"serial-number", vData("UNRELATED-SERVICE\x00")}, {"UUID", vStr("VOLUME-UUID-UNCHANGED")}}}}},
			{name: "device-tree", class: "IOService", planes: 2, id: 12,
				props: vDict{{"name", vData("device-tree\x00")}, {"serial-number", vData(serial + "\x00")},
					{"mlb-serial-number", vData("FIXTURE-MLB-UNCHANGED\x00")}, {"unique-chip-id", vData{1, 3, 5, 7}},
					{"model", vData("FixtureDevice1,1\x00")}, {"compatible", vData("FIXTUREBOARD\x00")}},
				children: []*regNode{{name: "chosen", class: "IOService", planes: 2, id: 14,
					props: vDict{{"serial-number", vData(serial + "\x00")}, {"untouched", vU32(42)}}}}},
		}}
}

func writeSerialFixture(t *testing.T) (string, string) {
	t.Helper()
	root := t.TempDir()
	dir := filepath.Join(root, registryDir)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	for name, b := range map[string][]byte{
		registryFile:  serializeRegistry(nodeValue(serialFixture("LEGACY000001"))),
		registryStamp: []byte(registryVersion), identityFile: []byte("machine=FixtureDevice1,1\n"),
	} {
		if err := os.WriteFile(filepath.Join(dir, name), b, 0o600); err != nil {
			t.Fatal(err)
		}
	}
	return root, dir
}

type serialFileState struct {
	Data string
	Mode fs.FileMode
	Time int64
}

func serialSnapshot(t *testing.T, root string) map[string]serialFileState {
	t.Helper()
	out := map[string]serialFileState{}
	if err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() {
			return nil
		}
		info, err := d.Info()
		if err != nil {
			return err
		}
		b, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		out[path] = serialFileState{string(b), info.Mode(), info.ModTime().UnixNano()}
		return nil
	}); err != nil {
		t.Fatal(err)
	}
	return out
}

func TestSerialNarrowUpdateAndIdempotence(t *testing.T) {
	root, dir := writeSerialFixture(t)
	before := serialSnapshot(t, root)
	if changed, err := setRegistrySerial(root, "IDROID000042"); err != nil || !changed {
		t.Fatalf("set: changed=%v, err=%v", changed, err)
	}
	got, err := os.ReadFile(filepath.Join(dir, registryFile))
	if err != nil {
		t.Fatal(err)
	}
	want := serializeRegistry(nodeValue(serialFixture("IDROID000042")))
	if !bytes.Equal(got, want) {
		t.Fatal("narrow update changed something other than the two serial property kinds")
	}
	after := serialSnapshot(t, root)
	for path, state := range before {
		if filepath.Base(path) != registryFile && after[path] != state {
			t.Fatalf("narrow update changed %s", path)
		}
	}
	if state := after[filepath.Join(dir, registryFile)]; state.Mode.Perm() != 0o600 {
		t.Fatalf("registry mode changed to %o", state.Mode.Perm())
	}
	if state := after[filepath.Join(dir, serialConfigFile)]; state.Data != "IDROID000042\n" || state.Mode.Perm() != 0o600 {
		t.Fatalf("config = %+v", state)
	}
	if changed, err := setRegistrySerial(root, "IDROID000042"); err != nil || changed {
		t.Fatalf("second set: changed=%v, err=%v", changed, err)
	}
	if !reflect.DeepEqual(after, serialSnapshot(t, root)) {
		t.Fatal("idempotent update wrote a file")
	}
	if changed, err := refreshRegistry(root, ""); err != nil || changed {
		t.Fatalf("legacy root refresh: changed=%v, err=%v", changed, err)
	}
	if !reflect.DeepEqual(after, serialSnapshot(t, root)) {
		t.Fatal("current legacy refresh wrote a file")
	}
}

func TestSerialValidationDoesNotWrite(t *testing.T) {
	for _, serial := range []string{defaultSerialNumber, "12345678", strings.Repeat("A", 32)} {
		if err := validateSerialNumber(serial); err != nil {
			t.Fatalf("valid %q: %v", serial, err)
		}
	}
	root, _ := writeSerialFixture(t)
	before := serialSnapshot(t, root)
	for _, serial := range []string{"", "SHORT01", strings.Repeat("A", 33), "idroid000001", "IDROID 00001", "IDROID-00001",
		"../IDROID0001", "IDROID00001\x00", "IDROID00001\n", "IDROID00001\r", "IDROID00001中"} {
		if changed, err := setRegistrySerial(root, serial); err == nil || changed {
			t.Errorf("invalid %q: changed=%v, err=%v", serial, changed, err)
		}
		if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
			t.Fatalf("invalid serial %q modified files", serial)
		}
	}
	missing := filepath.Join(t.TempDir(), "must-not-create")
	if _, err := setRegistrySerial(missing, "bad"); err == nil {
		t.Fatal("invalid serial accepted for nonexistent root")
	}
	if _, err := os.Lstat(missing); !os.IsNotExist(err) {
		t.Fatalf("invalid serial created a root: %v", err)
	}
}

func TestSerialCLI(t *testing.T) {
	root, dir := writeSerialFixture(t)
	for _, args := range [][]string{
		{"-serial", "IDROID000001"}, {"-root", root, "-serial", ""},
		{"-root", root, "-serial", "IDROID000001", "-serial-default"},
		{"-root", root, "-serial-default", "-camera"}, {"-root", root, "-serial-default", "TREE"},
	} {
		before := serialSnapshot(t, root)
		if err := registryCmd(args); err == nil {
			t.Fatalf("invalid command accepted: %v", args)
		}
		if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
			t.Fatalf("invalid command wrote files: %v", args)
		}
	}
	if err := registryCmd([]string{"-root", root, "-serial-default"}); err != nil {
		t.Fatal(err)
	}
	if got, err := readSerialConfig(dir); err != nil || got != defaultSerialNumber {
		t.Fatalf("default config = %q, %v", got, err)
	}
	if err := registryCmd([]string{"-root", root, "-serial", "IDROID000099"}); err != nil {
		t.Fatal(err)
	}
	if got, err := readSerialConfig(dir); err != nil || got != "IDROID000099" {
		t.Fatalf("explicit config = %q, %v", got, err)
	}
}

func TestSerialUnconfiguredLegacyRootIsUnchanged(t *testing.T) {
	root, _ := writeSerialFixture(t)
	before := serialSnapshot(t, root)
	if changed, err := refreshRegistry(root, ""); err != nil || changed {
		t.Fatalf("unconfigured refresh: changed=%v, err=%v", changed, err)
	}
	if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
		t.Fatal("unconfigured current legacy root was changed")
	}
}

func assertRegistrySerial(t *testing.T, path, want string) {
	t.Helper()
	v, err := readRegistry(path)
	if err != nil {
		t.Fatal(err)
	}
	_, children, _ := registryNodes(v)
	platforms, trees := 0, 0
	for _, child := range children {
		node, props, _, planes, err := serialNode(child)
		if err != nil {
			t.Fatal(err)
		}
		class, _ := node.get("class")
		if class == vStr("AppleARMPE") {
			got, _ := props.get("IOPlatformSerialNumber")
			if got != vStr(want) {
				t.Fatalf("platform serial = %v, want %q", got, want)
			}
			platforms++
		}
		if planes&2 != 0 {
			got, _ := props.get("serial-number")
			data, ok := got.(vData)
			if !ok || !bytes.Equal(data, []byte(want+"\x00")) {
				t.Fatalf("tree serial = %v, want data %q", got, want+"\x00")
			}
			trees++
		}
	}
	if platforms != 1 || trees != 1 {
		t.Fatalf("serial targets: platforms=%d trees=%d", platforms, trees)
	}
}

func TestSerialRefreshRetainsOverride(t *testing.T) {
	root := t.TempDir()
	dir := filepath.Join(root, registryDir)
	tree := filepath.Join(t.TempDir(), "DeviceTree")
	if err := os.WriteFile(tree, tinyTree(), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := installRegistry(root, tree); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, registryFile)
	assertRegistrySerial(t, path, defaultSerialNumber)
	if _, err := setRegistrySerial(root, "IDROID000123"); err != nil {
		t.Fatal(err)
	}
	kept, _ := os.ReadFile(filepath.Join(dir, registryTree))
	for _, mode := range []string{"stale", "missing", "corrupt", "reinstall"} {
		t.Run(mode, func(t *testing.T) {
			switch mode {
			case "stale":
				if err := os.WriteFile(filepath.Join(dir, registryStamp), []byte("0\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			case "missing":
				if err := os.Remove(path); err != nil {
					t.Fatal(err)
				}
			case "corrupt":
				if err := os.WriteFile(path, make([]byte, 100), 0o644); err != nil {
					t.Fatal(err)
				}
			}
			if mode == "reinstall" {
				if err := installRegistry(root, tree); err != nil {
					t.Fatal(err)
				}
			} else if changed, err := refreshRegistry(root, ""); err != nil || !changed {
				t.Fatalf("refresh %s: changed=%v, err=%v", mode, changed, err)
			}
			assertRegistrySerial(t, path, "IDROID000123")
			if got, _ := os.ReadFile(filepath.Join(dir, registryTree)); !bytes.Equal(got, kept) {
				t.Fatal("serial refresh changed the retained DeviceTree")
			}
			before := serialSnapshot(t, root)
			if changed, err := refreshRegistry(root, ""); err != nil || changed {
				t.Fatalf("repeat refresh: changed=%v, err=%v", changed, err)
			}
			if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
				t.Fatal("repeat refresh wrote a file")
			}
		})
	}
}

func TestSerialRefreshRepairsInterruptedCommitAndLegacyMigration(t *testing.T) {
	for _, stamp := range []string{registryVersion, "2\n"} {
		t.Run(fmt.Sprintf("stamp-%q", stamp), func(t *testing.T) {
			root, dir := writeSerialFixture(t)
			if err := os.WriteFile(filepath.Join(dir, serialConfigFile), []byte("IDROID000456\n"), 0o600); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(filepath.Join(dir, registryStamp), []byte(stamp), 0o600); err != nil {
				t.Fatal(err)
			}
			if changed, err := refreshRegistry(root, ""); err != nil || !changed {
				t.Fatalf("refresh: changed=%v, err=%v", changed, err)
			}
			assertRegistrySerial(t, filepath.Join(dir, registryFile), "IDROID000456")
		})
	}
}

func TestSerialInvalidConfigDoesNotWrite(t *testing.T) {
	for _, config := range []string{"", "IDROID000001", "IDROID000001\nEXTRA\n", "idroid000001\n", strings.Repeat("A", 33) + "\n"} {
		t.Run(fmt.Sprintf("config-%q", config), func(t *testing.T) {
			root, dir := writeSerialFixture(t)
			if err := os.WriteFile(filepath.Join(dir, serialConfigFile), []byte(config), 0o600); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(filepath.Join(dir, registryStamp), []byte("2\n"), 0o600); err != nil {
				t.Fatal(err)
			}
			before := serialSnapshot(t, root)
			if _, err := setRegistrySerial(root, defaultSerialNumber); err == nil {
				t.Fatal("set accepted invalid existing config")
			}
			if _, err := refreshRegistry(root, ""); err == nil {
				t.Fatal("refresh accepted invalid existing config")
			}
			if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
				t.Fatal("invalid config changed files")
			}
		})
	}
}

func TestSerialRejectsLinksAndPublicConfig(t *testing.T) {
	for _, target := range []string{serialConfigFile, registryFile, "directory", "public-config"} {
		t.Run(target, func(t *testing.T) {
			root, dir := writeSerialFixture(t)
			outside := filepath.Join(t.TempDir(), "outside")
			if err := os.WriteFile(outside, []byte("IDROID000001\n"), 0o600); err != nil {
				t.Fatal(err)
			}
			switch target {
			case "public-config":
				if err := os.WriteFile(filepath.Join(dir, serialConfigFile), []byte("IDROID000001\n"), 0o644); err != nil {
					t.Fatal(err)
				}
			case "directory":
				linkRoot := filepath.Join(t.TempDir(), "root-link")
				if err := os.Symlink(root, linkRoot); err != nil {
					t.Skipf("symlink unsupported: %v", err)
				}
				root = linkRoot
			default:
				path := filepath.Join(dir, target)
				if err := os.Remove(path); err != nil && !os.IsNotExist(err) {
					t.Fatal(err)
				}
				if err := os.Symlink(outside, path); err != nil {
					t.Skipf("symlink unsupported: %v", err)
				}
			}
			if _, err := setRegistrySerial(root, "IDROID000099"); err == nil {
				t.Fatal("unsafe path/config accepted")
			}
			if got, _ := os.ReadFile(outside); string(got) != "IDROID000001\n" {
				t.Fatal("unsafe override changed the outside file")
			}
		})
	}
}

func TestSerialMalformedRegistryDoesNotWrite(t *testing.T) {
	for _, kind := range []string{"truncated", "missing-platform", "duplicate-platform", "wrong-tree-type", "duplicate-property"} {
		t.Run(kind, func(t *testing.T) {
			root, dir := writeSerialFixture(t)
			reg := serialFixture("LEGACY000001")
			switch kind {
			case "missing-platform":
				reg.children = reg.children[1:]
			case "duplicate-platform":
				reg.children = append(reg.children, reg.children[0])
			case "wrong-tree-type":
				reg.children[1].props.set("serial-number", vStr("LEGACY000001"))
			case "duplicate-property":
				reg.children[1].props = append(reg.children[1].props, kv{"serial-number", vData("LEGACY000001\x00")})
			}
			b := serializeRegistry(nodeValue(reg))
			if kind == "truncated" {
				b = b[:len(b)-5]
			}
			if err := os.WriteFile(filepath.Join(dir, registryFile), b, 0o600); err != nil {
				t.Fatal(err)
			}
			before := serialSnapshot(t, root)
			if _, err := setRegistrySerial(root, defaultSerialNumber); err == nil {
				t.Fatal("malformed registry accepted")
			}
			if !reflect.DeepEqual(before, serialSnapshot(t, root)) {
				t.Fatal("malformed registry update wrote files")
			}
		})
	}
}

func TestSerialCommitRollsBackConfigOnRegistryWriteFailure(t *testing.T) {
	for _, configured := range []string{"", "IDROID000001"} {
		t.Run(fmt.Sprintf("existing-%q", configured), func(t *testing.T) {
			_, dir := writeSerialFixture(t)
			path := filepath.Join(dir, serialConfigFile)
			if configured != "" {
				if err := os.WriteFile(path, []byte(configured+"\n"), 0o600); err != nil {
					t.Fatal(err)
				}
			}
			before, _ := os.ReadFile(filepath.Join(dir, registryFile))
			failure := errors.New("fixture registry write failed")
			writer := func(path string, b []byte, mode os.FileMode) error {
				if filepath.Base(path) == registryFile {
					return failure
				}
				return writeFileAtomicMode(path, b, mode)
			}
			if err := commitSerialOverride(dir, configured, "IDROID000999", []byte("unused"), 0o600, true, writer); !errors.Is(err, failure) {
				t.Fatalf("commit failure = %v", err)
			}
			if got, err := readSerialConfig(dir); err != nil || got != configured {
				t.Fatalf("rollback config = %q, %v", got, err)
			}
			if configured == "" {
				if _, err := os.Lstat(path); !os.IsNotExist(err) {
					t.Fatalf("new config was not removed: %v", err)
				}
			}
			if got, _ := os.ReadFile(filepath.Join(dir, registryFile)); !bytes.Equal(got, before) {
				t.Fatal("failed commit modified registry")
			}
		})
	}
}

func TestSerialGenerationKeepsDeviceTypes(t *testing.T) {
	for _, model := range []string{phoneModel, "Watch7,1", "iPad14,1", "MacBookAir10,1"} {
		t.Run(model, func(t *testing.T) {
			root := t.TempDir()
			dir := filepath.Join(root, registryDir)
			if err := os.MkdirAll(dir, 0o755); err != nil {
				t.Fatal(err)
			}
			dt := &dtNode{props: []dtProp{{name: "name", value: []byte("device-tree\x00")},
				{name: "model", value: []byte(model + "\x00")}, {name: "serial-number", value: []byte("IGNORED-INPUT-SERIAL\x00")}}}
			if err := writeRegistry(dir, dt, nil); err != nil {
				t.Fatal(err)
			}
			assertRegistrySerial(t, filepath.Join(dir, registryFile), defaultSerialNumber)
			stamp, err := os.ReadFile(filepath.Join(dir, registryStamp))
			if err != nil || string(stamp) != stampFor(dt) {
				t.Fatalf("device stamp = %q, %v", stamp, err)
			}
			v, err := readRegistry(filepath.Join(dir, registryFile))
			if err != nil {
				t.Fatal(err)
			}
			_, children, _ := registryNodes(v)
			found := false
			for _, child := range children {
				node, props, _, _, err := serialNode(child)
				if err != nil {
					t.Fatal(err)
				}
				class, _ := node.get("class")
				if class != vStr("AppleARMPE") {
					continue
				}
				got, _ := props.get("model")
				if data, ok := got.(vData); !ok || cstr(data) != model {
					t.Fatalf("model changed: %v, want %s", got, model)
				}
				found = true
			}
			if !found {
				t.Fatal("no platform expert")
			}
			if _, err := setRegistrySerial(root, "IDROID000321"); err != nil {
				t.Fatal(err)
			}
			if err := writeRegistry(dir, dt, nil); err != nil {
				t.Fatal(err)
			}
			assertRegistrySerial(t, filepath.Join(dir, registryFile), "IDROID000321")
		})
	}
}
