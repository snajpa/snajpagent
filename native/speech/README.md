<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Resident speech library

This library loads one local model and preset, then streams mono PCM through the
C interface in `src/speech_native.h`. It owns no audio device or model conversation.
The caller supplies text, retains any output needed after interruption, and owns
the generation thread and callback lifetime.

[Build and check](#build-and-check) the library first. For playback, trace the
[application owner](#application-owner) and [voice interface](../../design/voice-interface.md).
For a load error, check [model files](#model-files-and-errors), the
[tokenizer](../speech-tokenizer/README.md) and [tensor reader](../tensor-file/README.md).
Distribution covers [library](NOTICE.md) and [asset](../voice-assets/NOTICE.md) notices.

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

Prepare the pinned bundle from a source checkout:

```sh
python3 tools/native_voice_assets.py "$HOME/.local/share/snajpagent/voice-english-2026-10"
```

The command downloads about 714 MB of public model data and includes configuration,
source records and license notices. It selects multilingual Whisper small,
Silero VAD 6.2.0 and English Pocket TTS with Alba. Speech weights, tokenizer and
preset share one immutable checkpoint directory. A compatible tensor shape alone
does not establish that a cached voice state belongs to the selected weights.

The destination must be new or an intact bundle with the matching manifest.
Repeating the command verifies every file and rejects unexpected files or symlinks.
`--source /path/to/another/bundle` reuses matching local files; a wrong digest
fails rather than substituting or overwriting them. A failed preparation retains
its partial files without a completion manifest. Use a new destination and the
failed directory as `--source` to reuse completed files. The command changes no
application configuration and opens no audio device.

For a file-only media check, use the bundle's `speech` subdirectory:

```sh
make native-speech-media-check \
  NATIVE_SPEECH_ASSETS="$HOME/.local/share/snajpagent/voice-english-2026-10/speech"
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
Apply `nix/whisper-abort-scheduler.patch`, `nix/whisper-vad-context.patch` and
`nix/whisper-no-speech.patch` before a custom build; portable recipes apply them.
They forward cancellation through the computation scheduler and supply the
speech detector's preceding input samples across streaming calls.
`make native-recognition-check` uses the same
`WHISPER_CFLAGS`, `WHISPER_LIBS` and `RESIDENT_VOICE_ASSETS` settings to verify
cancellation before encoder completion, recognition-context reuse and speech
detector probabilities against the pinned model's reference implementation, plus
fresh start-of-transcription probabilities against independent decoder calls.
The detector test uses generated tones and noise, including repeated resets and
a partial final window. It needs no recording or external provider. Its committed
reference values can be regenerated with `tools/native_vad_reference.py`, an
explicitly supplied official Silero 6.2 ONNX file, NumPy and ONNX Runtime.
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
It also runs `resident-transcription-check`, which covers the explicit
`provider_transcription=true` setting with a local HTTP transcription fixture.
The checks cover complete idle-prefixed uploads, including a question after
400 seconds of silence, corrections, cancellation,
empty or malformed responses, HTTP errors, secret filtering and work-result delivery.
Provider snapshots use the existing linked FLAC encoder. `tests/test_audio_flac`
checks decoded PCM identity, the encoded-byte bound, cancellation and invalid input;
the normal `make check` target runs it without model assets or physical audio.
Run that target separately with the same build and asset settings for a focused check.
The portable Linux x86-64 and macOS 11 Intel, Apple Silicon and universal recipes
include resident voice support. Other portable targets retain their existing voice
backends. These builds use the pinned Rust toolchain, locked offline Cargo sources
and static Whisper libraries. Model files and runtime selection remain explicit.

Each target's Nix output retains speech dependency notices under
`share/snajpagent`; the universal output includes both architecture inventories.
Release staging carries this directory in a matching notices archive. Keep it with
distributed binaries. See `design/voice-interface.md` for qualification limits.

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
