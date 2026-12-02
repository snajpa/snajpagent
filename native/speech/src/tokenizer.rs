// SPDX-License-Identifier: GPL-2.0-only
use anyhow::{Context, Result, bail};
use std::sync::Arc;

pub struct Tokenizer(snajpagent_speech_tokenizer::Tokenizer);

impl Tokenizer {
    pub fn load(n_bins: usize, tokenizer_path: &str, kind: &str) -> Result<Self> {
        if kind != "tokenizers" && kind != "json" {
            bail!("resident speech requires its selected JSON tokenizer")
        }
        let tokenizer = snajpagent_speech_tokenizer::Tokenizer::from_file(tokenizer_path)
            .with_context(|| format!("cannot load {tokenizer_path}"))?;
        if tokenizer.vocab_size() != n_bins {
            bail!("tokenizer vocabulary differs from model nbins")
        }
        Ok(Self(tokenizer))
    }

    pub fn encode(&self, text: &str) -> Result<Vec<u32>> {
        Ok(self.0.encode(text))
    }

    pub fn decode(&self, ids: &[u32]) -> Result<String> {
        Ok(self.0.decode(ids))
    }
}

/// The tokenizer as xn-ptts's flow LM holds it, shared with the text chunking.
pub struct SharedTokenizer(pub Arc<Tokenizer>);

impl ptts::Tokenizer for SharedTokenizer {
    fn encode(&self, text: &str) -> xn::Result<Vec<u32>> {
        self.0
            .encode(text)
            .map_err(|e| xn::Error::msg(format!("{e:#}")))
    }

    fn decode(&self, tokens: &[u32]) -> xn::Result<String> {
        self.0
            .decode(tokens)
            .map_err(|e| xn::Error::msg(format!("{e:#}")))
    }
}
