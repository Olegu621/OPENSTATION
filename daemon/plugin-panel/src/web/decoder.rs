//! Prefer low-latency WebCodecs. On LAN HTTP or WebViews without those
//! bindings, feed the same H.264 pictures to a muted MediaSource player.
use super::net::Listener;
use crate::mp4::Muxer;
use crate::protocol::{
    Profile,
    avc::{self, HEADER},
};
use js_sys::{Array, Function, Object, Reflect, Uint8Array};
use std::{
    cell::{Cell, RefCell},
    collections::VecDeque,
    rc::Rc,
};
use wasm_bindgen::{JsCast, prelude::*};
use wasm_bindgen_futures::{JsFuture, spawn_local};
use web_sys::{
    HtmlCanvasElement, HtmlVideoElement, MediaSource, MediaSourceReadyState, SourceBuffer, Url,
};

pub type Draw = Result<(), &'static str>;
fn get(obj: &JsValue, key: &str) -> Result<JsValue, JsValue> {
    Reflect::get(obj, &JsValue::from_str(key))
}
fn method(obj: &JsValue, key: &str) -> Result<Function, JsValue> {
    get(obj, key)?.dyn_into()
}
fn set(obj: &JsValue, key: &str, v: &JsValue) -> Result<(), JsValue> {
    Reflect::set(obj, &key.into(), v).map(|_| ())
}

pub struct Decoder {
    handle: JsValue,
    chunk: Function,
    decode: Function,
    failed: Rc<Cell<bool>>,
    _frame: Closure<dyn FnMut(JsValue)>,
    _error: Closure<dyn FnMut(JsValue)>,
}
impl Decoder {
    fn new(codec: &str, p: Profile, canvas: &HtmlCanvasElement) -> Result<Self, JsValue> {
        let global = js_sys::global();
        let decoder = method(&global, "VideoDecoder")?;
        let chunk = method(&global, "EncodedVideoChunk")?;
        let ctx = canvas.get_context("2d")?.ok_or(JsValue::NULL)?;
        let draw = method(&ctx, "drawImage")?;
        canvas.set_width(p.width as u32);
        canvas.set_height(p.height as u32);
        let failed = Rc::new(Cell::new(false));
        let warn = failed.clone();
        let frame = Closure::<dyn FnMut(JsValue)>::new(move |f: JsValue| {
            if draw.call3(&ctx, &f, &0.into(), &0.into()).is_err() {
                warn.set(true);
            }
            if let Ok(close) = method(&f, "close") {
                let _ = close.call0(&f);
            }
        });
        let warn = failed.clone();
        let error = Closure::<dyn FnMut(JsValue)>::new(move |_| warn.set(true));
        let opts = Object::new();
        set(&opts, "output", frame.as_ref())?;
        set(&opts, "error", error.as_ref())?;
        let handle = Reflect::construct(&decoder, &Array::of1(&opts))?;
        let decode = method(&handle, "decode")?;
        let mut d = Self {
            handle,
            chunk,
            decode,
            failed,
            _frame: frame,
            _error: error,
        };
        d.configure(codec)?;
        Ok(d)
    }
    fn configure(&mut self, codec: &str) -> Result<(), JsValue> {
        let c = Object::new();
        set(&c, "codec", &codec.into())?;
        set(&c, "optimizeForLatency", &true.into())?;
        method(&self.handle, "configure")?.call1(&self.handle, &c)?;
        Ok(())
    }
    fn packet(&self, p: &[u8]) -> Result<(), JsValue> {
        if self.failed.get()
            || get(&self.handle, "decodeQueueSize")?
                .as_f64()
                .unwrap_or(0.0)
                > 20.0
        {
            return Err(JsValue::NULL);
        }
        let ts = avc::timestamp(p).ok_or(JsValue::NULL)?;
        let options = Object::new();
        set(
            &options,
            "type",
            &JsValue::from_str(if p[0] == 1 { "key" } else { "delta" }),
        )?;
        set(&options, "timestamp", &JsValue::from_f64(ts as f64))?;
        let data = Uint8Array::from(&p[HEADER..]);
        set(&options, "data", &data)?;
        let chunk = Reflect::construct(&self.chunk, &Array::of1(&options))?;
        self.decode.call1(&self.handle, &chunk)?;
        Ok(())
    }
}
impl Drop for Decoder {
    fn drop(&mut self) {
        if let Ok(close) = method(&self.handle, "close") {
            let _ = close.call0(&self.handle);
        }
    }
}

struct Queue {
    source: MediaSource,
    video: HtmlVideoElement,
    mime: String,
    buffer: Option<SourceBuffer>,
    events: Vec<Listener>,
    segments: VecDeque<Vec<u8>>,
    bytes: usize,
    failed: bool,
    played: bool,
    cleaned: f64,
}
impl Queue {
    fn open(owner: &Rc<RefCell<Self>>) {
        let mut q = owner.borrow_mut();
        if q.buffer.is_some() {
            return;
        }
        let Ok(buffer) = q.source.add_source_buffer(&q.mime) else {
            q.failed = true;
            return;
        };
        let weak = Rc::downgrade(owner);
        q.events.push(Listener::new(&buffer, "updateend", move |_| {
            if let Some(q) = weak.upgrade() {
                q.borrow_mut().pump();
            }
        }));
        let weak = Rc::downgrade(owner);
        q.events.push(Listener::new(&buffer, "error", move |_| {
            if let Some(q) = weak.upgrade() {
                q.borrow_mut().failed = true;
            }
        }));
        q.buffer = Some(buffer);
        q.pump();
    }
    fn pump(&mut self) {
        let Some(buf) = &self.buffer else {
            return;
        };
        if self.failed || buf.updating() || self.source.ready_state() != MediaSourceReadyState::Open
        {
            return;
        }
        if let Ok(ranges) = buf.buffered() {
            let count = ranges.length();
            if count != 0 {
                let edge = ranges.end(count - 1).unwrap_or_default();
                if edge > 0.08 && !self.played {
                    self.played = true;
                    if let Ok(p) = self.video.play() {
                        spawn_local(async move {
                            let _ = JsFuture::from(p).await;
                        });
                    }
                }
                let lag = edge - self.video.current_time();
                if lag > 0.64 {
                    self.video.set_current_time((edge - 0.14).max(0.0));
                }
                if edge > self.cleaned + 16.0 {
                    self.cleaned = edge - 6.0;
                    if buf.remove(0.0, self.cleaned).is_ok() {
                        return;
                    }
                }
            }
        }
        if let Some(mut data) = self.segments.pop_front() {
            self.bytes -= data.len();
            self.failed = buf.append_buffer_with_u8_array(&mut data).is_err();
        }
    }
}

pub struct Media {
    mux: Muxer,
    profile: Profile,
    q: Rc<RefCell<Queue>>,
    url: String,
}
impl Media {
    fn new(codec: &str, profile: Profile, video: &HtmlVideoElement) -> Result<Self, &'static str> {
        let mime = format!("video/mp4; codecs=\"{codec}\"");
        if !get(&js_sys::global(), "MediaSource").is_ok_and(|m| m.is_function())
            || !MediaSource::is_type_supported(&mime)
        {
            return Err("unsupported");
        }
        let source = MediaSource::new().map_err(|_| "unsupported")?;
        let url = Url::create_object_url_with_source(&source).map_err(|_| "unsupported")?;
        let q = Rc::new(RefCell::new(Queue {
            source: source.clone(),
            video: video.clone(),
            mime,
            buffer: None,
            events: Vec::new(),
            segments: VecDeque::new(),
            bytes: 0,
            failed: false,
            played: false,
            cleaned: 0.0,
        }));
        let weak = Rc::downgrade(&q);
        q.borrow_mut()
            .events
            .push(Listener::new(&source, "sourceopen", move |_| {
                if let Some(q) = weak.upgrade() {
                    Queue::open(&q);
                }
            }));
        video.set_muted(true);
        video.set_src(&url);
        Ok(Self {
            mux: Muxer::default(),
            profile,
            q,
            url,
        })
    }
    fn packet(&mut self, p: &[u8]) -> Draw {
        let mut q = self.q.borrow_mut();
        if q.failed
            || q.segments.len() > 100
            || q.bytes > 8 * 1024 * 1024
            || q.video.error().is_some()
        {
            return Err("decode");
        }
        let segment = self.mux.packet(self.profile, p).ok_or("invalid_video")?;
        q.bytes += segment.len();
        q.segments.push_back(segment);
        q.pump();
        Ok(())
    }
}
impl Drop for Media {
    fn drop(&mut self) {
        let mut state = self.q.borrow_mut();
        state.events.clear();
        let _ = state.video.pause();
        let _ = state.video.remove_attribute("src");
        state.video.load();
        let _ = Url::revoke_object_url(&self.url);
    }
}

pub enum Player {
    Codecs(Decoder),
    Media(Media),
}
impl Player {
    pub fn new(
        codec: &str,
        p: Profile,
        canvas: &HtmlCanvasElement,
        video: &HtmlVideoElement,
        fallback: bool,
    ) -> Result<Self, &'static str> {
        if codec.len() != 11
            || !codec.starts_with("avc1.")
            || !codec[5..].bytes().all(|c| c.is_ascii_hexdigit())
        {
            return Err("invalid_video");
        }
        if !fallback {
            if let Ok(d) = Decoder::new(codec, p, canvas) {
                canvas.set_hidden(false);
                video.set_hidden(true);
                return Ok(Self::Codecs(d));
            }
        }
        let m = Media::new(codec, p, video)?;
        canvas.set_hidden(true);
        video.set_hidden(false);
        Ok(Self::Media(m))
    }
    pub fn packet(&mut self, bytes: &[u8]) -> Draw {
        match self {
            Self::Codecs(d) => d.packet(bytes).map_err(|_| "fallback"),
            Self::Media(m) => m.packet(bytes),
        }
    }
}
