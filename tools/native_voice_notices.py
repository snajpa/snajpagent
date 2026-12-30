#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Collect notices for a target-filtered Cargo graph without fetching sources."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil


ROOT = Path(__file__).resolve().parents[1]
SUPPLEMENTS = ROOT / "native/speech/licenses"
FIRST_PARTY = {"snajpagent-toolbox", "snajpagent-speech",
               "snajpagent-speech-tokenizer", "snajpagent-tensor-file"}


def collect(metadata, destination):
    graph = json.loads(metadata.read_text())
    selected = {node["id"] for node in graph["resolve"]["nodes"]}
    available = {package["id"] for package in graph["packages"]}
    if graph["resolve"]["root"] not in selected or not selected.issubset(available):
        raise ValueError("incomplete resolved dependency graph")
    supplements = json.loads((SUPPLEMENTS / "sources.json").read_text())
    supplements = {item["package"]: item for item in supplements}
    destination.mkdir()
    records = []
    packages = sorted(graph["packages"], key=lambda item: (item["name"], item["version"]))
    for package in packages:
        if package["id"] not in selected:
            continue
        name = package["name"] + "-" + package["version"]
        if not re.fullmatch(r"[A-Za-z0-9._+-]+", name):
            raise ValueError("unsafe package name")
        root = Path(package["manifest_path"]).resolve().parent
        files = [path for path in root.iterdir() if path.is_file() and
                 path.name.lower().startswith(("license", "copying", "notice"))]
        if package.get("license_file"):
            files.append(root / package["license_file"])
        for path in files:
            if not path.resolve().is_relative_to(root):
                raise ValueError("license escapes package: " + name)
        if package["name"] in FIRST_PARTY:
            if package["license"] != "GPL-2.0-only" or not root.is_relative_to(ROOT):
                raise ValueError("first-party source binding differs: " + name)
            files.append(ROOT / "COPYING")
        if name in supplements:
            path = SUPPLEMENTS / (name + ".txt")
            if hashlib.sha256(path.read_bytes()).hexdigest() != supplements[name]["sha256"]:
                raise ValueError("supplement digest differs: " + name)
            files.append(path)
        if not files:
            raise ValueError("missing license text: " + name)
        output = destination / name
        output.mkdir()
        for path in sorted(set(files)):
            shutil.copyfile(path, output / path.name)
        records.append({"package": name, "license": package["license"],
                        "files": sorted(path.name for path in set(files)),
                        "supplement": supplements.get(name)})
    (destination / "index.json").write_text(json.dumps(records, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metadata", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    collect(args.metadata, args.destination)


if __name__ == "__main__":
    main()
