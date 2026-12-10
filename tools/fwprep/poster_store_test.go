// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestRepairAndInspectPosterContainer(t *testing.T) {
	root := t.TempDir()
	base := filepath.Join(root, "private/var/mobile/Containers/Data/Application")
	for _, id := range []string{"com.apple.PosterBoard", "com.example.Other"} {
		p := filepath.Join(base, id)
		if err := os.MkdirAll(p, 0755); err != nil {
			t.Fatal(err)
		}
		if err := writePlist(filepath.Join(p, ".com.apple.mobile_container_manager.metadata.plist"), map[string]any{"MCMMetadataIdentifier": id}); err != nil {
			t.Fatal(err)
		}
	}
	var out bytes.Buffer
	if err := posterStores(root, false, &out); err != nil {
		t.Fatal(err)
	}
	p := filepath.Join(base, "com.apple.PosterBoard", "Library", "Application Support")
	if _, err := os.Stat(p); !os.IsNotExist(err) {
		t.Fatal("read-only status created storage")
	}
	if err := posterStores(root, true, &out); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(p); err != nil {
		t.Fatal(err)
	}
	descriptor := filepath.Join(p, "PRBPosterExtensionDataStore", "64", "Extensions", "id", "descriptors", "chosen.plist")
	if err := os.MkdirAll(filepath.Dir(descriptor), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(descriptor, []byte("keep"), 0600); err != nil {
		t.Fatal(err)
	}
	out.Reset()
	if err := posterStores(root, true, &out); err != nil {
		t.Fatal(err)
	}
	b, err := os.ReadFile(descriptor)
	if err != nil || string(b) != "keep" || !strings.Contains(out.String(), "stores=1 descriptor files=1") {
		t.Fatalf("%s %s %v", b, out.String(), err)
	}
	if _, err = os.Stat(filepath.Join(base, "com.example.Other", "Library")); !os.IsNotExist(err) {
		t.Fatal("unrelated container modified")
	}
}
