//! Translate Android playback events into local acknowledgements. The Android
//! main looper owns the sequence. Network work receives only numbers and flags.
mod plan;
mod queue;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Event {
    Start,
    Online(i32, bool),
    Piece(i32, i32),
    Finish(i32),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Packet {
    Part(i64, i32),
    End(i64, bool),
}

impl Packet {
    fn bytes(self) -> Vec<u8> {
        use serde_json::json;
        let v = match self {
            Self::Part(id, number) => json!({"cmd":"local_speech_part","id":id,"index":number}),
            Self::End(id, played) => json!({"cmd":"local_speech_done","id":id,"played":played}),
        };
        v.to_string().into_bytes()
    }
}

#[derive(Default)]
struct Playback {
    id: i64,
    count: i32,
    completed: i32,
    incomplete: bool,
    truncated: bool,
    online: bool,
    queue: queue::Queue,
}

impl Playback {
    fn event(&mut self, id: i64, event: Event) -> Option<Packet> {
        if id <= 0 {
            return None;
        }
        if event == Event::Start {
            *self = Self {
                id,
                ..Self::default()
            };
            return None;
        }
        if id != self.id {
            return None;
        }
        match event {
            Event::Start => None,
            Event::Online(n, full) => {
                if self.online || self.completed > 0 || !(1..=12).contains(&n) {
                    self.incomplete = true;
                    return None;
                }
                self.online = true;
                self.count = n;
                self.truncated |= !full;
                None
            }
            Event::Piece(index, count) => {
                if self.incomplete
                    || !(1..=12).contains(&count)
                    || index != self.completed
                    || index >= count
                    || (self.count != 0 && self.count != count)
                {
                    self.incomplete = true;
                    return None;
                }
                self.count = count;
                self.completed += 1;
                // The final onCompletion immediately calls finish, so it only
                // needs one packet. Earlier parts refresh the stall watchdog.
                (self.completed < self.count).then_some(Packet::Part(id, self.completed))
            }
            Event::Finish(kind) => {
                let played = !self.incomplete
                    && !self.truncated
                    && match kind {
                        1 => !self.online && self.count == 0, // Android TextToSpeech.onDone
                        2 => self.count > 0 && self.completed == self.count,
                        _ => false, // cancelled, error or a bundled fallback
                    };
                *self = Self::default();
                Some(Packet::End(id, played))
            }
        }
    }
}

#[cfg(target_os = "android")]
mod android {
    use super::*;
    use jni::{
        JNIEnv,
        objects::{JObject, JString},
        sys::{jboolean, jint, jlong, jobjectArray},
    };
    use std::{
        cell::RefCell,
        net::{Ipv4Addr, UdpSocket},
        sync::{
            OnceLock,
            mpsc::{self, SyncSender},
        },
    };

    thread_local! {
        static PLAYER: RefCell<Playback> = RefCell::default();
    }

    fn send(packet: Packet) {
        static TX: OnceLock<Option<SyncSender<Packet>>> = OnceLock::new();
        let tx = TX.get_or_init(|| {
            let (tx, rx) = mpsc::sync_channel::<Packet>(32);
            std::thread::Builder::new()
                .name("OS-SpeechAck".into())
                .spawn(move || {
                    let mut socket = None;
                    for packet in rx {
                        let Some(s) = socket
                            .take()
                            .or_else(|| UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).ok())
                        else {
                            continue;
                        };
                        if s.send_to(&packet.bytes(), (Ipv4Addr::LOCALHOST, 8087))
                            .is_ok()
                        {
                            socket = Some(s);
                        }
                    }
                })
                .ok()
                .map(|_| tx)
        });
        if let Some(tx) = tx {
            // Missing receipts leave automatic listening off. Never block UI.
            let _ = tx.try_send(packet);
        }
    }

    #[unsafe(no_mangle)]
    pub extern "system" fn Java_com_openstation_launcher_LocalSpeechEvents_begin(
        _: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        truncated: jboolean,
    ) {
        PLAYER.with_borrow_mut(|s| {
            s.event(id, Event::Start);
            s.truncated = truncated != 0;
        });
    }

    fn urls(mut env: JNIEnv<'_>, id: i64, raw: JString<'_>) -> jni::errors::Result<jobjectArray> {
        let text: String = env.get_string(&raw)?.into();
        let clean = plan::clean(&text);
        let (pieces, full) = plan::parts(&clean, 180);
        let count = pieces.len() as i32;
        let array = env.new_object_array(count, "java/lang/String", JObject::null())?;
        for (i, piece) in pieces.into_iter().enumerate() {
            let url = env.auto_local(env.new_string(plan::url(piece))?);
            env.set_object_array_element(&array, i as i32, url)?;
        }
        PLAYER.with_borrow_mut(|s| s.event(id, Event::Online(count, full)));
        Ok(array.into_raw())
    }

    #[unsafe(no_mangle)]
    pub extern "system" fn Java_com_openstation_launcher_LocalSpeechEvents_online(
        env: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        text: JString<'_>,
    ) -> jobjectArray {
        urls(env, id, text).unwrap_or(std::ptr::null_mut())
    }

    #[unsafe(no_mangle)]
    pub extern "system" fn Java_com_openstation_launcher_LocalSpeechEvents_loaded(
        _: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        index: jint,
        ok: jboolean,
    ) -> jint {
        media(id, index, queue::Notice::Loaded(ok != 0))
    }

    #[unsafe(no_mangle)]
    pub extern "system" fn Java_com_openstation_launcher_LocalSpeechEvents_played(
        _: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        index: jint,
        ok: jboolean,
    ) -> jint {
        media(id, index, queue::Notice::Played(ok != 0))
    }

    fn media(id: i64, index: i32, event: queue::Notice) -> jint {
        let (next, packet) = PLAYER.with_borrow_mut(|s| s.media(id, index, event));
        if let Some(p) = packet {
            send(p);
        }
        next.android()
    }

    #[unsafe(no_mangle)]
    pub extern "system" fn Java_com_openstation_launcher_LocalSpeechEvents_end(
        _: JNIEnv<'_>,
        _: JObject<'_>,
        id: jlong,
        kind: jint,
    ) {
        if let Some(p) = PLAYER.with_borrow_mut(|s| s.event(id, Event::Finish(kind))) {
            send(p);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::{Event::*, Packet::*, *};
    use serde_json::Value;

    #[test]
    fn truncated_or_abandoned_engines_cannot_complete_after_a_fallback_starts() {
        let mut s = Playback::default();
        s.event(32, Start);
        s.truncated = true;
        assert_eq!(s.event(32, Finish(1)), Some(End(32, false)));
        s.event(33, Start);
        s.event(33, Online(3, true));
        assert_eq!(s.event(33, Finish(1)), Some(End(33, false)));
        s.event(34, Start);
        s.event(34, Online(2, false));
        assert_eq!(s.event(34, Piece(0, 2)), Some(Part(34, 1)));
        s.event(34, Piece(1, 2));
        assert_eq!(s.event(34, Finish(2)), Some(End(34, false)));
        s.event(35, Start);
        s.event(35, Online(2, true));
        s.event(35, Piece(0, 2));
        s.event(35, Piece(1, 2));
        assert_eq!(s.event(35, Finish(2)), Some(End(35, true)));
    }

    #[test]
    fn only_a_complete_ordered_sequence_proves_media_playback() {
        for missing in 0..=4 {
            let mut s = Playback::default();
            s.event(9, Start);
            for i in 0..4 {
                if i != missing {
                    let p = s.event(9, Piece(i, 4));
                    if i < missing && i < 3 {
                        assert_eq!(p, Some(Part(9, i + 1)));
                    }
                }
            }
            assert_eq!(s.event(9, Finish(2)), Some(End(9, missing == 4)));
            assert_eq!(s.event(9, Finish(2)), None);
        }
    }

    #[test]
    fn stop_clip_error_reordered_and_replaced_utterances_never_count_as_heard() {
        let mut s = Playback::default();
        for kind in [0, -1, 9, 2] {
            s.event(21, Start);
            assert_eq!(s.event(21, Finish(kind)), Some(End(21, false)));
        }
        s.event(22, Start);
        s.event(23, Start);
        assert_eq!(s.event(22, Finish(1)), None);
        assert_eq!(s.event(23, Finish(1)), Some(End(23, true)));
        for bad in [Piece(0, 2), Piece(1, 3), Piece(1, 13), Piece(-1, 2)] {
            s.event(24, Start);
            s.event(24, Piece(0, 2));
            assert_eq!(s.event(24, bad), None);
            s.event(24, Piece(1, 2));
            assert_eq!(s.event(24, Finish(2)), Some(End(24, false)));
        }
        s.event(25, Start);
        s.event(25, Piece(0, 1));
        assert_eq!(s.event(25, Finish(0)), Some(End(25, false)));
    }

    #[test]
    fn packets_keep_legacy_completion_and_never_look_like_24_float_audio_bands() {
        for id in [1, 100_000, 9_007_199_254_740_991] {
            for packet in [Part(id, 11), End(id, false), End(id, true)] {
                let bytes = packet.bytes();
                assert!(bytes.len() < 24 * size_of::<f32>());
                let v: Value = serde_json::from_slice(&bytes).unwrap();
                assert_eq!(v["id"], id);
                match packet {
                    Part(_, part) => {
                        assert_eq!(v["cmd"], "local_speech_part");
                        assert_eq!(v["index"], part);
                    }
                    End(_, played) => {
                        assert_eq!(v["cmd"], "local_speech_done");
                        assert_eq!(v["played"], played);
                    }
                }
            }
        }
    }
}
