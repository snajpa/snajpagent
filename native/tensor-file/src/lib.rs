// SPDX-License-Identifier: GPL-2.0-only
//! Tensor-file I/O for the native speech engine.
//!
//! The file has a little-endian u64 JSON-header length, a JSON object and a
//! contiguous tensor payload. Views borrow the original bytes. Only the scalar
//! types used by the speech dependencies are supported. This crate implements
//! the small interface those consumers use, not the upstream crate's full API.

use serde::de::{Error as _, MapAccess, Visitor};
use serde::{Deserialize, Deserializer, Serialize};
use std::borrow::Cow;
use std::collections::{BTreeMap, HashMap};
use std::fmt;
use std::io::Write;
use std::path::Path;

#[derive(Debug)]
pub struct SafeTensorError(String);

impl fmt::Display for SafeTensorError {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        out.write_str(&self.0)
    }
}

impl std::error::Error for SafeTensorError {}

impl From<std::io::Error> for SafeTensorError {
    fn from(error: std::io::Error) -> Self {
        Self(error.to_string())
    }
}

impl From<serde_json::Error> for SafeTensorError {
    fn from(error: serde_json::Error) -> Self {
        Self(error.to_string())
    }
}

type Result<T> = std::result::Result<T, SafeTensorError>;

fn invalid(message: &str) -> SafeTensorError {
    SafeTensorError(message.to_owned())
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[non_exhaustive]
pub enum Dtype {
    U8,
    F16,
    BF16,
    F32,
    I32,
    I64,
}

impl Dtype {
    pub fn size(self) -> usize {
        match self {
            Self::U8 => 1,
            Self::F16 | Self::BF16 => 2,
            Self::F32 | Self::I32 => 4,
            Self::I64 => 8,
        }
    }
}

fn byte_count(dtype: Dtype, shape: &[usize]) -> Result<usize> {
    if shape.contains(&0) {
        return Ok(0);
    }
    let mut count = 1usize;
    for &dimension in shape {
        count = count.checked_mul(dimension).ok_or_else(|| invalid("shape overflow"))?;
    }
    count.checked_mul(dtype.size()).ok_or_else(|| invalid("tensor size overflow"))
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Metadata {
    dtype: Dtype,
    shape: Vec<usize>,
    data_offsets: [usize; 2],
}

#[derive(Default)]
struct Header {
    tensors: BTreeMap<String, Metadata>,
    metadata: Option<HashMap<String, String>>,
}

impl<'de> Deserialize<'de> for Header {
    fn deserialize<D: Deserializer<'de>>(deserializer: D) -> std::result::Result<Self, D::Error> {
        struct HeaderVisitor;
        impl<'de> Visitor<'de> for HeaderVisitor {
            type Value = Header;

            fn expecting(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
                out.write_str("a tensor-header object")
            }

            fn visit_map<M: MapAccess<'de>>(self, mut map: M) -> std::result::Result<Header, M::Error> {
                let mut header = Header::default();
                while let Some(name) = map.next_key::<String>()? {
                    if name == "__metadata__" {
                        if header.metadata.is_some() {
                            return Err(M::Error::custom("duplicate metadata entry"));
                        }
                        header.metadata = Some(map.next_value()?);
                    } else {
                        if header.tensors.contains_key(&name) {
                            return Err(M::Error::custom("duplicate tensor name"));
                        }
                        header.tensors.insert(name, map.next_value()?);
                    }
                }
                Ok(header)
            }
        }
        deserializer.deserialize_map(HeaderVisitor)
    }
}

#[derive(Clone, Debug)]
pub struct TensorView<'data> {
    dtype: Dtype,
    shape: Vec<usize>,
    data: &'data [u8],
}

impl<'data> TensorView<'data> {
    pub fn new(dtype: Dtype, shape: Vec<usize>, data: &'data [u8]) -> Result<Self> {
        if byte_count(dtype, &shape)? != data.len() {
            return Err(invalid("shape and data length differ"));
        }
        Ok(Self { dtype, shape, data })
    }

    pub fn dtype(&self) -> Dtype {
        self.dtype
    }

    pub fn shape(&self) -> &[usize] {
        &self.shape
    }

    // The byte borrow survives this view and its parsed header, as required by
    // the engine's memory-mapped weight builder.
    pub fn data(&self) -> &'data [u8] {
        self.data
    }
}

pub struct SafeTensors<'data> {
    tensors: BTreeMap<String, TensorView<'data>>,
}

impl<'data> SafeTensors<'data> {
    pub fn deserialize(buffer: &'data [u8]) -> Result<Self> {
        let length: [u8; 8] = buffer.get(..8).ok_or_else(|| invalid("missing header length"))?
            .try_into().map_err(|_| invalid("missing header length"))?;
        let length = usize::try_from(u64::from_le_bytes(length))
            .map_err(|_| invalid("header length overflow"))?;
        let end = 8usize.checked_add(length).ok_or_else(|| invalid("header length overflow"))?;
        let bytes = buffer.get(8..end).ok_or_else(|| invalid("truncated header"))?;
        let header: Header = serde_json::from_slice(bytes)?;
        let payload = &buffer[end..];
        let mut spans = Vec::with_capacity(header.tensors.len());
        let mut tensors = BTreeMap::new();
        for (name, metadata) in header.tensors {
            let [first, last] = metadata.data_offsets;
            let data = payload.get(first..last).ok_or_else(|| invalid("invalid tensor offsets"))?;
            let view = TensorView::new(metadata.dtype, metadata.shape, data)?;
            spans.push((first, last));
            tensors.insert(name, view);
        }
        spans.sort_unstable();
        let mut next = 0usize;
        for (first, last) in spans {
            if first != next {
                return Err(invalid("tensor payload has a hole or overlap"));
            }
            next = last;
        }
        if next != payload.len() {
            return Err(invalid("tensor payload has unreferenced bytes"));
        }
        Ok(Self { tensors })
    }

    pub fn iter(&self) -> impl Iterator<Item = (&str, &TensorView<'data>)> {
        self.tensors.iter().map(|(name, tensor)| (name.as_str(), tensor))
    }

    pub fn tensor(&self, name: &str) -> Result<TensorView<'data>> {
        self.tensors.get(name).cloned().ok_or_else(|| invalid("tensor not found"))
    }
}

pub mod tensor {
    use super::*;

    pub use super::TensorView;

    pub trait View {
        fn dtype(&self) -> Dtype;
        fn shape(&self) -> &[usize];
        fn data(&self) -> Cow<'_, [u8]>;
        fn data_len(&self) -> usize;
    }

    impl View for TensorView<'_> {
        fn dtype(&self) -> Dtype {
            self.dtype
        }
        fn shape(&self) -> &[usize] {
            &self.shape
        }
        fn data(&self) -> Cow<'_, [u8]> {
            Cow::Borrowed(self.data)
        }
        fn data_len(&self) -> usize {
            self.data.len()
        }
    }

    struct Layout<V> {
        header: Vec<u8>,
        views: Vec<(V, usize)>,
        payload_len: usize,
    }

    fn layout<K: AsRef<str>, V: View>(
        views: impl IntoIterator<Item = (K, V)>,
        metadata: Option<HashMap<String, String>>,
    ) -> Result<Layout<V>> {
        let mut views: Vec<_> = views.into_iter()
            .map(|(name, view)| (name.as_ref().to_owned(), view)).collect();
        // Put wider scalars first. Contiguous payloads then retain natural
        // scalar alignment without padding between tensors.
        views.sort_by(|(a, av), (b, bv)| {
            bv.dtype().size().cmp(&av.dtype().size()).then_with(|| a.cmp(b))
        });
        let mut header = BTreeMap::new();
        if let Some(metadata) = metadata {
            let sorted: BTreeMap<_, _> = metadata.into_iter().collect();
            header.insert("__metadata__".to_owned(), serde_json::to_value(sorted)?);
        }
        let mut offset = 0usize;
        let mut payload = Vec::with_capacity(views.len());
        for (name, view) in views {
            if name == "__metadata__" || header.contains_key(&name) {
                return Err(invalid("duplicate or reserved tensor name"));
            }
            let length = byte_count(view.dtype(), view.shape())?;
            if length != view.data_len() {
                return Err(invalid("shape and data length differ"));
            }
            let end = offset.checked_add(length).ok_or_else(|| invalid("payload overflow"))?;
            let info = Metadata {
                dtype: view.dtype(),
                shape: view.shape().to_vec(),
                data_offsets: [offset, end],
            };
            header.insert(name, serde_json::to_value(info)?);
            payload.push((view, length));
            offset = end;
        }
        let mut header = serde_json::to_vec(&header)?;
        let padding = (8 - header.len() % 8) % 8;
        header.resize(header.len().checked_add(padding)
            .ok_or_else(|| invalid("header overflow"))?, b' ');
        Ok(Layout { header, views: payload, payload_len: offset })
    }

    fn write_layout<V: View>(writer: &mut impl Write, layout: &Layout<V>) -> Result<()> {
        let length = u64::try_from(layout.header.len()).map_err(|_| invalid("header overflow"))?;
        writer.write_all(&length.to_le_bytes())?;
        writer.write_all(&layout.header)?;
        for (view, length) in &layout.views {
            let data = view.data();
            if data.len() != *length {
                return Err(invalid("view changed its data length"));
            }
            writer.write_all(&data)?;
        }
        Ok(())
    }

    pub fn serialize<K: AsRef<str>, V: View>(
        views: impl IntoIterator<Item = (K, V)>,
        metadata: Option<HashMap<String, String>>,
    ) -> Result<Vec<u8>> {
        let layout = layout(views, metadata)?;
        let length = 8usize.checked_add(layout.header.len())
            .and_then(|n| n.checked_add(layout.payload_len))
            .ok_or_else(|| invalid("file size overflow"))?;
        let mut bytes = Vec::with_capacity(length);
        write_layout(&mut bytes, &layout)?;
        Ok(bytes)
    }

    pub fn serialize_to_file<K: AsRef<str>, V: View>(
        views: impl IntoIterator<Item = (K, V)>,
        metadata: Option<HashMap<String, String>>,
        path: &Path,
    ) -> Result<()> {
        let layout = layout(views, metadata)?;
        let mut file = std::fs::File::create(path)?;
        write_layout(&mut file, &layout)
    }
}
