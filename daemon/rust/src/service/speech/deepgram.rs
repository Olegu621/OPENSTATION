//! Deepgram-compatible speech recognition. The station still owns the
//! wake window. Only the recorded command goes to the selected service.
use super::{
    Result, Settings, Value,
    http::{self, CANCELLED, INVALID, NETWORK},
    ws,
};
use std::{
    net::Shutdown,
    sync::mpsc,
    thread,
    time::{Duration, Instant},
};
use tungstenite::Message;

fn exchange(connection: ws::Connection, s: &Settings, pcm: &[i16], probe: bool) -> Result<String> {
    let mut query = format!(
        "encoding=linear16&sample_rate=16000&channels=1&interim_results=false&punctuate=true&model={}",
        s.model
    );
    if s.language != "auto" {
        query.push_str("&language=");
        query.push_str(&s.language)
    }
    let mut socket = connection.open(s, &query)?;
    for block in pcm.chunks(1600) {
        let data = block.iter().flat_map(|x| x.to_le_bytes()).collect();
        socket.send(Message::Binary(data)).map_err(|_| NETWORK)?;
    }
    socket
        .send(Message::Text(r#"{"type":"CloseStream"}"#.into()))
        .map_err(|_| NETWORK)?;
    let mut text = String::new();
    let mut accepted = false;
    let mut last = None;
    for _ in 0..512 {
        match socket.read() {
            Ok(Message::Text(t)) => {
                let v: Value = serde_json::from_str(&t).map_err(|_| INVALID)?;
                match v["type"].as_str() {
                    Some("Results") => {
                        if v["is_final"] == false {
                            continue;
                        }
                        let words = v["channel"]["alternatives"][0]["transcript"]
                            .as_str()
                            .ok_or(INVALID)?
                            .trim();
                        accepted = true;
                        if !words.is_empty() {
                            let position = v["start"].as_f64();
                            if position.is_some()
                                && last
                                    .as_ref()
                                    .is_some_and(|(pos, w)| pos == &position && w == words)
                            {
                                continue;
                            }
                            if !text.is_empty() {
                                text.push(' ')
                            }
                            text.push_str(words);
                            if text.len() > 16384 {
                                return Err(INVALID);
                            }
                            last = Some((position, words.to_owned()));
                        }
                        if v["from_finalize"] == true {
                            break;
                        }
                    }
                    Some("Metadata") => {
                        accepted = true;
                        break;
                    }
                    Some("Error") => return Err(INVALID),
                    _ if v.get("error").is_some() => return Err(INVALID),
                    _ => {}
                }
            }
            Ok(Message::Close(_)) => break,
            Ok(Message::Ping(_)) => socket.flush().map_err(|_| NETWORK)?,
            Ok(Message::Pong(_)) => (),
            Ok(_) => return Err(INVALID),
            Err(_) => return Err(NETWORK),
        }
    }
    if !accepted {
        return Err(INVALID);
    }
    http::transcript(&text, probe)
}
pub(super) fn run(
    s: &Settings,
    pcm: &[i16],
    probe: bool,
    stop: &dyn Fn() -> bool,
) -> Result<String> {
    let (connection, cancel) = ws::connect(s, stop)?;
    thread::scope(|scope| {
        let (sender, receiver) = mpsc::sync_channel(1);
        let worker = thread::Builder::new()
            .name("os-stt-ws".into())
            .spawn_scoped(scope, move || {
                let reply = exchange(connection, s, pcm, probe);
                let _ = sender.send(reply);
            })
            .map_err(|_| NETWORK)?;
        let start = Instant::now();
        let reply = loop {
            let result = receiver.recv_timeout(Duration::from_millis(20));
            if stop() {
                break Err(CANCELLED);
            }
            if start.elapsed() > Duration::from_secs(18) {
                break Err(NETWORK);
            }
            match result {
                Ok(v) => break v,
                Err(mpsc::RecvTimeoutError::Timeout) => (),
                Err(mpsc::RecvTimeoutError::Disconnected) => break Err(NETWORK),
            }
        };
        let _ = cancel.shutdown(Shutdown::Both);
        worker.join().map_err(|_| NETWORK)?;
        reply
    })
}
