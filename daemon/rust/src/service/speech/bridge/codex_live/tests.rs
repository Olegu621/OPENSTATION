use super::*;

#[test]
fn rejected_offer_falls_back_without_playback_or_command_replay() {
    extern "C" fn reject(
        ctx: *mut c_void,
        kind: u8,
        _: *const u8,
        _: usize,
        _: *mut u8,
        _: usize,
        _: *const c_void,
    ) -> usize {
        let seen = unsafe { &mut *ctx.cast::<Vec<u8>>() };
        seen.push(kind);
        0
    }
    extern "C" fn muted(_: *mut c_void, _: u64, _: *const i16, _: usize, _: u32) -> bool {
        false
    }
    let c = Consumer {
        context: std::ptr::null_mut(),
        call: muted,
    };
    let mut calls = Vec::<u8>::new();
    let ip = Ipv4Addr::LOCALHOST;
    let outcome = drive(
        ip,
        vec![0; 320],
        None,
        &c,
        std::ptr::from_mut(&mut calls).cast(),
        reject,
        "cove",
    );
    assert_eq!(calls, [0]);
    let status = outcome.as_ref().unwrap();
    assert_eq!(status["ok"], false);
    assert_eq!(status["committed"], false);
    let now = Instant::now();
    let mut retry = Retry::default();
    retry.observe(ip, now, &outcome);
    assert!(retry.wait(ip, now, false));
    assert!(!retry.wait(ip, now, true));
    assert!(!retry.wait(ip, now + Duration::from_secs(30), false));
    assert!(!retry.wait(Ipv4Addr::new(192, 168, 0, 1), now, false));
    retry.observe(ip, now, &Ok(json!({"ok":true})));
    assert!(!retry.wait(ip, now, false));
}

#[test]
fn no_action_from_a_model_generated_description() {
    let mut t = Turn::default();
    let event = |t: &mut Turn, v: Value| t.event(&serde_json::to_vec(&v).unwrap()).unwrap();
    event(
        &mut t,
        json!({"type":"session.started","session":{"model":LIVE}}),
    );
    event(
        &mut t,
        json!({"type":"delegation.created","item":{"id":"d-8","target":"client","type":"delegation","content":[{"type":"input_text","text":"включи свет"}]}}),
    );
    assert!(t.request().is_none());
    event(
        &mut t,
        json!({"type":"turn.done","turn":{"role":"user","transcript":"какая температура дома"}}),
    );
    assert_eq!(t.request().as_deref(), Some("какая температура дома"));
    assert!(t.request().is_none());
    let original = "Привет 🧊".repeat(90);
    let mut received = String::new();
    for frame in t.answers(&original).unwrap() {
        let data: Value = serde_json::from_slice(&frame).unwrap();
        assert_eq!(data["delegation_item_id"], "d-8");
        let s = data["content"][0]["text"].as_str().unwrap();
        assert!(s.len() <= 500);
        received.push_str(s);
    }
    assert_eq!(received, original);
    assert!(t.answers("повтор").is_err());
}

#[test]
fn no_silent_model_substitution() {
    let mut t = Turn::default();
    assert!(
        t.event(br#"{"type":"session.started","session":{"model":"gpt-realtime-1.5"}}"#)
            .is_err()
    );
    assert!(!t.ready);
    assert!(
        t.event(br#"{"type":"session.started","session":{"model":"gpt-live-1.2-20oops"}}"#)
            .is_err()
    );
    assert!(
        t.event(br#"{"type":"session.started","session":{}}"#)
            .is_ok()
    );
    assert!(!t.ready);
    t.event(br#"{"type":"session.started","session":{"id":"rtc_1"}}"#)
        .unwrap();
    assert!(t.ready && !t.confirmed);
    assert_eq!(t.label(), UNVERSIONED);
    t.event(br#"{"type":"session.updated","session":{"model":"gpt-live-1.2-2026-12-01"}}"#)
        .unwrap();
    assert_eq!(t.label(), LIVE);
}

#[test]
fn two_peers_exchange_opus_and_one_delegation() {
    std::thread::Builder::new()
        .stack_size(8 * 1024 * 1024)
        .spawn(loopback)
        .unwrap()
        .join()
        .unwrap();
}

fn loopback() {
    use str0m::change::SdpOffer;
    let local = Ipv4Addr::LOCALHOST;
    let (events, rx) = mpsc::sync_channel(192);
    let (tx, replies) = mpsc::sync_channel(1);
    let test_frame: Vec<i16> = (0..320).map(|i| ((i % 40) - 20) * 400).collect();
    let input = test_frame.repeat(12);
    let worker = std::thread::Builder::new()
        .stack_size(4 * 1024 * 1024)
        .spawn(move || run(local, input, events, replies, "juniper"))
        .unwrap();
    let mut server = Peer::new(local).unwrap();
    let mut codec = Codec::new().unwrap();
    let Notice::Signal(body) = rx.recv_timeout(Duration::from_secs(5)).unwrap() else {
        panic!("no offer")
    };
    let request: Value = serde_json::from_str(&body).unwrap();
    assert_eq!(request["session"]["model"], LIVE);
    assert_eq!(request["session"]["audio"]["output"]["voice"], "juniper");
    let offer = request["sdp"].as_str().unwrap();
    assert!(offer.contains("m=audio") && !offer.contains("m=video"));
    let answer = server
        .rtc
        .sdp_api()
        .accept_offer(SdpOffer::from_sdp_string(offer).unwrap())
        .unwrap();
    tx.send(Update::Answer(answer.to_sdp_string())).unwrap();
    let mut channel = None;
    let mut mid = None;
    let mut requested = false;
    let mut received = false;
    let mut heard = false;
    let mut ready = false;
    let mut delegated = 0;
    let mut progress = false;
    let mut packets = 0;
    let mut next = Instant::now();
    let until = next + Duration::from_secs(14);
    let question = "Какая температура дома?";
    let response = "Дома 21 градус";
    loop {
        assert!(
            Instant::now() < until,
            "ready={ready} requested={requested} received={received} heard={heard}"
        );
        let event = if worker.is_finished() {
            None
        } else {
            server.event(Instant::now() + Duration::from_millis(8))
                .unwrap_or_else(|e|panic!("{e}: ready={ready} requested={requested} received={received} heard={heard} packets={packets}"))
        };
        match event {
            Some(Event::ChannelOpen(id, label)) => {
                assert_eq!(label, "oai-events");
                channel = Some(id);
                server
                    .write(
                        id,
                        json!({"type":"session.started","session":{"model":LIVE}})
                            .to_string()
                            .as_bytes(),
                    )
                    .unwrap();
            }
            Some(Event::MediaData(data)) if !requested => {
                let samples = codec.decode(&data.data).unwrap();
                if samples.iter().any(|v| v.unsigned_abs() > 300) {
                    mid = Some(data.mid);
                    requested = true;
                    let id = channel.unwrap();
                    let user =
                        json!({"type":"turn.done","turn":{"role":"user","transcript":question}});
                    let action = json!({"type":"delegation.created","item":{"type":"delegation","target":"client","id":"d-1"}});
                    for msg in [&user, &action, &action] {
                        server.write(id, msg.to_string().as_bytes()).unwrap();
                    }
                }
            }
            Some(Event::ChannelData(data)) => {
                let v: Value = serde_json::from_slice(&data.data).unwrap();
                if v["type"] == "delegation.context.append" {
                    assert!(!received);
                    assert_eq!(v["delegation_item_id"], "d-1");
                    if v["channel"] == "commentary" {
                        assert!(!progress);
                        assert_eq!(
                            v["content"][0]["text"],
                            "Запрашиваю историю показаний умного дома."
                        );
                        progress = true;
                        let spoken = json!({"type":"turn.done","turn":{"role":"assistant","transcript":"Сверяю показания."}});
                        server
                            .write(channel.unwrap(), spoken.to_string().as_bytes())
                            .unwrap();
                        tx.send(Update::Answer(response.into())).unwrap();
                        continue;
                    }
                    assert!(progress);
                    assert_eq!(v["channel"], "speakable");
                    assert_eq!(v["content"][0]["text"], response);
                    received = true;
                }
            }
            _ => {}
        }
        if received && packets < 16 && Instant::now() >= next {
            codec.send(&mut server, mid.unwrap(), &test_frame).unwrap();
            packets += 1;
            next = Instant::now() + FRAME;
            if packets == 16 {
                let a =
                    json!({"type":"turn.done","turn":{"role":"assistant","transcript":response}});
                server
                    .write(channel.unwrap(), a.to_string().as_bytes())
                    .unwrap();
            }
        }
        match rx.try_recv() {
            Ok(Notice::Ready(label)) => {
                assert_eq!(label, LIVE);
                ready = true;
            }
            Ok(Notice::Request(text)) => {
                assert!(ready);
                assert_eq!(text, question);
                delegated += 1;
                tx.send(Update::Stage("Запрашиваю историю показаний умного дома."))
                    .unwrap();
            }
            Ok(Notice::Audio(samples)) => heard |= samples.iter().any(|v| v.unsigned_abs() > 300),
            Ok(Notice::Done(user, answer, label)) => {
                assert_eq!(label, LIVE);
                assert_eq!((user.as_str(), answer.as_str()), (question, response));
                break;
            }
            Ok(Notice::Signal(_)) => panic!("duplicate offer"),
            Err(TryRecvError::Disconnected) => panic!("worker ended early: {:?}", worker.join()),
            Err(TryRecvError::Empty) => {}
        }
    }
    assert!(progress && received && heard);
    assert_eq!(delegated, 1);
    worker.join().unwrap().unwrap();
}
