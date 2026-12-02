#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Regenerate the synthetic native VAD oracle with the official Silero 6.2 model.

Uses an explicitly supplied ONNX file, NumPy and ONNX Runtime. No downloads,
physical audio or private recordings. The ordinary C++ test needs none of these
Python dependencies. Keep its sample generator synchronized with this one.
"""

import hashlib
import math
from pathlib import Path
import sys

import numpy as np
import onnxruntime as ort


def reference(path):
    model_bytes = path.read_bytes()
    digest = hashlib.sha256(model_bytes).hexdigest()
    if digest != "1a153a22f4509e292a94e67d6f9b85e8deb25b4988682b7e174c65279d8788e3":
        raise ValueError("expected the pinned official Silero 6.2 ONNX model")
    options = ort.SessionOptions()
    options.intra_op_num_threads = 1
    options.inter_op_num_threads = 1
    model = ort.InferenceSession(model_bytes, providers=["CPUExecutionProvider"],
                                sess_options=options)
    pcm = []
    state = 0x5e21ad63
    for i in range(512 * 256 + 37):
        state ^= (state << 13) & 0xffffffff
        state ^= state >> 17
        state ^= (state << 5) & 0xffffffff
        noise = (state & 65535) - 32768
        block = i // 512
        phase = 2 * math.pi * (120 + block % 13 * 31) * i / 16000
        value = (0.4 * math.sin(phase) + 0.2 * math.sin(2.4 * phase) +
                 0.1 * noise / 32768) * (0, 30, 300, 3000)[(block // 16) % 4]
        pcm.append(round(value))
    data = np.array(pcm, dtype=np.float32) / np.float32(32768)
    context = np.zeros((1, 64), np.float32)
    recurrent = np.zeros((2, 1, 128), np.float32)
    probabilities = []
    for first in range(0, len(data), 512):
        chunk = data[first:first + 512]
        chunk = np.pad(chunk, (0, 512 - len(chunk))).reshape(1, -1)
        output, recurrent = model.run(None, {
            "input": np.concatenate((context, chunk), axis=1),
            "state": recurrent, "sr": np.array(16000, dtype=np.int64),
        })
        context = chunk[:, -64:].copy()
        probabilities.append(float(output[0, 0]))
    print("/* SPDX-License-Identifier: GPL-2.0-only */")
    print("/* Synthetic oracle from tools/native_vad_reference.py; no recorded audio.")
    print(" * Official Silero v6.2, commit be95df9152c0d7618fa1edfeb296fc3dae32376f.")
    print(f" * ONNX SHA256 {digest}")
    print(" * Graph contract: previous 64 samples + current 512; recurrent state retained.")
    print(" */")
    print("static const float reference[] = {")
    for first in range(0, len(probabilities), 5):
        values = probabilities[first:first + 5]
        print("    " + ", ".join(f"{value:.9e}f" for value in values) + ",")
    print("};")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: native_vad_reference.py SILERO_6_2_ONNX")
    reference(Path(sys.argv[1]))
