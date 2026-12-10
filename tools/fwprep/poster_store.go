// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"strings"

	"github.com/blacktop/go-plist"
)

// Inspect PosterBoard's own data container, whose UUID and schema vary across installs.
// The service owns every descriptor and cached image. Only create its standard support
// directory if MCM has already assigned the container and the directory is absent.
func posterStores(root string, prepare bool, out io.Writer) error {
	_, err := scanPosterStores(root, prepare, out)
	return err
}

func scanPosterStores(root string, prepare bool, out io.Writer) (bool, error) {
	guest, err := os.OpenRoot(root)
	if err != nil {
		return false, err
	}
	defer guest.Close()
	count := 0
	populated := false
	for _, base := range []string{"private/var/mobile/Containers/Data/Application", "private/var/mobile/Containers/Data/InternalDaemon", "private/var/containers/Data/InternalDaemon", "private/var/containers/Data/System"} {
		entries, err := fs.ReadDir(guest.FS(), base)
		if err != nil {
			continue
		}
		for _, entry := range entries {
			if !entry.IsDir() {
				continue
			}
			folder := path.Join(base, entry.Name())
			raw, err := guest.ReadFile(path.Join(folder, ".com.apple.mobile_container_manager.metadata.plist"))
			if err != nil {
				continue
			}
			var metadata map[string]any
			if _, err = plist.Unmarshal(raw, &metadata); err != nil {
				continue
			}
			id, _ := metadata["MCMMetadataIdentifier"].(string)
			if !strings.EqualFold(id, "com.apple.PosterBoard") {
				continue
			}
			container, err := guest.OpenRoot(folder)
			if err != nil {
				return false, err
			}
			count++
			var usable bool
			usable, err = inspectPosterContainer(container, prepare, out)
			populated = populated || usable
			container.Close()
			if err != nil {
				return false, err
			}
		}
	}
	fmt.Fprintf(out, "PosterBoard data containers found: %d\n", count)
	return populated, nil
}

func inspectPosterContainer(c *os.Root, prepare bool, out io.Writer) (bool, error) {
	const support = "Library/Application Support"
	if prepare {
		if err := c.MkdirAll(support, 0755); err != nil {
			return false, err
		}
	}
	stores, descriptors, renders := 0, 0, 0
	configured := false
	err := fs.WalkDir(c.FS(), ".", func(name string, d fs.DirEntry, err error) error {
		if err != nil {
			if os.IsNotExist(err) {
				return nil
			}
			return err
		}
		if d.Type()&os.ModeSymlink != 0 {
			return nil
		}
		if d.IsDir() && (name == "tmp" || strings.Count(name, "/") > 18) {
			return fs.SkipDir
		}
		if d.IsDir() && d.Name() == "PRBPosterExtensionDataStore" {
			stores++
			fmt.Fprintf(out, "Firmware store at %s\n", name)
		}
		if !strings.Contains(name, "/PRBPosterExtensionDataStore/") || d.IsDir() {
			return nil
		}
		subpath := strings.ToLower(name)
		if d.Type().IsRegular() && (strings.Contains(subpath, "/descriptors/") || strings.Contains(subpath, "/configurations/")) {
			fi, err := d.Info()
			if err != nil {
				return err
			}
			if fi.Size() > 0 {
				configured = true
				if strings.Contains(subpath, "/descriptors/") {
					descriptors++
				}
			}
		}
		switch strings.ToLower(path.Ext(name)) {
		case ".heic", ".caar", ".cpbitmap", ".png", ".jpg", ".jpeg":
			renders++
		}
		return nil
	})
	fmt.Fprintf(out, "PosterBoard stores=%d descriptor files=%d image resources in store=%d\n", stores, descriptors, renders)
	return configured, err
}
