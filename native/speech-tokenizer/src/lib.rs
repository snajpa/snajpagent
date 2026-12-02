// SPDX-License-Identifier: GPL-2.0-only
//! Unigram tokenization for the selected native speech model.

use serde_json::{json, Value};
use std::collections::HashMap;
use std::fmt;
use std::path::Path;

#[derive(Debug)]
pub struct Error(String);

impl fmt::Display for Error {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        out.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

type Result<T> = std::result::Result<T, Error>;

fn invalid(message: &str) -> Error {
    Error(message.to_owned())
}

#[derive(Default)]
struct Node {
    edges: Vec<(u8, usize)>,
    token: Option<u32>,
}

struct Piece {
    text: String,
    score: f64,
}

#[derive(Clone, Copy)]
struct Step {
    score: f64,
    previous: usize,
    token: Option<u32>,
}

pub struct Tokenizer {
    pieces: Vec<Piece>,
    trie: Vec<Node>,
    byte_ids: [u32; 256],
    unknown_score: f64,
}

impl Tokenizer {
    pub fn from_file(path: impl AsRef<Path>) -> Result<Self> {
        let bytes = std::fs::read(path).map_err(|error| Error(error.to_string()))?;
        Self::from_json(&bytes)
    }

    pub fn from_json(bytes: &[u8]) -> Result<Self> {
        let document: Value = serde_json::from_slice(bytes)
            .map_err(|error| Error(error.to_string()))?;
        let space = json!({"type":"Metaspace", "replacement":"▁",
            "prepend_scheme":"always", "split":true});
        if document["version"] != "1.0" || !document["truncation"].is_null() ||
            !document["padding"].is_null() || !document["post_processor"].is_null() ||
            document["normalizer"] != json!({"type":"Prepend", "prepend":"▁"}) ||
            document["pre_tokenizer"] != space || document["decoder"] !=
                json!({"type":"Sequence", "decoders":[space, {"type":"ByteFallback"},
                    {"type":"Fuse"}]}) {
            return Err(invalid("unsupported speech tokenizer processing"));
        }
        let model = &document["model"];
        if model["type"] != "Unigram" || model["unk_id"] != 0 ||
            model["byte_fallback"] != true {
            return Err(invalid("unsupported speech tokenizer model"));
        }
        let vocab = model["vocab"].as_array().ok_or_else(|| invalid("missing vocabulary"))?;
        if vocab.len() > u32::MAX as usize {
            return Err(invalid("vocabulary index overflow"));
        }
        let mut pieces = Vec::with_capacity(vocab.len());
        let mut ids = HashMap::with_capacity(vocab.len());
        let mut minimum = f64::INFINITY;
        for (index, row) in vocab.iter().enumerate() {
            let pair = row.as_array().filter(|pair| pair.len() == 2)
                .ok_or_else(|| invalid("invalid vocabulary entry"))?;
            let text = pair[0].as_str().filter(|text| !text.is_empty())
                .ok_or_else(|| invalid("empty vocabulary piece"))?;
            let score = pair[1].as_f64().filter(|score| score.is_finite())
                .ok_or_else(|| invalid("invalid vocabulary score"))?;
            if ids.insert(text, index as u32).is_some() {
                return Err(invalid("duplicate vocabulary piece"));
            }
            minimum = minimum.min(score);
            pieces.push(Piece { text: text.to_owned(), score });
        }
        let special = ["<unk>", "<s>", "</s>", "<pad>"];
        let added = document["added_tokens"].as_array()
            .filter(|tokens| tokens.len() == special.len())
            .ok_or_else(|| invalid("unsupported added tokens"))?;
        for (id, name) in special.iter().enumerate() {
            if ids.get(name) != Some(&(id as u32)) || added[id] !=
                json!({"id":id, "content":name, "single_word":false, "lstrip":false,
                    "rstrip":false, "normalized":false, "special":true}) {
                return Err(invalid("unsupported special token"));
            }
        }
        if !ids.contains_key("▁") {
            return Err(invalid("missing space token"));
        }
        let mut byte_ids = [0; 256];
        for (byte, id) in byte_ids.iter_mut().enumerate() {
            *id = *ids.get(format!("<0x{byte:02X}>").as_str())
                .ok_or_else(|| invalid("incomplete byte vocabulary"))?;
        }
        let mut trie = vec![Node::default()];
        for (id, piece) in pieces.iter().enumerate() {
            let mut node = 0;
            for byte in piece.text.bytes() {
                node = match trie[node].edges.binary_search_by_key(&byte, |edge| edge.0) {
                    Ok(index) => trie[node].edges[index].1,
                    Err(index) => {
                        let next = trie.len();
                        trie.push(Node::default());
                        trie[node].edges.insert(index, (byte, next));
                        next
                    }
                };
            }
            trie[node].token = Some(id as u32);
        }
        Ok(Self { pieces, trie, byte_ids, unknown_score: minimum - 10.0 })
    }

    pub fn vocab_size(&self) -> usize {
        self.pieces.len()
    }

    fn segment(&self, text: &str, output: &mut Vec<u32>, path: &mut Vec<Step>) {
        let absent = Step { score: f64::NEG_INFINITY, previous: 0, token: None };
        path.clear();
        path.resize(text.len() + 1, absent);
        path[0].score = 0.0;
        for (start, character) in text.char_indices() {
            let next_character = start + character.len_utf8();
            let mut single = false;
            let mut node = 0;
            for (relative, byte) in text.as_bytes()[start..].iter().enumerate() {
                let Ok(index) = self.trie[node].edges.binary_search_by_key(byte, |edge| edge.0)
                    else { break };
                node = self.trie[node].edges[index].1;
                let Some(id) = self.trie[node].token else { continue };
                let end = start + relative + 1;
                single |= end == next_character;
                let score = path[start].score + self.pieces[id as usize].score;
                if score > path[end].score {
                    path[end] = Step { score, previous: start, token: Some(id) };
                }
            }
            if !single {
                let score = path[start].score + self.unknown_score;
                if score > path[next_character].score {
                    path[next_character] = Step { score, previous: start, token: None };
                }
            }
        }
        let mut end = text.len();
        let first = output.len();
        while end != 0 {
            let step = path[end];
            if let Some(id) = step.token {
                output.push(id);
            } else {
                for byte in text.as_bytes()[step.previous..end].iter().rev() {
                    output.push(self.byte_ids[*byte as usize]);
                }
            }
            end = step.previous;
        }
        output[first..].reverse();
    }

    fn regular(&self, text: &str, output: &mut Vec<u32>, path: &mut Vec<Step>) {
        if text.is_empty() {
            return;
        }
        let mut normalized = String::with_capacity(text.len() + 3);
        normalized.push('▁');
        for character in text.chars() {
            normalized.push(if character == ' ' { '▁' } else { character });
        }
        let mut first = 0;
        for (next, _) in normalized.match_indices('▁').skip(1) {
            self.segment(&normalized[first..next], output, path);
            first = next;
        }
        self.segment(&normalized[first..], output, path);
    }

    pub fn encode(&self, text: &str) -> Vec<u32> {
        let mut output = Vec::new();
        let mut path = Vec::new();
        let mut first = 0;
        while first < text.len() {
            let next = self.pieces[..4].iter().enumerate()
                .filter_map(|(id, piece)| text[first..].find(&piece.text)
                    .map(|offset| (offset, id, piece.text.len())))
                .min_by_key(|&(offset, _, length)| (offset, std::cmp::Reverse(length)));
            let Some((offset, id, length)) = next else { break };
            self.regular(&text[first..first + offset], &mut output, &mut path);
            output.push(id as u32);
            first += offset + length;
        }
        self.regular(&text[first..], &mut output, &mut path);
        output
    }

    pub fn decode(&self, ids: &[u32]) -> String {
        fn flush(bytes: &mut Vec<u8>, output: &mut String) {
            if let Ok(text) = std::str::from_utf8(bytes) {
                output.push_str(text);
            } else {
                output.extend(std::iter::repeat_n('�', bytes.len()));
            }
            bytes.clear();
        }
        let mut output = String::new();
        let mut bytes = Vec::new();
        let mut first = true;
        for &id in ids {
            let Some(piece) = self.pieces.get(id as usize).filter(|_| id >= 4) else { continue };
            let text = if first { piece.text.strip_prefix('▁').unwrap_or(&piece.text) }
                else { &piece.text };
            first = false;
            if text.len() == 6 && text.starts_with("<0x") && text.ends_with('>') {
                if let Ok(byte) = u8::from_str_radix(&text[3..5], 16) {
                    bytes.push(byte);
                    continue;
                }
            }
            flush(&mut bytes, &mut output);
            let mut chunks = text.split('▁');
            output.push_str(chunks.next().unwrap());
            for chunk in chunks {
                output.push(' ');
                output.push_str(chunk);
            }
        }
        flush(&mut bytes, &mut output);
        output
    }
}
