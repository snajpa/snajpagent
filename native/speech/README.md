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

Initialization preserves the caller's process environment, including on failure.
The numerical engine reads its worker configuration at first use; speech creation
does not rewrite `RAYON_NUM_THREADS` or impose a separate worker count.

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
microphone or playback device.
It also reports model-load time, time to the first PCM callback, generation time
and generated audio duration. These measurements use an unpaced file consumer;
they do not measure device delivery or hearing.

## Application owner

The experimental resident owner is built with `WITH_RESIDENT_VOICE=1` and
`WITH_AUDIO_DEVICE=1`. It also links Whisper; use `WHISPER_CFLAGS` and
`WHISPER_LIBS` when the dependency is not available through `pkg-config`. The
current consumer uses Whisper revision `79b11911d9d38c4be2fc7dc8b4efeff3324c090f`.
The normal application selects this path only when `[audio] conversation_model`
and `voice_assets` are set as described in the manual.

The complete voice bundle contains `ggml-small.bin`, `ggml-silero.bin` and the
speech files above under a `speech/` subdirectory. With that local bundle, run:

```sh
make WITH_AUDIO_DEVICE=1 WITH_RESIDENT_VOICE=1 resident-voice-check \
  RESIDENT_VOICE_ASSETS=/absolute/path/to/voice-bundle
```

The check generates synthetic input and uses local HTTP fixtures for the voice
and working models. It runs the actual CLI, scheduler and file audio device,
retaining its journals and PCM under `build/`. It makes no external provider calls.
Asset installation and portable package integration
remain under development; see `design/voice-interface.md` for current scope.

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
