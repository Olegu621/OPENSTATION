use super::*;
use crate::{
    playout::{Port, os_output_queue, os_port_sample, os_port_write},
    service::{
        fixture::{Peer, reply},
        model::os_model_config_free,
    },
};
use std::ffi::CStr;

use std::cell::{Cell, RefCell};
#[derive(Default)]
struct Speaker {
    line: Output,
    stop: Cell<bool>,
    put: Cell<usize>,
    dropped: RefCell<Vec<u64>>,
    rate: Cell<u32>,
}
impl Speaker {
    fn consumer(&self) -> Consumer {
        Consumer {
            context: ptr::from_ref(self).cast_mut().cast(),
            call: on_audio,
        }
    }
}
extern "C" fn on_audio(ctx: *mut c_void, id: u64, data: *const i16, n: usize, rate: u32) -> bool {
    // SAFETY: Consumer synchronously borrows the fixture on the test thread.
    let s = unsafe { &*ctx.cast::<Speaker>() };
    if id == 0 {
        return s.stop.get();
    }
    if data.is_null() {
        s.dropped.borrow_mut().push(id);
        return true;
    }
    s.put.set(s.put.get() + n);
    s.rate.set(rate);
    os_output_queue(&s.line, id, n * 48000 / rate as usize)
}
fn block() -> pcm::Block {
    pcm::Block {
        rate: 24000,
        mono: vec![0; 960],
    }
}

#[test]
fn presentation_is_required_even_after_last_byte_and_device_write() {
    for ack in [false, true] {
        let s = Speaker::default();
        let consumer = s.consumer();
        let mut p = Playback::new(&s.line, &consumer);
        p.enqueue(block()).unwrap();
        p.enqueue(block()).unwrap();
        assert_eq!((s.put.get(), s.rate.get()), (1920, 24000));
        let id = p.id;
        let mut port = Port::default();
        assert!(os_port_write(&s.line, &mut port, id, 3840, 3840, false));
        os_port_sample(&s.line, &mut port, 3839, false, 27);
        if ack {
            os_port_sample(&s.line, &mut port, 3840, false, 28);
        }
        assert_eq!(os_output_time(&s.line, id), 0);
        assert_eq!(p.finish(Duration::ZERO), Ok(ack));
        assert_eq!(s.dropped.borrow().is_empty(), ack);
        assert_eq!(os_output_time(&s.line, id), if ack { 28 } else { -1 });
    }
}
#[test]
fn cancellation_does_not_clear_a_newer_response() {
    let s = Speaker::default();
    let consumer = s.consumer();
    let mut p = Playback::new(&s.line, &consumer);
    p.enqueue(block()).unwrap();
    let old = p.id;
    let new = os_output_begin(&s.line);
    assert!(os_output_queue(&s.line, new, 100));
    s.stop.set(true);
    assert_eq!(p.enqueue(block()), Err(http::CANCELLED));
    assert_eq!(p.finish(DRAIN), Err(http::CANCELLED));
    assert_eq!(s.put.get(), 960);
    assert_eq!(s.dropped.borrow().as_slice(), &[old]);
    assert_eq!(os_output_backlog(&s.line, new), 100);
}
#[test]
fn a_delayed_port_ack_is_observed_during_drain() {
    let s = Speaker::default();
    let consumer = s.consumer();
    let mut p = Playback::new(&s.line, &consumer);
    p.enqueue(block()).unwrap();
    let id = p.id;
    let line = &s.line;
    thread::scope(|scope| {
        scope.spawn(move || {
            thread::sleep(POLL * 2);
            let mut port = Port::default();
            os_port_write(line, &mut port, id, 1920, 1920, false);
            os_port_sample(line, &mut port, 1920, false, 126);
        });
        assert_eq!(p.finish(DRAIN), Ok(true));
    });
    assert!(s.dropped.borrow().is_empty());
}

#[test]
fn independently_selected_services_and_confirmed_voice_turns_only() {
    for stt in [false, true] {
        for tts in [false, true] {
            let backend = |v| if v { "custom" } else { "stock" };
            let input = json!({"sttBackend":backend(stt),"ttsBackend":backend(tts)}).to_string();
            // SAFETY: immutable settings live through the call.
            assert_eq!(
                unsafe { os_speech_modes(Bytes::borrowed(&input)) },
                stt as u8 | (tts as u8) << 1
            );
        }
    }
    for flags in 0..128 {
        let f = |i| flags & (1 << i) != 0;
        let allowed = os_speech_followup(f(0), f(1), f(2), f(3), f(4), f(5), f(6));
        let next = matches!(
            (f(3), f(4), f(5), f(6)),
            (true, true, _, _) | (false, _, true, true)
        );
        assert_eq!(allowed, (flags & 7) == 5 && next);
    }
}

fn decoded(raw: *mut c_char) -> Value {
    assert!(!raw.is_null());
    // SAFETY: owned result produced by the bridge and freed exactly once.
    unsafe {
        let v = serde_json::from_slice(CStr::from_ptr(raw).to_bytes()).unwrap();
        os_model_config_free(raw);
        v
    }
}

#[test]
fn checks_use_silence_and_a_fixed_preview_without_playing_to_the_room() {
    let peer = Peer::start(|i, _, stream| {
        if i == 0 {
            reply(stream, 200, "", br#"{"text":""}"#)
        } else {
            reply(
                stream,
                200,
                "Content-Type: audio/pcm\r\n",
                &[1, 0, 2, 0, 3, 0],
            )
        }
    });
    let config = |side| {
        let mut s = Settings::from_saved(side, &json!({})).unwrap();
        s.base = format!("{}/v1", peer.url);
        s.enabled = true;
        s
    };
    assert_eq!(probe(&config(Side::Hear), 0).unwrap(), json!({"ok":true}));
    let s = config(Side::Speak);
    assert_eq!(probe(&s, 1).unwrap(), json!({"ok":true}));
    let result = probe(&s, 2).unwrap();
    assert_eq!(
        STANDARD.decode(result["audio"].as_str().unwrap()).unwrap(),
        pcm::wav(&[1, 2, 3], 24000)
    );
    let reqs = peer.finish();
    assert_eq!(reqs.len(), 3);
    let wave = reqs[0].body.windows(4).position(|m| m == b"RIFF").unwrap();
    assert_eq!(
        &reqs[0].body[wave..wave + 44 + 12800],
        pcm::wav(&[0; 6400], 16000)
    );
    assert_eq!(reqs[1].json()["input"], PROMPT);
    assert_eq!(reqs[2].body, reqs[1].body);
}

#[test]
fn muted_input_and_disabled_services_cannot_start_network_or_output() {
    let s = Speaker {
        stop: Cell::new(true),
        ..Default::default()
    };
    let raw = s.consumer().context;
    let bad = || Bytes::borrowed("not settings");
    let empty = || Bytes::borrowed("{}");
    let out = Output::default();
    let samples = [7; 160];
    // SAFETY: all buffers and the speaker live until the calls return.
    unsafe {
        let result = decoded(os_speech_transcribe(
            bad(),
            samples.as_ptr(),
            160,
            raw,
            Some(on_audio),
        ));
        assert_eq!(result, json!({"ok":false,"cancelled":true}));
        assert_eq!(
            decoded(os_speech_play(
                bad(),
                empty(),
                Some(&out),
                raw,
                Some(on_audio)
            )),
            result
        );
        assert_eq!(decoded(os_speech_probe(empty(), empty(), 1))["error"], OFF);
        assert_eq!(
            decoded(os_speech_probe(
                empty(),
                Bytes::borrowed(r#"{"ttsBackend":"custom"}"#),
                2
            ))["ok"],
            false
        );
        assert_eq!(
            decoded(os_speech_transcribe(empty(), ptr::null(), 1, raw, None))["ok"],
            false
        );
    }
    assert_eq!(s.put.get(), 0);
    assert!(s.dropped.borrow().is_empty());
}
