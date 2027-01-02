//! Real HTTP/WebSocket framing over loopback without a model, account,
//! microphone or speaker. The test only substitutes a validated base URL.
use super::{
    http::{self as wire, CANCELLED},
    pcm::Block,
    *,
};
use crate::service::fixture::{Peer, reply};
use std::{
    io::Write,
    net::TcpListener,
    sync::{
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
    time::{Duration, Instant},
};

fn voice(provider: &str, peer: &Peer) -> Settings {
    let mut s = Settings::from_saved(
        Side::Speak,
        &json!({
            "ttsProvider":provider,"ttsBackend":"custom","ttsUrl":"https://demo.local/v1",
            "ttsApiKey":"local-test","ttsVoice":"demo"
        }),
    )
    .unwrap();
    s.base = format!("{}/v1", peer.url);
    s
}
fn listen(peer: &Peer) -> Settings {
    let mut s=Settings::from_saved(Side::Hear,&json!({"sttBackend":"custom","sttUrl":"http://demo.local/","sttApiKey":"speech-key","sttModel":"giga-am"})).unwrap();
    s.base = format!("{}/v1", peer.url);
    s
}

#[test]
fn official_file_transcription_uses_a_language_array_or_auto() {
    let peer = Peer::start(|_, _, stream| {
        reply(
            stream,
            200,
            "Content-Type: application/json\r\n",
            br#"{"text":" test ","languages":[{"code":"en"}]}"#,
        )
    });
    for language in ["ru", "auto", "YUE", "zh-hk"] {
        let mut s = Settings::from_saved(
            Side::Hear,
            &json!({
                "sttBackend":"custom","sttProvider":"openai-official",
                "sttUrl":"https://api.openai.com/v1","sttLanguage":language,
                "cloudApiKey":"cloud-test","geminiApiKey":"gemini-test"
            }),
        )
        .unwrap();
        s.base = format!("{}/v1", peer.url);
        assert_eq!(
            wire::transcribe(&s, &[8, -3], false, &|| false),
            Err(wire::NEED_KEY)
        );
        s.secret = "stt-test".into();
        assert_eq!(
            wire::transcribe(&s, &[8, -3], false, &|| false),
            Ok("test".into())
        );
    }
    let calls = peer.finish();
    assert_eq!(calls.len(), 4);
    for (r, language) in calls.iter().zip(["ru", "auto", "yue", "zh-hk"]) {
        assert_eq!(r.line, "POST /v1/audio/transcriptions HTTP/1.1");
        assert_eq!(r.header("Authorization"), Some("Bearer stt-test"));
        let body = String::from_utf8_lossy(&r.body);
        assert!(body.contains("name=\"model\"\r\n\r\ngpt-transcribe\r\n"));
        assert!(!body.contains("name=\"language\""));
        assert!(!body.contains("response_format"));
        assert!(!body.contains("-test"));
        if language == "auto" {
            assert!(!body.contains("languages[]"));
        } else {
            assert!(body.contains(&format!("name=\"languages[]\"\r\n\r\n{language}\r\n")));
        }
        let wav = pcm::wav(&[8, -3], 16000);
        assert!(r.body.windows(wav.len()).any(|x| x == wav));
    }
}

#[test]
fn http_recognition_and_no_credential_redirects() {
    let peer = Peer::start(|i, _, stream| match i {
        0 => reply(
            stream,
            200,
            "Content-Type: application/json\r\n",
            r#"{"text":"  Тест  "}"#.as_bytes(),
        ),
        1 | 2 => reply(stream, 200, "", br#"{"text":""}"#),
        3 => reply(stream, 307, "Location: /wrong\r\n", b""),
        4 => reply(stream, 401, "", b"speech-key"),
        5 => reply(stream, 200, "", b"garbage"),
        _ => panic!("unexpected retry"),
    });
    let config = listen(&peer);
    let pcm = [8i16, -1, 25, 928, -137];
    let request = |probe| wire::transcribe(&config, &pcm, probe, &|| false);
    assert_eq!(request(false), Ok("Тест".into()));
    assert_eq!(request(false), Err(wire::SILENT));
    assert_eq!(request(true), Ok("".into()));
    assert!(request(false).unwrap_err().contains("перенаправление"));
    assert_eq!(request(false), Err(wire::CREDENTIALS));
    assert_eq!(request(false), Err(wire::INVALID));
    let calls = peer.finish();
    assert_eq!(calls.len(), 6);
    let wav = pcm::wav(&pcm, 16000);
    for r in calls {
        assert_eq!(r.line, "POST /v1/audio/transcriptions HTTP/1.1");
        assert_eq!(r.header("Authorization"), Some("Bearer speech-key"));
        assert!(
            r.header("Content-Type")
                .unwrap()
                .starts_with("multipart/form-data; boundary=")
        );
        assert!(r.body.windows(wav.len()).any(|x| x == wav));
        assert!(String::from_utf8_lossy(&r.body).contains("\r\n\r\ngiga-am\r\n"));
        assert!(String::from_utf8_lossy(&r.body).contains("name=\"language\"\r\n\r\nru\r\n"));
    }
}
#[test]
fn speaker_receives_first_block_while_peer_waits_for_permission_to_send_tail() {
    let (permit, barrier) = mpsc::sync_channel(1);
    let peer = Peer::start(move |_, _, s| {
        s.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n").unwrap();
        for n in [3usize, 1917] {
            write!(s, "{n:x}\r\n").unwrap();
            s.write_all(&vec![4; n]).unwrap();
            s.write_all(b"\r\n").unwrap();
        }
        s.flush().unwrap();
        barrier
            .recv_timeout(Duration::from_secs(3))
            .expect("stream buffered until EOF");
        s.write_all(b"6\r\n\x08\0\x06\0\x03\0\r\n0\r\n\r\n")
            .unwrap();
    });
    let s = voice("openai", &peer);
    let mut blocks = 0;
    let owner = thread::current().id();
    wire::speak(&s, "Проверка.", false, &|| false, |b| {
        assert_eq!(thread::current().id(), owner);
        assert_eq!(b.rate, 24000);
        if blocks == 0 {
            assert_eq!(b.mono, vec![1028; 960]);
            permit.send(()).unwrap();
        } else {
            assert_eq!(b.mono, vec![8, 6, 3]);
        }
        blocks += 1;
        Ok(())
    })
    .unwrap();
    assert_eq!(blocks, 2);
    assert_eq!(peer.finish().len(), 1);
}
#[test]
fn voice_protocols_and_audio_formats_are_distinct() {
    let peer = Peer::start(|_, _, s| {
        reply(
            s,
            200,
            "Content-Type: audio/wav\r\n",
            &pcm::wav(&[1, 2, 3], 22050),
        )
    });
    for provider in ["openai", "audiocpp", "fish", "elevenlabs"] {
        let cfg = voice(provider, &peer);
        let mut blocks = 0;
        wire::speak(&cfg, "Проверка.", true, &|| false, |b: Block| {
            assert_eq!(b.rate, 22050);
            assert_eq!(b.mono, [1, 2, 3]);
            blocks += 1;
            Ok(())
        })
        .unwrap();
        assert_eq!(blocks, 1);
    }
    let reqs = peer.finish();
    assert_eq!(reqs.len(), 4);
    for (i, r) in reqs.iter().enumerate() {
        let data = r.json();
        if i == 3 {
            assert_eq!(
                r.line,
                "POST /v1/text-to-speech/demo/stream?output_format=pcm_24000 HTTP/1.1"
            );
            assert_eq!(r.header("xi-api-key"), Some("local-test"));
            assert!(r.header("Authorization").is_none());
            assert_eq!(data["model_id"], "eleven_multilingual_v2");
            continue;
        }
        assert_eq!(r.header("authorization"), Some("Bearer local-test"));
        assert!(r.header("xi-api-key").is_none());
        if i == 2 {
            assert_eq!(r.line, "POST /v1/tts HTTP/1.1");
            assert_eq!(data["reference_id"], "demo");
            assert_eq!(data["sample_rate"], 24000);
            assert_eq!(r.header("model"), Some("s3-pro"));
        } else {
            assert_eq!(r.line, "POST /v1/audio/speech HTTP/1.1");
            assert_eq!(data["input"], "Проверка.");
            assert_eq!(data["response_format"], "pcm");
            assert_eq!(data["model"], "tts-1");
        }
    }
}

#[test]
fn mute_cancels_stalled_and_queued_output() {
    use std::io::Read;
    for stalled in [true, false] {
        let peer = Peer::start(move |_, _, stream| {
            stream.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\nContent-Length: 192000\r\nConnection: close\r\n\r\n").unwrap();
            let _ = stream.write_all(&vec![2; if stalled { 1920 } else { 192000 }]);
            stream
                .set_read_timeout(Some(Duration::from_secs(3)))
                .unwrap();
            let _ = stream.read(&mut [0u8; 2]);
        });
        let s = voice("fish", &peer);
        let cancelled = AtomicBool::new(false);
        let mut calls = 0;
        let start = Instant::now();
        let reply = wire::speak(
            &s,
            "Пример",
            false,
            &|| cancelled.load(Ordering::Acquire),
            |_| {
                calls += 1;
                cancelled.store(true, Ordering::Release);
                Ok(())
            },
        );
        assert_eq!(calls, 1);
        assert_eq!(reply, Err(CANCELLED));
        assert!(start.elapsed() < Duration::from_secs(2));
        assert_eq!(peer.finish().len(), 1);
    }
}
#[test]
fn errors_are_never_played_as_pcm() {
    let peer = Peer::start(|i, _, s| match i {
        0 => reply(s, 200, "Content-Type: application/json\r\n", b"not a wave"),
        1 => reply(s, 200, "Content-Type: audio/pcm\r\n", b"12345"),
        2 => reply(s, 403, "", b"secret"),
        3 => reply(s, 302, "Location: /send-again\r\n", b""),
        4 => reply(s, 200, "Content-Type: audio/mpeg\r\n", b"ID3..."),
        _ => panic!("unexpected retry"),
    });
    let cfg = voice("elevenlabs", &peer);
    for _ in 0..5 {
        let err = wire::speak(&cfg, "Тест", true, &|| false, |_| {
            panic!("error sent to speaker")
        })
        .unwrap_err();
        assert!(!err.contains("secret"));
    }
    assert_eq!(peer.finish().len(), 5);
}
#[test]
fn ws_recognizer_merges_finals_skips_interim_and_finishes_cleanly() {
    use tungstenite::{
        Message, accept_hdr,
        handshake::server::{Request, Response},
    };
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let mut s=Settings::from_saved(Side::Hear,&json!({"sttProvider":"deepgram","sttBackend":"custom","sttApiKey":"test","sttUrl":"ws://host.local/v1/listen"})).unwrap();
    s.base = format!("ws://{}/v1/listen", listener.local_addr().unwrap());
    let server = thread::spawn(move || {
        let (raw, _) = listener.accept().unwrap();
        raw.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
        #[allow(clippy::result_large_err)]
        let mut ws = accept_hdr(raw, |r: &Request, res: Response| {
            assert_eq!(r.headers()["Authorization"], "Token test");
            assert!(
                r.uri()
                    .query()
                    .unwrap()
                    .contains("encoding=linear16&sample_rate=16000&channels=1")
            );
            Ok(res)
        })
        .unwrap();
        let mut bytes = 0;
        loop {
            match ws.read().unwrap() {
                Message::Text(t) => {
                    assert!(t.contains("CloseStream"));
                    break;
                }
                Message::Binary(b) => {
                    let (samples, tail) = b.as_chunks::<2>();
                    assert!(tail.is_empty() && samples.iter().all(|&c| c == [0x01, 0x04]));
                    bytes += b.len();
                }
                _ => panic!("unexpected data"),
            }
        }
        assert_eq!(bytes, 3202);
        for (start, t, done) in [
            (0, "Не надо", false),
            (0, "Привет,", true),
            (0, "Привет,", true),
            (1, "мир", true),
        ] {
            ws.send(Message::Text(json!({"type":"Results","is_final":done,"start":start,"channel":{"alternatives":[{"transcript":t}]}}).to_string())).unwrap();
        }
        ws.send(Message::Text(json!({"type":"Metadata"}).to_string()))
            .unwrap();
    });
    let result = wire::transcribe(&s, &[1025; 1601], false, &|| false);
    server.join().unwrap();
    assert_eq!(result, Ok("Привет, мир".to_owned()));
}
