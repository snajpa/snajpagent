// SPDX-License-Identifier: GPL-2.0-only
use snajpagent_tensor_file::{tensor, Dtype, SafeTensors, TensorView};
use std::borrow::Cow;
use std::collections::HashMap;

fn wire(header: &str, data: &[u8]) -> Vec<u8> {
    let mut bytes = (header.len() as u64).to_le_bytes().to_vec();
    bytes.extend_from_slice(header.as_bytes());
    bytes.extend_from_slice(data);
    bytes
}

#[test]
fn independent_wire_preserves_bits_and_borrow() {
    let header = r#"{"weight":{"dtype":"F32","shape":[2],"data_offsets":[0,8]}}"#;
    let payload = [0, 0, 128, 63, 0, 0, 0, 128];
    let bytes = wire(header, &payload);
    let data = {
        let parsed = SafeTensors::deserialize(&bytes).unwrap();
        let view = parsed.tensor("weight").unwrap();
        assert_eq!(view.dtype(), Dtype::F32);
        assert_eq!(view.shape(), &[2]);
        assert_eq!(parsed.iter().count(), 1);
        assert!(parsed.tensor("missing").is_err());
        view.data()
    };
    assert_eq!(data, payload);
    assert_eq!(data.as_ptr(), bytes[8 + header.len()..].as_ptr());
}

#[test]
fn scalar_empty_and_metadata() {
    let header = r#"{"__metadata__":{"origin":"synthetic"},"empty":{"dtype":"F16","shape":[2,0,9],"data_offsets":[0,0]},"scalar":{"dtype":"I64","shape":[],"data_offsets":[0,8]}}"#;
    let bytes = wire(header, &(-3i64).to_le_bytes());
    let parsed = SafeTensors::deserialize(&bytes).unwrap();
    assert!(parsed.tensor("empty").unwrap().data().is_empty());
    assert!(parsed.tensor("scalar").unwrap().shape().is_empty());
    assert_eq!(parsed.tensor("scalar").unwrap().data(), (-3i64).to_le_bytes());
    assert_eq!(SafeTensors::deserialize(&wire("{}", &[])).unwrap().iter().count(), 0);
    assert!(TensorView::new(Dtype::F32, vec![usize::MAX, usize::MAX, 0], &[]).is_ok());
}

#[test]
fn malformed_headers_never_return_views() {
    for length in 0..8 {
        assert!(SafeTensors::deserialize(&vec![0u8; length]).is_err());
    }
    assert!(SafeTensors::deserialize(&u64::MAX.to_le_bytes()).is_err());
    assert!(SafeTensors::deserialize(&wire("", &[])).is_err());
    assert!(SafeTensors::deserialize(&wire("[]", &[])).is_err());
    assert!(SafeTensors::deserialize(&wire("{}garbage", &[])).is_err());
    let mut invalid_utf8 = wire("{}", &[]);
    invalid_utf8[8] = 255;
    assert!(SafeTensors::deserialize(&invalid_utf8).is_err());
    let value = r#"{"dtype":"F32","shape":[1],"data_offsets":[0,4]}"#;
    let duplicate = format!("{{\"a\":{value},\"a\":{value}}}");
    assert!(SafeTensors::deserialize(&wire(&duplicate, &[0; 4])).is_err());
    let duplicate_field = r#"{"a":{"dtype":"F32","shape":[1],"shape":[1],"data_offsets":[0,4]}}"#;
    assert!(SafeTensors::deserialize(&wire(duplicate_field, &[0; 4])).is_err());
    for header in [
        r#"{"__metadata__":{},"__metadata__":{}}"#,
        r#"{"__metadata__":{"number":3}}"#,
        r#"{"a":{"dtype":"unknown","shape":[1],"data_offsets":[0,4]}}"#,
        r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[0,4],"other":0}}"#,
    ] {
        assert!(SafeTensors::deserialize(&wire(header, &[0; 4])).is_err(), "{header}");
    }
}

#[test]
fn offsets_shapes_and_coverage_are_checked() {
    for (header, bytes) in [
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[4,0]}}"#, 4),
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[0,8]}}"#, 4),
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[0,8]}}"#, 8),
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[4,8]}}"#, 8),
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[0,4]}}"#, 8),
        (r#"{"a":{"dtype":"F32","shape":[1],"data_offsets":[0,4]},"b":{"dtype":"F32","shape":[1],"data_offsets":[0,4]}}"#, 4),
    ] {
        assert!(SafeTensors::deserialize(&wire(header, &vec![0; bytes])).is_err(), "{header}");
    }
    let overflow = format!(
        "{{\"a\":{{\"dtype\":\"F32\",\"shape\":[{},{}],\"data_offsets\":[0,0]}}}}",
        usize::MAX, usize::MAX,
    );
    assert!(SafeTensors::deserialize(&wire(&overflow, &[])).is_err());
}

#[test]
fn writer_roundtrip_is_deterministic_and_aligned() {
    let bytes = [0x00, 0x80, 0xff, 0xff, 0x01, 0x02, 0x03, 0x04];
    let views = [
        ("u8", TensorView::new(Dtype::U8, vec![1], &bytes[..1]).unwrap()),
        ("float\"snowman☃", TensorView::new(Dtype::F32, vec![2], &bytes).unwrap()),
        ("wide", TensorView::new(Dtype::I64, vec![], &bytes).unwrap()),
        ("half", TensorView::new(Dtype::F16, vec![2], &bytes[..4]).unwrap()),
        ("brain", TensorView::new(Dtype::BF16, vec![2], &bytes[..4]).unwrap()),
        ("counter", TensorView::new(Dtype::I32, vec![1], &bytes[..4]).unwrap()),
    ];
    let metadata = Some(HashMap::from([("origin".to_owned(), "synthetic".to_owned())]));
    let output = tensor::serialize(views.clone(), metadata.clone()).unwrap();
    let reverse = tensor::serialize(views.clone().into_iter().rev(), metadata).unwrap();
    assert_eq!(output, reverse);
    let header_len = u64::from_le_bytes(output[..8].try_into().unwrap()) as usize;
    assert_eq!(header_len % 8, 0);
    let header: serde_json::Value = serde_json::from_slice(&output[8..8 + header_len]).unwrap();
    let parsed = SafeTensors::deserialize(&output).unwrap();
    for (name, original) in views {
        let view = parsed.tensor(name).unwrap();
        assert_eq!(view.dtype(), original.dtype());
        assert_eq!(view.shape(), original.shape());
        assert_eq!(view.data(), original.data());
        assert_eq!(header[name]["data_offsets"][0].as_u64().unwrap() % view.dtype().size() as u64, 0);
    }
    assert_eq!(header["wide"]["data_offsets"], serde_json::json!([0, 8]));
}

#[test]
fn invalid_writer_inputs_fail() {
    assert!(TensorView::new(Dtype::F32, vec![2], &[0; 4]).is_err());
    let a = TensorView::new(Dtype::U8, vec![1], &[1]).unwrap();
    assert!(tensor::serialize([("a", a.clone()), ("a", a.clone())], None).is_err());
    assert!(tensor::serialize([("__metadata__", a)], None).is_err());
    struct Inconsistent;
    impl tensor::View for Inconsistent {
        fn dtype(&self) -> Dtype { Dtype::U8 }
        fn shape(&self) -> &[usize] { &[2] }
        fn data(&self) -> Cow<'_, [u8]> { Cow::Borrowed(&[1]) }
        fn data_len(&self) -> usize { 2 }
    }
    assert!(tensor::serialize([("bad", Inconsistent)], None).is_err());
}

#[test]
fn direct_file_writer_uses_the_same_format() {
    let unique = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)
        .unwrap().as_nanos();
    let directory = std::env::temp_dir().join(format!("snag-tensor-{}-{unique}", std::process::id()));
    std::fs::create_dir(&directory).unwrap();
    let path = directory.join("synthetic.tensor");
    let view = TensorView::new(Dtype::U8, vec![4], &[1, 2, 3, 4]).unwrap();
    tensor::serialize_to_file([("a", view.clone())], None, &path).unwrap();
    let bytes = std::fs::read(&path).unwrap();
    assert_eq!(SafeTensors::deserialize(&bytes).unwrap().tensor("a").unwrap().data(), &[1, 2, 3, 4]);
    assert!(tensor::serialize_to_file([("a", view)], None, &directory).is_err());
    std::fs::remove_file(path).unwrap();
    std::fs::remove_dir(directory).unwrap();
}

#[test]
fn a_mutating_view_cannot_change_the_validated_payload_length() {
    struct Changing(std::cell::Cell<bool>);
    impl tensor::View for Changing {
        fn dtype(&self) -> Dtype { Dtype::U8 }
        fn shape(&self) -> &[usize] { &[2] }
        fn data(&self) -> Cow<'_, [u8]> {
            self.0.set(true);
            Cow::Borrowed(&[1])
        }
        fn data_len(&self) -> usize { if self.0.get() { 1 } else { 2 } }
    }
    assert!(tensor::serialize([("changed", Changing(std::cell::Cell::new(false)))], None).is_err());
}
