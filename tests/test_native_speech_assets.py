#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise native speech errors using a supplied, local model bundle."""

import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


def main():
    binary = Path(sys.argv[1]).resolve()
    assets = Path(sys.argv[2]).resolve()
    root = Path(tempfile.mkdtemp(prefix="native-speech-errors.", dir="build")).resolve()
    config = json.loads((assets / "config.json").read_text())
    for name in ("model.safetensors", "tokenizer.json"):
        (root / name).symlink_to(assets / name)
    shutil.copyfile(assets / "alba.safetensors", root / "alba.safetensors")
    config_path = root / "config.json"

    def run(mode):
        subprocess.run([str(binary), str(config_path), str(root / "alba.safetensors"),
                        str(root), mode], check=True, timeout=120)

    no_eos = json.loads(json.dumps(config))
    no_eos["engine"]["eos_threshold"] = 1e30
    config_path.write_text(json.dumps(no_eos))
    run("eos-error")

    invalid = json.loads(json.dumps(config))
    invalid["engine"]["flow_lm"]["num_heads"] = 0
    config_path.write_text(json.dumps(invalid))
    run("load-error")
    config_path.write_text(json.dumps(config))
    original = (root / "alba.safetensors").read_bytes()
    length = struct.unpack("<Q", original[:8])[0]
    header = json.loads(original[8:8 + length])
    name = next(name for name in header if name.endswith("/cache"))
    first, last = header[name]["data_offsets"]
    header[name]["data_offsets"] = [first, last - 1]
    encoded = json.dumps(header).encode()
    (root / "alba.safetensors").write_bytes(
        struct.pack("<Q", len(encoded)) + encoded + original[8 + length:])
    run("load-error")
    print("Native speech error evidence:", root)


if __name__ == "__main__":
    main()
