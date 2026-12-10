// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"fmt"
	"github.com/blacktop/go-plist"
	"os"
	"path/filepath"
	"reflect"
	"strings"
)

var desktopServices = map[string]bool{
	"com.apple.dasd":        true,
	"com.apple.chronod":     true,
	"com.apple.PosterBoard": true,
	// Duet obtains scheduling context through these Mach services.
	"com.apple.coreduetd":           false,
	"com.apple.duetexpertd":         false,
	"com.apple.contextstored":       false,
	"com.apple.UserEventAgent-Aqua": true,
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
func restoreDesktopJobs(root string, populated bool) error {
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
	available := map[string]bool{}
	changes, err := restoreDesktopDomain(jobs, origJobs, available, populated)
	if err != nil {
		return err
	}
	if agents, ok := orig["LaunchAgents"].(map[string]any); ok {
		active, _ := cache["LaunchAgents"].(map[string]any)
		if active == nil {
			active = map[string]any{}
		}
		n, err := restoreDesktopDomain(active, agents, available, populated)
		if err != nil {
			return err
		}
		if n > 0 {
			cache["LaunchAgents"] = active
			changes += n
		}
	}
	from, _ := orig["AppExtensions"].(map[string]any)
	to, _ := cache["AppExtensions"].(map[string]any)
	for key, original := range from {
		// Several firmware versions place the native extension inside its host
		// application or a private framework rather than in ExtensionKit/Extensions.
		name := filepath.Base(key)
		isPoster := false
		for _, known := range desktopPosters {
			if name == known {
				isPoster = true
				break
			}
		}
		if !isPoster && !(strings.HasSuffix(name, ".appex") &&
			(strings.HasPrefix(key, "/Applications/GradientPoster.app/") || strings.HasPrefix(key, "/Applications/WeatherPosterApp.app/"))) {
			continue
		}
		if to == nil {
			to = map[string]any{}
			cache["AppExtensions"] = to
		}
		if _, exists := to[key]; !exists {
			to[key] = original
			fmt.Printf("desktop: restored wallpaper extension registration %s\n", key)
			changes++
		}
	}
	if changes > 0 {
		if err := replaceDesktopPlist(path, cache, format); err != nil {
			return err
		}
	}
	enabled := 0
	for _, name := range []string{"disabled.plist", "disabled.501.plist"} {
		p := filepath.Join(root, "private/var/db/com.apple.xpc.launchd", name)
		d, format, err := desktopPlist(p)
		if os.IsNotExist(err) {
			continue
		}
		if err != nil {
			return err
		}
		n := 0
		for label := range available {
			if flag, ok := d[label].(bool); ok && flag {
				delete(d, label)
				n++
			}
		}
		if n > 0 {
			if err = replaceDesktopPlist(p, d, format); err != nil {
				return err
			}
			enabled += n
		}
	}
	fmt.Printf("desktop: original jobs %v; restored %d cache entries or triggers, enabled %d services\n", available, changes, enabled)
	return restoreDesktopPosters(root)
}

// Only adjust a firmware-declared wallpaper creation task, and only while its
// descriptor store is empty. Keep the task's interval and existing custom rules.
func configureWallpaperActivity(id string, original any, group map[string]any, populated bool) bool {
	name := strings.ToLower(id)
	init := false
	for _, hint := range []string{"populat", "initial", "bootstrap", "migrat", "default", "descriptor"} {
		if strings.Contains(name, hint) {
			init = true
			break
		}
	}
	if !init || !(strings.Contains(name, "poster") || strings.Contains(name, "wallpaper")) {
		return false
	}
	base, ok := original.(map[string]any)
	if !ok {
		return false
	}
	startup := make(map[string]any, len(base)+2)
	for k, v := range base {
		startup[k] = v
	}
	startup["AllowBattery"] = true
	startup["RequireScreenSleep"] = false
	if _, exists := base["Delay"]; exists {
		startup["Delay"] = uint64(0)
	}
	current := group[id]
	if !populated && reflect.DeepEqual(current, base) && !reflect.DeepEqual(current, startup) {
		group[id] = startup
		return true
	}
	if populated && reflect.DeepEqual(current, startup) && !reflect.DeepEqual(current, base) {
		group[id] = base
		return true
	}
	return false
}

func restoreDesktopDomain(jobs, origJobs map[string]any, available map[string]bool, populated bool) (int, error) {
	changes := 0
	for key, raw := range origJobs {
		source, ok := raw.(map[string]any)
		if !ok {
			continue
		}
		label, _ := source["Label"].(string)
		eager, needed := desktopServices[label]
		posterEvents := make(map[string]any)
		events, _ := source["LaunchEvents"].(map[string]any)
		for stream, raw := range events {
			entries, _ := raw.(map[string]any)
			selected := make(map[string]any)
			for id, rule := range entries {
				name := strings.ToLower(id)
				if strings.Contains(name, "posterboard") || strings.Contains(name, "wallpaper") || strings.HasPrefix(name, "com.apple.poster.") {
					selected[id] = rule
				}
			}
			if len(selected) > 0 {
				posterEvents[stream] = selected
			}
		}
		if !needed && len(posterEvents) == 0 {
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
			if !eager && len(posterEvents) > 0 {
				source["LaunchEvents"] = posterEvents
			}
			jobs[key] = source
			target = source
			changes++
		}
		job, ok := target.(map[string]any)
		if !ok || job["Label"] != label {
			return 0, fmt.Errorf("desktop: invalid job %s", key)
		}
		if label == "com.apple.PosterBoard" {
			env, _ := job["EnvironmentVariables"].(map[string]any)
			if env == nil {
				env = map[string]any{}
				job["EnvironmentVariables"] = env
			}
			if _, configured := env["OS_ACTIVITY_DT_MODE"]; !configured {
				env["OS_ACTIVITY_DT_MODE"] = "1"
				changes++
			}
		}
		if eager && job["LaunchEvents"] == nil && source["LaunchEvents"] != nil {
			job["LaunchEvents"] = source["LaunchEvents"]
			changes++
		}
		for stream, raw := range posterEvents {
			active, _ := job["LaunchEvents"].(map[string]any)
			if active == nil {
				active = map[string]any{}
				job["LaunchEvents"] = active
			}
			group, _ := active[stream].(map[string]any)
			if group == nil {
				group = map[string]any{}
				active[stream] = group
			}
			for id, rule := range raw.(map[string]any) {
				if _, exists := group[id]; !exists {
					group[id] = rule
					changes++
				}
				if stream == "com.apple.xpc.activity" && configureWallpaperActivity(id, rule, group, populated) {
					changes++
					fmt.Printf("desktop: wallpaper activity %s in %s, store populated=%t\n", id, label, populated)
				}
			}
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
	return changes, nil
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
