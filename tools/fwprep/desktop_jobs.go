// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"fmt"
	"github.com/blacktop/go-plist"
	"os"
	"path/filepath"
)

var desktopServices = map[string]bool{
	"com.apple.dasd":        true,
	"com.apple.chronod":     true,
	"com.apple.PosterBoard": true,
	// Widget extension processes ask these services on demand through launchd.
	"com.apple.assistantd":         false,
	"com.apple.mobileassetd":       false,
	"com.apple.healthd":            false,
	"com.apple.fitcore":            false,
	"com.apple.ScreenTimeAgent":    false,
	"com.apple.UsageTrackingAgent": false,
	"com.apple.passd":              false,
}

var desktopPosters = []string{
	"LegacyPoster.appex", "LoadingPoster.appex", "NullPoster.appex",
	"MercuryPosterExtension.appex", "PhotosPosterProvider.appex", "CollectionsPoster.appex",
	"DynamicBackgroundPosterExtension.appex", "GradientBackgroundPosterExtension.appex",
}

func desktopPlist(path string) (map[string]any, int, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, 0, err
	}
	var doc map[string]any
	format, err := plist.Unmarshal(raw, &doc)
	if err == nil && doc == nil {
		err = fmt.Errorf("missing dictionary in %s", path)
	}
	return doc, format, err
}

func replaceDesktopPlist(path string, doc map[string]any, format int) error {
	data, err := plist.Marshal(doc, format)
	if err != nil {
		return err
	}
	info, err := os.Stat(path)
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(path), ".desktop-")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if _, err = tmp.Write(data); err == nil {
		err = tmp.Chmod(info.Mode().Perm())
	}
	cerr := tmp.Close()
	if err != nil {
		return err
	}
	if cerr != nil {
		return cerr
	}
	return os.Rename(tmp.Name(), path)
}

// Recover only entries the desktop needs from the matching firmware's backup.
// The active cache may also contain custom jobs and per-installation changes.
func restoreDesktopJobs(root string) error {
	path := filepath.Join(root, "System/Library/xpc/launchd.plist")
	orig, _, err := desktopPlist(path + ".orig")
	if os.IsNotExist(err) {
		fmt.Println("desktop: firmware cache backup absent")
		return restoreDesktopPosters(root)
	}
	if err != nil {
		return err
	}
	cache, format, err := desktopPlist(path)
	if err != nil {
		return err
	}
	jobs, ok := cache["LaunchDaemons"].(map[string]any)
	origJobs, origOK := orig["LaunchDaemons"].(map[string]any)
	if !ok || !origOK {
		return fmt.Errorf("desktop: invalid LaunchDaemons table")
	}
	changes := 0
	available := map[string]bool{}
	for key, raw := range origJobs {
		source, ok := raw.(map[string]any)
		if !ok {
			continue
		}
		label, _ := source["Label"].(string)
		eager, needed := desktopServices[label]
		if !needed {
			continue
		}
		available[label] = true
		target, exists := jobs[key]
		if !exists {
			if !eager && source["MachServices"] != nil {
				delete(source, "RunAtLoad")
				delete(source, "KeepAlive")
				delete(source, "LaunchEvents")
			}
			jobs[key] = source
			changes++
			continue
		}
		job, ok := target.(map[string]any)
		if !ok || job["Label"] != label {
			return fmt.Errorf("desktop: invalid job %s", key)
		}
		if !eager {
			continue
		}
		for _, k := range []string{"RunAtLoad", "KeepAlive", "LaunchEvents"} {
			if _, exists := job[k]; !exists {
				if v, ok := source[k]; ok {
					job[k] = v
					changes++
				}
			}
		}
	}
	from, _ := orig["AppExtensions"].(map[string]any)
	to, _ := cache["AppExtensions"].(map[string]any)
	for _, name := range desktopPosters {
		key := "/System/Library/ExtensionKit/Extensions/" + name
		if v, ok := from[key]; ok {
			if to == nil {
				return fmt.Errorf("desktop: missing AppExtensions table")
			}
			if _, exists := to[key]; !exists {
				to[key] = v
				changes++
			}
		}
	}
	if changes > 0 {
		if err := replaceDesktopPlist(path, cache, format); err != nil {
			return err
		}
	}
	disabledPath := filepath.Join(root, "private/var/db/com.apple.xpc.launchd/disabled.plist")
	d, format, err := desktopPlist(disabledPath)
	if err != nil && !os.IsNotExist(err) {
		return err
	}
	enabled := 0
	for label := range available {
		if flag, ok := d[label].(bool); ok && flag {
			delete(d, label)
			enabled++
		}
	}
	if enabled > 0 {
		if err := replaceDesktopPlist(disabledPath, d, format); err != nil {
			return err
		}
	}
	fmt.Printf("desktop: original jobs %v; restored %d cache entries or triggers, enabled %d services\n", available, changes, enabled)
	return restoreDesktopPosters(root)
}

func restoreDesktopPosters(root string) error {
	for _, app := range []string{"GradientPoster.app", "WeatherPosterApp.app"} {
		hidden := filepath.Join(root, "private/var/staged_system_apps/.pruned", app)
		dest := filepath.Join(root, "Applications", app)
		if _, err := os.Lstat(dest); err == nil {
			continue
		} else if !os.IsNotExist(err) {
			return err
		}
		if info, err := os.Lstat(hidden); os.IsNotExist(err) {
			continue
		} else if err != nil {
			return err
		} else if !info.IsDir() {
			continue
		}
		if err := os.MkdirAll(filepath.Dir(dest), 0755); err != nil {
			return err
		}
		if err := os.Rename(hidden, dest); err != nil {
			return err
		}
		fmt.Printf("desktop: restored firmware poster %s\n", app)
	}
	return nil
}
