use super::*;
use std::ptr::{null, null_mut};

fn start() -> State {
    State {
        history: [0; TAPS * 2],
        pos: TAPS - 1,
        pending: 0,
        has_pending: 0,
    }
}

#[test]
fn gemini_pcm_is_little_endian_and_compact() {
    let input = [-32768, 32767, 0, -1];
    let packet = Packet::plan(None, input.len()).unwrap();
    let mut dst = vec![0; packet.bytes];
    assert!(packet.write(None, &input, &mut dst));
    let frame: serde_json::Value = serde_json::from_slice(&dst).unwrap();
    let audio = &frame["realtimeInput"]["audio"];
    assert_eq!(audio["mimeType"], "audio/pcm;rate=16000");
    assert_eq!(
        STANDARD.decode(audio["data"].as_str().unwrap()).unwrap(),
        [0, 128, 255, 127, 0, 0, 255, 255]
    );
}

#[test]
fn exact_lengths_and_validation_are_atomic() {
    let mut state = start();
    let mut appended = 0;
    let input = [-42, 27];
    let mut out = [55; 128];
    unsafe {
        assert_eq!(os_live_pcm_size(&state, usize::MAX), usize::MAX);
        assert_eq!(os_live_pcm_size(null(), usize::MAX), usize::MAX);
        assert!(!os_live_pcm_write(
            &mut state,
            &mut appended,
            input.as_ptr(),
            2,
            out.as_mut_ptr(),
            5
        ));
        assert!(!os_live_pcm_write(
            &mut state,
            &mut appended,
            null(),
            2,
            out.as_mut_ptr(),
            out.len()
        ));
        assert!(!os_live_pcm_write(
            &mut state,
            null_mut(),
            input.as_ptr(),
            1,
            null_mut(),
            0
        ));
        assert!(!os_live_pcm_write(
            null_mut(),
            &mut appended,
            input.as_ptr(),
            1,
            null_mut(),
            0
        ));
        assert_eq!(appended, 0);
        assert_eq!(out, [55; 128]);
        assert_eq!((state.pos, state.has_pending), (TAPS - 1, 0));
        assert!(os_live_pcm_write(
            &mut state,
            &mut appended,
            input.as_ptr(),
            1,
            null_mut(),
            0
        ));
        assert_eq!(state.has_pending, 1);
        let len = os_live_pcm_size(&state, 1);
        assert!(len > 0 && len < out.len());
        assert!(!os_live_pcm_write(
            &mut state,
            &mut appended,
            input.as_ptr(),
            1,
            out.as_mut_ptr(),
            len - 1
        ));
        assert_eq!((appended, state.has_pending), (0, 1));
        assert!(os_live_pcm_write(
            &mut state,
            &mut appended,
            input[1..].as_ptr(),
            1,
            out.as_mut_ptr(),
            len
        ));
        assert_eq!((appended, state.has_pending), (3, 0));
        assert_eq!(out[len], 55);
        state.pos = TAPS;
        assert_eq!(os_live_pcm_size(&state, 1), usize::MAX);
        state.pos = 0;
        state.has_pending = 3;
        assert_eq!(os_live_pcm_size(&state, 1), usize::MAX);
    }
}

#[test]
fn continuous_filter_and_admission_are_independent_of_chunk_size() {
    let pcm: Vec<i16> = (0..12802).map(|i| (i * 7919) as i16).collect();
    let mut expected = vec![0; pcm.len() / 2 * 3];
    start().process(&taps::TAPS, &pcm, &mut expected);
    let bytes: Vec<_> = expected.iter().flat_map(|x| x.to_le_bytes()).collect();
    for size in [
        1, 2, 7, 126, 361, 638, 799, 1599, 1600, 1601, 3199, 3200, 3201, 12802,
    ] {
        let mut state = start();
        let mut actual = vec![];
        let mut appended = 0;
        let mut seen = 0;
        for chunk in pcm.chunks(size) {
            let len = unsafe { os_live_pcm_size(&state, chunk.len()) };
            let mut out = vec![0; len];
            assert!(unsafe {
                os_live_pcm_write(
                    &mut state,
                    &mut appended,
                    chunk.as_ptr(),
                    chunk.len(),
                    out.as_mut_ptr(),
                    len,
                )
            });
            seen += chunk.len();
            assert_eq!(appended, (seen / 2 * 3) as u64);
            assert_eq!(appended >= 2400, seen >= 1600);
            if !out.is_empty() {
                let frame: serde_json::Value = serde_json::from_slice(&out).unwrap();
                assert_eq!(frame["type"], "input_audio_buffer.append");
                actual.extend(STANDARD.decode(frame["audio"].as_str().unwrap()).unwrap());
            }
        }
        assert_eq!(actual, bytes, "chunk size {size}");
    }
}
