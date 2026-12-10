// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestEnsureOwnJobs(t *testing.T) {
	root := t.TempDir()
	xpc := filepath.Join(root, "System/Library/xpc")
	if err := os.MkdirAll(xpc, 0o755); err != nil {
		t.Fatal(err)
	}
	cache := filepath.Join(xpc, "launchd.plist")
	firmware := map[string]any{"Label": "com.apple.lsd", "Program": "/usr/libexec/lsd"}
	if err := writePlist(cache, map[string]any{"LaunchDaemons": map[string]any{
		"/System/Library/LaunchDaemons/com.apple.lsd.plist": firmware}}); err != nil {
		t.Fatal(err)
	}
	if err := ensureOwnJobs(root); err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(cache)
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	lds := doc["LaunchDaemons"].(map[string]any)
	if !reflect.DeepEqual(lds[installerJobKey], installerJob()) {
		t.Errorf("installer job = %#v", lds[installerJobKey])
	}
	if !reflect.DeepEqual(lds["/System/Library/LaunchDaemons/com.apple.lsd.plist"], firmware) {
		t.Errorf("firmware job changed: %#v", lds["/System/Library/LaunchDaemons/com.apple.lsd.plist"])
	}

	// Once there, the cache is left as it is.
	st, _ := os.Stat(cache)
	if err := os.Chtimes(cache, st.ModTime().Add(-3600e9), st.ModTime().Add(-3600e9)); err != nil {
		t.Fatal(err)
	}
	before, _ := os.Stat(cache)
	if err := ensureOwnJobs(root); err != nil {
		t.Fatal(err)
	}
	after, _ := os.Stat(cache)
	if !after.ModTime().Equal(before.ModTime()) {
		t.Error("the cache was written again")
	}
}

func TestEnsureOwnJobsNoCache(t *testing.T) {
	if err := ensureOwnJobs(t.TempDir()); err != nil {
		t.Fatal(err)
	}
}

func TestRestoreInstalledDesktop(t *testing.T) {
	root := t.TempDir()
	cache := filepath.Join(root, "System/Library/xpc/launchd.plist")
	disabled := filepath.Join(root, "private/var/db/com.apple.xpc.launchd/disabled.plist")
	for _, p := range []string{cache, disabled} {
		if err := os.MkdirAll(filepath.Dir(p), 0755); err != nil {
			t.Fatal(err)
		}
	}
	const ext = "/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex"
	staged := filepath.Join(root, "private/var/staged_system_apps/.pruned")
	for _, dir := range []string{filepath.Join(staged, "GradientPoster.app"), filepath.Join(staged, "WeatherPosterApp.app"), filepath.Join(root, "Applications/WeatherPosterApp.app")} {
		if err := os.MkdirAll(dir, 0755); err != nil {
			t.Fatal(err)
		}
	}
	for p, d := range map[string]map[string]any{
		cache + ".orig": {"LaunchDaemons": map[string]any{"D": map[string]any{"Label": "com.apple.dasd", "LaunchEvents": map[string]any{"ev": true}}, "C": map[string]any{"Label": "com.apple.chronod", "RunAtLoad": true}, "H": map[string]any{"Label": "com.apple.healthd", "MachServices": map[string]any{"test.healthd": true}, "RunAtLoad": true, "KeepAlive": true}, "X": map[string]any{"Label": "disabled.other"}}, "AppExtensions": map[string]any{ext: "photo", "unrelated": "other"}},
		cache:           {"LaunchDaemons": map[string]any{"D": map[string]any{"Label": "com.apple.dasd", "Program": "custom"}, "customJob": "present"}, "AppExtensions": map[string]any{"custom": "other"}},
		disabled:        {"com.apple.chronod": true, "com.apple.dasd": true, "other": true},
	} {
		if err := writePlist(p, d); err != nil {
			t.Fatal(err)
		}
	}
	if err := gpuDisplay(root); err != nil {
		t.Fatal(err)
	}
	doc, _, err := desktopPlist(cache)
	if err != nil {
		t.Fatal(err)
	}
	jobs := doc["LaunchDaemons"].(map[string]any)
	if len(jobs) != 4 || jobs["customJob"] != "present" || jobs["C"].(map[string]any)["RunAtLoad"] != true {
		t.Fatal(jobs)
	}
	provider := jobs["H"].(map[string]any)
	if provider["MachServices"] == nil || provider["RunAtLoad"] != nil || provider["KeepAlive"] != nil {
		t.Fatal(provider)
	}
	for _, dir := range []string{filepath.Join(root, "Applications/GradientPoster.app"), filepath.Join(staged, "WeatherPosterApp.app")} {
		if _, err := os.Stat(dir); err != nil {
			t.Fatal(err)
		}
	}
	job := jobs["D"].(map[string]any)
	if job["Program"] != "custom" || job["LaunchEvents"] == nil {
		t.Fatal(job)
	}
	if !reflect.DeepEqual(doc["AppExtensions"], map[string]any{ext: "photo", "custom": "other"}) {
		t.Fatal(doc)
	}
	dis, _, err := desktopPlist(disabled)
	if err != nil || !reflect.DeepEqual(dis, map[string]any{"other": true}) {
		t.Fatal(dis, err)
	}
	before, _ := os.Stat(cache)
	if err := gpuDisplay(root); err != nil {
		t.Fatal(err)
	}
	after, _ := os.Stat(cache)
	if !os.SameFile(before, after) {
		t.Fatal("rewrote a current cache")
	}
	if err := os.WriteFile(cache, []byte("broken"), 0644); err != nil {
		t.Fatal(err)
	}
	if err := gpuDisplay(root); err == nil {
		t.Fatal("expected invalid cache to fail")
	}
	b, _ := os.ReadFile(cache)
	if string(b) != "broken" {
		t.Fatal("overwrote invalid cache")
	}
}

func TestWallpaperTasksAcrossUserDomains(t *testing.T) {
	root := t.TempDir()
	cache := filepath.Join(root, "System/Library/xpc/launchd.plist")
	mobile := filepath.Join(root, "private/var/db/com.apple.xpc.launchd/disabled.501.plist")
	for _, p := range []string{cache, mobile} {
		if err := os.MkdirAll(filepath.Dir(p), 0755); err != nil {
			t.Fatal(err)
		}
	}
	original := map[string]any{"Label": "com.apple.activity.source", "MachServices": map[string]any{"registered": true},
		"LaunchEvents": map[string]any{"com.apple.xpc.activity": map[string]any{"com.apple.PosterBoard.populate": map[string]any{"Priority": "Maintenance"}, "unrelated.activity": true}}}
	for p, v := range map[string]map[string]any{
		cache + ".orig": {"LaunchDaemons": map[string]any{"source": original, "duet": map[string]any{"Label": "com.apple.coreduetd", "MachServices": map[string]any{"duet": true}, "KeepAlive": true}}},
		cache:           {"LaunchDaemons": map[string]any{"source": map[string]any{"Label": "com.apple.activity.source", "LaunchEvents": map[string]any{"com.apple.xpc.activity": map[string]any{"existing": true}}}}},
		mobile:          {"com.apple.coreduetd": true, "custom.user.service": true},
	} {
		if err := writePlist(p, v); err != nil {
			t.Fatal(err)
		}
	}
	if err := restoreDesktopJobs(root, false); err != nil {
		t.Fatal(err)
	}
	doc, _, _ := desktopPlist(cache)
	jobs := doc["LaunchDaemons"].(map[string]any)
	actual := jobs["source"].(map[string]any)["LaunchEvents"].(map[string]any)["com.apple.xpc.activity"].(map[string]any)
	if len(actual) != 2 || actual["existing"] != true || actual["com.apple.PosterBoard.populate"] == nil || jobs["duet"].(map[string]any)["KeepAlive"] != nil {
		t.Fatal(jobs)
	}
	d, _, _ := desktopPlist(mobile)
	if len(d) != 1 || d["custom.user.service"] != true {
		t.Fatal(d)
	}
}

func TestWallpaperActivityFirstRunAndRestoredSchedule(t *testing.T) {
	root := t.TempDir()
	cache := filepath.Join(root, "System/Library/xpc/launchd.plist")
	if err := os.MkdirAll(filepath.Dir(cache), 0755); err != nil {
		t.Fatal(err)
	}
	const id = "com.apple.PosterBoard.populate"
	job := func(rules map[string]any) map[string]any {
		return map[string]any{"Label": "com.apple.PosterBoard", "LaunchEvents": map[string]any{"com.apple.xpc.activity": rules}}
	}
	base := map[string]any{"Priority": "Maintenance", "Delay": uint64(123), "RequireScreenSleep": true}
	orig := map[string]any{"LaunchDaemons": map[string]any{}, "LaunchAgents": map[string]any{"poster": job(map[string]any{id: base, "other": true})}}
	active := map[string]any{"LaunchDaemons": map[string]any{}, "LaunchAgents": map[string]any{"poster": job(map[string]any{"custom": true})}}
	if err := writePlist(cache+".orig", orig); err != nil {
		t.Fatal(err)
	}
	if err := writePlist(cache, active); err != nil {
		t.Fatal(err)
	}
	for _, populated := range []bool{false, false, true, true} {
		if err := restoreDesktopJobs(root, populated); err != nil {
			t.Fatal(err)
		}
		doc, _, err := desktopPlist(cache)
		if err != nil {
			t.Fatal(err)
		}
		rules := doc["LaunchAgents"].(map[string]any)["poster"].(map[string]any)["LaunchEvents"].(map[string]any)["com.apple.xpc.activity"].(map[string]any)
		rule := rules[id].(map[string]any)
		if rules["custom"] != true || rule["Priority"] != "Maintenance" || rule["RequireScreenSleep"] != populated {
			t.Fatal(rules)
		}
		if populated {
			if _, ok := rule["AllowBattery"]; ok || rule["Delay"] != uint64(123) {
				t.Fatal(rule)
			}
		} else if rule["AllowBattery"] != true || rule["Delay"] != uint64(0) {
			t.Fatal(rule)
		}
	}
}
