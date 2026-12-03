#!/usr/bin/env python3
"""Write the Scoop manifest for a release.

usage: update_scoop.py bucket/floatflux.json VERSION SHA256_WIN64 SHA256_WIN32 OWNER/REPO"""
import json
import sys

path, version, h64, h32, repo = sys.argv[1:6]
base = f"https://github.com/{repo}/releases/download"
manifest = {
    "version": version,
    "description": "Lossless audio compressor for 32-bit float and integer PCM (WavPack alternative)",
    "homepage": f"https://github.com/{repo}",
    "license": "MIT",
    "architecture": {
        "64bit": {"url": f"{base}/v{version}/floatflux-{version}-win64.zip", "hash": h64},
        "32bit": {"url": f"{base}/v{version}/floatflux-{version}-win32.zip", "hash": h32},
    },
    "bin": "ffx.exe",
    "notes": f"foobar2000 component: download foo_input_ffx-{version}.fb2k-component from {base.rsplit('/', 1)[0]}/tag/v{version}",
    "checkver": "github",
    "autoupdate": {
        "architecture": {
            "64bit": {"url": f"{base}/v$version/floatflux-$version-win64.zip"},
            "32bit": {"url": f"{base}/v$version/floatflux-$version-win32.zip"},
        },
        "hash": {"url": "$baseurl/SHA256SUMS.txt"},
    },
}
with open(path, "w", newline="\n") as f:
    json.dump(manifest, f, indent=4)
    f.write("\n")
