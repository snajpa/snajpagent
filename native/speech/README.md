<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Resident speech library

This library loads one local model and preset, then streams mono PCM through the
C interface in `src/speech_native.h`. It owns no audio device or model conversation.
The caller supplies text, retains any output needed after interruption, and owns
the generation thread and callback lifetime.

Each utterance consumes one request. Cancellation can precede generation or arrive
while it runs. The caller must release a blocked sink and join generation before
freeing either handle. A failed or cancelled generation can have a partial prefix;
only the zero return code establishes end-of-speech completion. A model permits
one generation at a time.

## Build and check

Use a Rust toolchain supporting edition 2024 and the dependencies in `Cargo.lock`.
The following targets prepare pinned public engine sources under `build/`, verify
their archive hashes and change only their dependency manifests to use the
repository's tensor I/O. Cargo's registry remains unchanged.

```sh
make native-speech
make native-speech-check
```

`make check` runs the source-preparation fixture tests without fetching models or
requiring Rust. The native targets are opt-in during resident-owner integration;
building the library does not select it for `/voice`.

For a file-only media check, provide a prepared directory containing `config.json`,
`model.safetensors`, `tokenizer.json` and the public `alba.safetensors` preset:

```sh
make native-speech-media-check NATIVE_SPEECH_ASSETS=/absolute/path/to/model
```

This check writes synthetic PCM under a printed `build/native-speech-check.*`
directory. It exercises persistent generation, concurrent cancellation, request
reuse, invalid text, a failed sink and generation after failure. It opens no
microphone or playback device. The application owner and asset installation are
separate integration work.

## Model files and errors

`config.json` contains the pinned engine architecture and text preparation options.
The loader uses the model and tokenizer in that same directory and an explicit
preset path. The tokenizer must match the model vocabulary. Presets hold a cached
transformer state, with dimensions and offsets validated against the loaded model.
Weights and presets are read-only; the library neither downloads nor rewrites them.

The pipeline uses a direct producer/decoder handoff. A blocked callback retains at
most the decoder's current frame and the producer's next frame. Generation stops
with an error if its model-derived frame budget expires without EOS. The library
does not provide word timestamps or infer which words a person heard.

See `NOTICE.md` for source provenance and upstream license selections. Model and
voice assets have their own licensing and installation requirements.
