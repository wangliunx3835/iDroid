#!/usr/bin/env python3
"""Fetch the pinned arm64 PanVK ICD used only by PrismGuest's K60 Ultra renderer."""
import hashlib
from pathlib import Path
import shutil
import sys
import tempfile
import urllib.request

URL = ("https://github.com/zenithblue-oss/panvk-kbase-android/releases/download/"
       "panvk-kbase-v26.3.1/libvulkan_panfrost-android-aarch64.so")
SHA256 = "62c2b3f98ca987d5ab50b6f01e2d2c1c5b3ee995fe93666aa5da9415f65c3348"


def digest(path):
    with path.open("rb") as stream:
        sha = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(block)
        return sha.hexdigest()


def main():
    cache = Path("build/gpu/drivers/libvulkan_panfrost.so")
    if not cache.exists() or digest(cache) != SHA256:
        cache.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache.parent) as tmp:
            fresh = Path(tmp) / cache.name
            with urllib.request.urlopen(URL, timeout=90) as source, fresh.open("wb") as dest:
                shutil.copyfileobj(source, dest)
            if digest(fresh) != SHA256:
                raise SystemExit("PanVK driver SHA-256 mismatch")
            fresh.replace(cache)
    shutil.copyfile(cache, Path(sys.argv[1]) / cache.name)


if __name__ == "__main__":
    main()
