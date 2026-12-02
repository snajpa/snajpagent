<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Native speech source notices

The application adapter is distributed under GPL-2.0-only. `model.rs`, `text.rs`
and `rng.rs` include adapted portions of the MIT-licensed native helpers from
`kyutai-labs/pocket-tts`, revision
`d64f7e03af12124a74219ded34dddc18e58c02ee`. Their upstream permission notice is
retained in `LICENSE.upstream`.

The numerical engine is fetched separately at build time:

| Source | Pin | Selected license |
|---|---|---|
| `gradium-ai/xn-ptts` | `7efa26973f81bba42cf2ace8da2c1eb9b605d54d` | MIT offering |
| `xn` crate | `0.2.11` | MIT offering |

The source preparation script verifies the two archive hashes and preserves their
license files. It changes tensor dependencies to `native/tensor-file`, and the
adapter uses `native/speech-tokenizer`. The Apache-only reference tensor and
tokenizer implementations are not part of this runtime dependency path.

`Cargo.lock` records the remaining Rust dependencies. Their notices, along with
model and preset asset notices, belong in any distributed binary package. This
source notice does not replace that package inventory.
