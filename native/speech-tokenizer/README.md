<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Native speech tokenizer

This crate implements the selected speech model's Unigram vocabulary, space-marker
processing, four special tokens and UTF-8 byte fallback. It reads the model's JSON
asset and rejects other tokenizer pipelines. It does not normalize Unicode,
collapse whitespace, change case or add sentence-boundary tokens.

Encoding chooses the highest-scoring complete segmentation within each space-delimited
part. Decoding skips the four special tokens. An invalid contiguous byte-token run
produces one replacement character per byte, matching the selected model's decoder.
Unknown token IDs are skipped. Neither operation changes the vocabulary or scores.

`cargo test --locked --manifest-path native/speech-tokenizer/Cargo.toml` runs
synthetic-vocabulary tests without model assets or network access. The native speech
integration must also compare the selected asset's token IDs and generated audio
against its pinned reference before changing the tokenizer asset.

The implementation is GPL-2.0-only under the repository's `COPYING`. It contains no
implementation code from the reference tokenizer or SentencePiece libraries.

To check tokenization in the [resident speech library](../speech/README.md),
run the [library checks](../speech/README.md#build-and-check) and compare
[model load errors](../speech/README.md#model-files-and-errors).
