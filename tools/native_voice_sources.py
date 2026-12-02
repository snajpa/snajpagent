#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prepare pinned native speech sources without changing Cargo's registry."""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import shutil
import tarfile
import tempfile
import urllib.request


ROOT = Path(__file__).resolve().parents[1]
DESTINATION = ROOT / "build/native-voice-deps"
SOURCES = {
    "ptts": {
        "url": "https://codeload.github.com/gradium-ai/xn-ptts/tar.gz/"
               "7efa26973f81bba42cf2ace8da2c1eb9b605d54d",
        "sha256": "0738ab30df9669b02d3497866f6fc3cae9c383a371e5b0736714face3bf746f9",
        "prefix": "xn-ptts-7efa26973f81bba42cf2ace8da2c1eb9b605d54d",
    },
    "xn": {
        "url": "https://static.crates.io/crates/xn/xn-0.2.11.crate",
        "sha256": "0f0498e2301d24e347fd391df00eda2d33b2529e9b32e1ba9ce215cfc5f1fd36",
        "prefix": "xn-0.2.11",
    },
}


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def unpack(archive, destination, specification):
    if digest(archive) != specification["sha256"]:
        raise ValueError("native source archive digest differs")
    with tarfile.open(archive) as source:
        members = source.getmembers()
        names = set()
        for member in members:
            path = PurePosixPath(member.name)
            if (path.is_absolute() or ".." in path.parts or not path.parts or
                    path.parts[0] != specification["prefix"] or
                    not (member.isdir() or member.isfile() or member.issym())):
                raise ValueError("unsupported native source archive entry")
            if path in names:
                raise ValueError("duplicate native source archive entry")
            names.add(path)
            if member.issym():
                target = PurePosixPath(posixpath.normpath(
                    str(path.parent / member.linkname)))
                if (target.is_absolute() or target.parts[0] != specification["prefix"] or
                        not source.getmember(str(target)).isfile()):
                    raise ValueError("native archive link does not name an internal file")
        destination.mkdir()
        for member in members:
            relative = PurePosixPath(member.name).parts[1:]
            path = destination.joinpath(*relative)
            if member.isdir():
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            content_member = member
            if member.issym():
                target = posixpath.normpath(str(PurePosixPath(member.name).parent /
                                              member.linkname))
                content_member = source.getmember(target)
            with source.extractfile(content_member) as content, path.open("xb") as output:
                shutil.copyfileobj(content, output)
            path.chmod(0o755 if content_member.mode & 0o111 else 0o644)


def replace_once(path, old, new):
    text = path.read_text()
    if text.count(old) != 1:
        raise ValueError("native dependency manifest differs: " + str(path))
    path.write_text(text.replace(old, new))


def patch_manifests(directory):
    tensor = '../../../native/tensor-file'
    replace_once(directory / "ptts/Cargo.toml", 'safetensors = "0.7.0"',
                 'safetensors = { package = "snajpagent-tensor-file", '
                 'version = "=0.0.0", path = "' + tensor + '" }')
    replace_once(directory / "ptts/Cargo.toml", 'xn = "0.2.11"',
                 'xn = { path = "../xn" }')
    replace_once(directory / "xn/Cargo.toml",
                 '[dependencies.safetensors]\nversion = "0.7"',
                 '[dependencies.safetensors]\npackage = "snajpagent-tensor-file"\n'
                 'version = "=0.0.0"\npath = "' + tensor + '"')


def prepare(archives):
    recipe = {"sources": SOURCES, "script_sha256": digest(Path(__file__))}
    stamp = DESTINATION / "prepared.json"
    if DESTINATION.exists():
        if not stamp.is_file() or json.loads(stamp.read_text()).get("recipe") != recipe:
            raise ValueError("native dependency directory belongs to another preparation")
        saved = json.loads(stamp.read_text())
        for name, expected in saved["manifests"].items():
            if digest(DESTINATION / name) != expected:
                raise ValueError("prepared native dependency manifest changed: " + name)
        return
    DESTINATION.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".native-voice-", dir=DESTINATION.parent) as temp:
        temp = Path(temp)
        tree = temp / "sources"
        tree.mkdir()
        for name, specification in SOURCES.items():
            archive = archives.get(name)
            if archive is None:
                archive = temp / (name + ".archive")
                with urllib.request.urlopen(specification["url"], timeout=120) as source:
                    with archive.open("xb") as output:
                        shutil.copyfileobj(source, output)
            unpack(archive, tree / name, specification)
        patch_manifests(tree)
        manifests = {name: digest(tree / name)
                     for name in ("ptts/Cargo.toml", "xn/Cargo.toml")}
        (tree / "prepared.json").write_text(json.dumps({
            "recipe": recipe, "manifests": manifests,
        }, indent=2) + "\n")
        os.rename(tree, DESTINATION)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ptts-archive", type=Path)
    parser.add_argument("--xn-archive", type=Path)
    args = parser.parse_args()
    prepare({name: path for name, path in
             (("ptts", args.ptts_archive), ("xn", args.xn_archive)) if path is not None})
    print(DESTINATION)


if __name__ == "__main__":
    main()
