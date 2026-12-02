#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prepare or verify the pinned resident voice bundle without changing app config."""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import sys
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "native/voice-assets/manifest.json"


def relative_path(value):
    path = PurePosixPath(value)
    if ("\\" in value or path.is_absolute() or not path.parts or
            any(p in (".", "..") for p in path.parts)):
        raise ValueError("asset path must be relative and stay inside its directory")
    return path


def recipe():
    content = MANIFEST.read_bytes()
    document = json.loads(content)
    if document.get("format") != 1:
        raise ValueError("unsupported voice asset manifest")
    names = set()
    for item in document["files"]:
        name = relative_path(item["name"])
        if name in names or str(name) == "manifest.json":
            raise ValueError("duplicate or reserved asset name")
        names.add(name)
        if (type(item["bytes"]) is not int or item["bytes"] <= 0 or
                len(item["sha256"]) != 64 or
                any(c not in "0123456789abcdef" for c in item["sha256"])):
            raise ValueError("invalid asset length or digest")
        sources = [key for key in ("url", "local", "speech_path") if key in item]
        if len(sources) != 1:
            raise ValueError("asset must have exactly one source")
        if "local" in item:
            relative_path(item["local"])
        if "speech_path" in item:
            relative_path(item["speech_path"])
    return content, document


def verified(path, item):
    if path.is_symlink() or not path.is_file() or path.stat().st_size != item["bytes"]:
        raise ValueError("voice asset missing or wrong length: " + item["name"])
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
    if digest.hexdigest() != item["sha256"]:
        raise ValueError("voice asset digest differs: " + item["name"])


def copy_asset(source, output, item):
    digest = hashlib.sha256()
    count = 0
    for block in iter(lambda: source.read(1024 * 1024), b""):
        count += len(block)
        if count > item["bytes"]:
            raise ValueError("voice asset exceeds its pinned length: " + item["name"])
        output.write(block)
        digest.update(block)
    if count != item["bytes"] or digest.hexdigest() != item["sha256"]:
        raise ValueError("voice asset length or digest differs: " + item["name"])


def prepare(destination, source_directory=None):
    content, document = recipe()
    destination = Path(destination).absolute()
    if destination.exists() or destination.is_symlink():
        if (destination.is_symlink() or not destination.is_dir() or
                not (destination / "manifest.json").is_file() or
                (destination / "manifest.json").read_bytes() != content):
            raise ValueError("destination already exists without the matching complete manifest")
        expected = {"manifest.json"}
        for item in document["files"]:
            name = PurePosixPath(item["name"])
            expected.add(str(name))
            expected.update(str(parent) for parent in name.parents if parent.parts)
        for path in destination.rglob("*"):
            if path.is_symlink() or path.relative_to(destination).as_posix() not in expected:
                raise ValueError("unexpected file or symlink in voice bundle: " + str(path))
        for item in document["files"]:
            verified(destination / item["name"], item)
        return False
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.mkdir(mode=0o700)
    for item in document["files"]:
        target = destination / item["name"]
        target.parent.mkdir(parents=True, exist_ok=True)
        partial = target.with_name("." + target.name + ".part")
        cached = Path(source_directory) / item["name"] if source_directory else None
        if "local" in item:
            source = (ROOT / item["local"]).open("rb")
        elif cached is not None and cached.exists():
            source = cached.open("rb")
        else:
            url = item.get("url") or document["speech_base"] + "/" + item["speech_path"]
            source = urllib.request.urlopen(url, timeout=120)
        with source, partial.open("xb") as output:
            copy_asset(source, output, item)
        # The directory was exclusively created above. Refuse an unexpected file
        # rather than replacing it, including a concurrent writer's symlink.
        os.link(partial, target)
        partial.unlink()
    with (destination / "manifest.json").open("xb") as output:
        output.write(content)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="new bundle directory, or existing bundle to verify")
    parser.add_argument("--source", type=Path, help="reuse files from a local bundle after digest checks")
    args = parser.parse_args()
    try:
        created = prepare(args.directory, args.source)
    except (OSError, ValueError, KeyError) as error:
        print("Voice assets: " + str(error), file=sys.stderr)
        return 1
    print(("Prepared " if created else "Verified ") + str(args.directory.absolute()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
