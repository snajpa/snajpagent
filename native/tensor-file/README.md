<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Native tensor-file I/O

This first-party crate reads and writes the tensor-file interface used by the
speech engine's weight and preset consumers. Parsed views borrow their payload
bytes from the caller's buffer. Header validation checks names, scalar types,
shapes, offsets and complete payload coverage before returning any view.

Supported scalar types are `U8`, `F16`, `BF16`, `F32`, `I32` and `I64`. Scalars
and zero-sized tensors are supported. Other types and unknown tensor-header
fields are rejected. The exported surface is limited to the engine's consumers;
it is not a general replacement for another library's public API.

File serialization writes the header and each supplied view directly. Errors
can leave a partial output file. Callers publishing durable assets must write
to a temporary path and validate it before replacement.

The crate is GPL-2.0-only under the repository's `COPYING`. It contains no
implementation code from the Apache-2.0 tensor library. Native-engine wiring
and the complete runtime dependency audit remain part of voice integration.

To check tensor loading in the [resident speech library](../speech/README.md),
run the [library checks](../speech/README.md#build-and-check) and compare
[model load errors](../speech/README.md#model-files-and-errors).
