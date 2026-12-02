<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Resident voice asset notices

This bundle contains public model files, the Alba preset, a local configuration
and license notices. `manifest.json` records each file's size, SHA-256 digest and
source. The preparation command copies or downloads the published model files
unchanged.

| Asset | Attribution | License |
|---|---|---|
| Whisper small, multilingual recognition | OpenAI; GGML conversion published by Georgi Gerganov | MIT; `licenses/Whisper-MIT.txt` |
| Silero VAD 6.2.0 | Silero Team; GGML conversion published by ggml-org | MIT; `licenses/Silero-MIT.txt` |
| Pocket TTS English October 2026 model and tokenizer | Kyutai | CC BY 4.0; `licenses/CC-BY-4.0.txt` |
| Precomputed Alba voice state | Kyutai; source voice acted by Alba MacKenna | CC BY 4.0; `licenses/CC-BY-4.0.txt` |
| Local JSON configuration and bundle metadata | snajpagent contributors; configuration adapted from Pocket TTS | GPL-2.0-only; `licenses/Application-GPL-2.0.txt`. Upstream permission: `licenses/Pocket-TTS-MIT.txt` |

The speech model, tokenizer and preset come from the same immutable checkpoint
directory. The local configuration adapts the upstream architecture to the C
library's JSON loader. This bundle selects English speech and the Alba preset.

## Source records

- [Whisper GGML models](https://huggingface.co/ggerganov/whisper.cpp/tree/5359861c739e955e79d9a303bcbc70fb988958b1)
- [Silero GGML models](https://huggingface.co/ggml-org/whisper-vad/tree/9ffd54a1e1ee413ddf265af9913beaf518d1639b)
- [Pocket TTS model card](https://huggingface.co/kyutai/pocket-tts-without-voice-cloning/blob/a7056f505a4a8ca72d8b5fb1440071d6f1a35739/README.md), including the publisher's usage guidance
- [Alba source recording and voice licensing](https://huggingface.co/kyutai/tts-voices/blob/323332d33f997de8394f24a193e1a76df720e01a/README.md#alba-mackenna)
- [Upstream English configuration](https://github.com/kyutai-labs/pocket-tts/blob/d64f7e03af12124a74219ded34dddc18e58c02ee/pocket_tts/config/english_2026-10.yaml)
- [Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/)

The application and numerical libraries have separate source notices in
`native/speech/NOTICE.md` and the binary package's dependency inventory.
