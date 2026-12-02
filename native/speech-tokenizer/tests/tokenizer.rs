// SPDX-License-Identifier: GPL-2.0-only
use serde_json::{json, Value};
use snajpagent_speech_tokenizer::Tokenizer;

fn model() -> Value {
    let names = ["<unk>", "<s>", "</s>", "<pad>"];
    let mut vocab: Vec<Value> = names.iter().map(|name| json!([name, 0.0])).collect();
    for byte in 0..256 {
        vocab.push(json!([format!("<0x{byte:02X}>"), 0.0]));
    }
    for (piece, score) in [("▁", -2.0), ("a", -3.0), ("b", -3.0), ("ab", -1.0),
        ("▁a", -2.0), ("abc", -10.0), ("c", -2.0), ("é", -3.0)] {
        vocab.push(json!([piece, score]));
    }
    let space = json!({"type":"Metaspace", "replacement":"▁",
        "prepend_scheme":"always", "split":true});
    let added: Vec<Value> = names.iter().enumerate().map(|(id, name)| json!({
        "id":id, "content":name, "single_word":false, "lstrip":false, "rstrip":false,
        "normalized":false, "special":true})).collect();
    json!({"version":"1.0", "truncation":null, "padding":null, "post_processor":null,
        "normalizer":{"type":"Prepend", "prepend":"▁"}, "pre_tokenizer":space,
        "decoder":{"type":"Sequence", "decoders":[space, {"type":"ByteFallback"},
            {"type":"Fuse"}]}, "added_tokens":added,
        "model":{"type":"Unigram", "unk_id":0, "byte_fallback":true, "vocab":vocab}})
}

fn load(value: &Value) -> Result<Tokenizer, snajpagent_speech_tokenizer::Error> {
    Tokenizer::from_json(&serde_json::to_vec(value).unwrap())
}

#[test]
fn best_complete_path_beats_longest_piece() {
    let tokenizer = load(&model()).unwrap();
    assert_eq!(tokenizer.vocab_size(), 268);
    assert_eq!(tokenizer.encode("abc"), [260, 263, 266]);
    assert_eq!(tokenizer.decode(&[260, 263, 266]), "abc");
}

#[test]
fn normalization_keeps_repeated_spaces_and_nonspace_whitespace() {
    let tokenizer = load(&model()).unwrap();
    assert!(tokenizer.encode("").is_empty());
    assert_eq!(tokenizer.encode("  "), [260, 260, 260]);
    assert_eq!(tokenizer.encode(" a"), [260, 264]);
    for text in ["a  b", "a\tb", "a\r\nb", "a\u{a0}b", "\0\u{1}"] {
        assert_eq!(tokenizer.decode(&tokenizer.encode(text)), text);
    }
    assert_eq!(tokenizer.decode(&tokenizer.encode("a▁b")), "a b");
}

#[test]
fn special_tokens_split_normalization_and_are_skipped_on_decode() {
    let tokenizer = load(&model()).unwrap();
    assert_eq!(tokenizer.encode("<s>a</s>"), [1, 264, 2]);
    assert_eq!(tokenizer.encode("a<unk>b"), [264, 0, 260, 262]);
    assert_eq!(tokenizer.decode(&[1, 264, 2]), "a");
    assert_eq!(tokenizer.decode(&[264, 0, 260, 262]), "a b");
    assert_eq!(tokenizer.decode(&[0, 260, 264]), " a");
    assert_eq!(tokenizer.decode(&[u32::MAX, 1, 2, 3]), "");
}

#[test]
fn byte_fallback_preserves_utf8_and_replaces_entire_invalid_runs() {
    let tokenizer = load(&model()).unwrap();
    assert_eq!(tokenizer.encode("☃"), [260, 230, 156, 135]);
    assert_eq!(tokenizer.decode(&[260, 230, 156, 135]), "☃");
    assert_eq!(tokenizer.encode("é"), [260, 267]);
    assert_eq!(tokenizer.decode(&[199, 173]), "é");
    assert_eq!(tokenizer.decode(&[199, 69, 199, 173]), "����");
    assert_eq!(tokenizer.decode(&[199, 261, 199, 173]), "�aé");
    assert_eq!(tokenizer.decode(&tokenizer.encode("<0x41>")), "A");
}

#[test]
fn unsupported_or_incomplete_models_fail_at_load() {
    for (field, value) in [("padding", json!({})), ("version", json!("2.0")),
        ("normalizer", json!({"type":"Lowercase"})), ("added_tokens", json!([])),
        ("decoder", Value::Null), ("pre_tokenizer", Value::Null)] {
        let mut value_to_test = model();
        value_to_test[field] = value;
        assert!(load(&value_to_test).is_err(), "{field}");
    }
    for (field, value) in [("type", json!("BPE")), ("unk_id", json!(1)),
        ("byte_fallback", json!(false)), ("vocab", json!([]))] {
        let mut value_to_test = model();
        value_to_test["model"][field] = value;
        assert!(load(&value_to_test).is_err(), "{field}");
    }
    for entry in [json!(["", -1]), json!(["x", "bad"]), json!(["x"]), json!(["a", -1])] {
        let mut value_to_test = model();
        value_to_test["model"]["vocab"].as_array_mut().unwrap().push(entry);
        assert!(load(&value_to_test).is_err());
    }
    let mut missing_byte = model();
    missing_byte["model"]["vocab"][4][0] = json!("other");
    assert!(load(&missing_byte).is_err());
    let mut missing_space = model();
    missing_space["model"]["vocab"][260][0] = json!("other");
    assert!(load(&missing_space).is_err());
    assert!(Tokenizer::from_json(b"{not json}").is_err());
    assert!(Tokenizer::from_file("/nonexistent/snajpagent-tokenizer.json").is_err());
}
