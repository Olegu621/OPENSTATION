use super::*;
fn collect(stream: &[u8], n: usize) -> io::Result<Vec<Vec<u8>>> {
    let mut frames = Vec::new();
    let mut parser = AnnexB::default();
    let mut sink = |_: [u8; 3], p| {
        frames.push(p);
        Ok(())
    };
    for packet in stream.chunks(n) {
        parser.push(packet, &mut sink)?;
    }
    parser.finish(sink)?;
    Ok(frames)
}

#[test]
fn start_codes_slices_and_parameters_survive_every_pipe_split() {
    let stream = &[
        0, 0, 1, 0x41, 0x80, 1, 0, 0, 0, 1, 0x67, 0x42, 0xc0, 0x1e, 0x55, 0, 0, 1, 0x68, 0x12, 0,
        0, 0, 1, 0x65, 0x80, 0, 0, 3, 1, 0x19, 0, 0, 1, 0x65, 0x48, 3, 0, 0, 1, 0x09, 0x10, 0, 0,
        0, 1, 0x41, 0x80, 6, 0, 0, 1, 0x41, 0x80, 7, 0, 0, 1, 0x65, 0x80, 8,
    ];
    let expected = collect(stream, stream.len()).unwrap();
    assert_eq!(
        expected.iter().map(|p| p[0]).collect::<Vec<_>>(),
        [1, 0, 0, 1]
    );
    let key = nals(&expected[0][HEADER..]).collect::<Vec<_>>();
    assert_eq!(key.len(), 4);
    assert_eq!(codec_name(codec(key[0]).unwrap()), "avc1.42C01E");
    assert_eq!(key[2], &[0x65, 0x80, 0, 0, 3, 1, 0x19]);
    assert_eq!(key[3], &[0x65, 0x48, 3]);
    assert_eq!(nals(&expected[3][HEADER..]).count(), 3);
    for n in 1..=stream.len() {
        assert_eq!(collect(stream, n).unwrap(), expected, "chunk {n}");
    }
}
#[test]
fn configuration_change_requires_a_new_keyframe() {
    let stream = &[
        0, 0, 1, 0x67, 0x42, 0x80, 0x28, 0, 0, 1, 0x68, 0x55, 0, 0, 1, 0x65, 0x80, 5, 0, 0, 1,
        0x67, 0x42, 0x80, 0x29, 0, 0, 1, 0x41, 0x80, 7, 0, 0, 1, 0x65, 0x80, 9,
    ];
    let output = collect(stream, 3).unwrap();
    assert_eq!(output.len(), 2);
    assert_eq!(output[1][0], 1);
    assert_eq!(output[1][HEADER + 7], 0x29);
}
#[test]
fn cap_and_invalid_parameters_stop_the_stream() {
    assert!(collect(&[0, 0, 1, 0x67, 0x42], 3).is_err());
    assert!(collect(&[0, 0, 1, 0xf5, 0x42], 3).is_err());
    assert!(collect(&vec![4; MAX_PACKET + 1], 4096).is_err());
    let mut raw = vec![
        0, 0, 1, 0x67, 0x42, 0x80, 0x28, 0, 0, 1, 0x68, 0x55, 0, 0, 1, 0x65, 0x80, 5,
    ];
    raw.resize(MAX_PACKET + 20, 0xfa);
    assert!(collect(&raw, 8000).is_err());
    assert_eq!(timestamp(&[1, 0, 0, 0, 0, 0, 0, 1, 7, 1]), Some(263));
    assert_eq!(timestamp(&[1; HEADER]), None);
    assert_eq!(timestamp(&[2; 32]), None);
}
