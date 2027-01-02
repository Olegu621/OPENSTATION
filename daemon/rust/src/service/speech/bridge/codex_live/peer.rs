//! A single authenticated WebRTC peer. No camera, microphone, system audio
//! device, HTTP credential or arbitrary URL is available on this worker.
use super::{NETWORK, Result};
use opus1::{Application, Channels, OpusDecoder, OpusEncoder, SampleRate};
use std::io::ErrorKind;
use std::net::{Ipv4Addr, SocketAddr, UdpSocket};
use std::time::{Duration, Instant};
use str0m::change::{SdpAnswer, SdpPendingOffer};
use str0m::channel::ChannelId;
use str0m::media::{Direction, MediaKind, MediaTime, Mid};
use str0m::net::{Protocol, Receive};
use str0m::{Candidate, Event, Input, Output, Rtc, RtcConfig};

pub(super) struct Peer {
    pub rtc: Rtc,
    socket: UdpSocket,
    addr: SocketAddr,
}

fn remote_ok(addr: SocketAddr) -> bool {
    let std::net::IpAddr::V4(ip) = addr.ip() else {
        return false;
    };
    if addr.port() == 0 {
        return false;
    }
    if cfg!(test) && ip.is_loopback() {
        return true;
    }
    !(ip.is_unspecified()
        || ip.is_private()
        || ip.is_link_local()
        || ip.is_loopback()
        || ip.is_broadcast()
        || ip.is_multicast()
        || ip.octets()[0] == 0
        || ip.octets()[0] >= 240
        || (ip.octets()[0] == 100 && (64..128).contains(&ip.octets()[1])))
}

impl Peer {
    pub fn new(ip: Ipv4Addr) -> Result<Self> {
        if ip.is_unspecified() || (!cfg!(test) && ip.is_loopback()) {
            return Err(NETWORK);
        }
        let socket = UdpSocket::bind((ip, 0)).map_err(|_| NETWORK)?;
        let addr = socket.local_addr().map_err(|_| NETWORK)?;
        let mut rtc = RtcConfig::new()
            .set_crypto_provider(str0m::crypto::from_feature_flags().into())
            .clear_codecs()
            .enable_opus(true, false)
            .build(Instant::now());
        let local = Candidate::host(addr, "udp").map_err(|_| NETWORK)?;
        rtc.add_local_candidate(local).ok_or(NETWORK)?;
        Ok(Self { rtc, socket, addr })
    }
    pub fn offer(&mut self) -> Result<(Mid, ChannelId, SdpPendingOffer, String)> {
        let mut change = self.rtc.sdp_api();
        let mid = change.add_media(MediaKind::Audio, Direction::SendRecv, None, None, None);
        let id = change.add_channel("oai-events".into());
        let (sdp, pending) = change.apply().ok_or(NETWORK)?;
        Ok((mid, id, pending, sdp.to_sdp_string()))
    }
    pub fn accept(&mut self, pending: SdpPendingOffer, sdp: &str) -> Result<()> {
        if sdp.len() > 65536 || !sdp.starts_with("v=0") || !sdp.contains("a=fingerprint:") {
            return Err(NETWORK);
        }
        let answer = SdpAnswer::from_sdp_string(sdp).map_err(|_| NETWORK)?;
        self.rtc
            .sdp_api()
            .accept_answer(pending, answer)
            .map_err(|_| NETWORK)
    }
    pub fn event(&mut self, until: Instant) -> Result<Option<Event>> {
        let mut buf = [0; 4096];
        loop {
            let at = match self.rtc.poll_output().map_err(peer_error)? {
                Output::Timeout(t) => t.min(until),
                Output::Transmit(packet) => {
                    if remote_ok(packet.destination) {
                        self.socket
                            .send_to(&packet.contents, packet.destination)
                            .map_err(peer_error)?;
                    }
                    continue;
                }
                Output::Event(event) => return Ok(Some(event)),
            };
            let now = Instant::now();
            let timeout = at.saturating_duration_since(now);
            let input = if timeout.is_zero() {
                Input::Timeout(now)
            } else {
                self.socket
                    .set_read_timeout(Some(timeout))
                    .map_err(|_| NETWORK)?;
                match self.socket.recv_from(&mut buf) {
                    Ok((n, source)) if remote_ok(source) => {
                        let Ok(content) = Receive::new(Protocol::Udp, source, self.addr, &buf[..n])
                        else {
                            return Ok(None);
                        };
                        Input::Receive(Instant::now(), content)
                    }
                    Ok(_) => return Ok(None),
                    Err(e)
                        if matches!(
                            e.kind(),
                            ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted
                        ) =>
                    {
                        Input::Timeout(Instant::now())
                    }
                    Err(e) => return Err(peer_error(e)),
                }
            };
            self.rtc.handle_input(input).map_err(peer_error)?;
            if Instant::now() >= until {
                return Ok(None);
            }
        }
    }
    pub fn write(&mut self, id: ChannelId, data: &[u8]) -> Result<()> {
        let mut channel = self.rtc.channel(id).ok_or(NETWORK)?;
        if !channel.write(false, data).map_err(|_| NETWORK)? {
            return Err(NETWORK);
        }
        Ok(())
    }
    pub fn close(&mut self, id: ChannelId) {
        // The channel write queues a packet. Give SCTP a bounded chance to
        // send it before dropping the socket, even for a status-only probe.
        if self.write(id, br#"{"type":"session.close"}"#).is_ok() {
            let deadline = Instant::now() + Duration::from_millis(60);
            while Instant::now() < deadline && self.event(deadline).is_ok() {}
        }
        self.rtc.disconnect();
    }
}

fn peer_error(_error: impl std::fmt::Debug) -> &'static str {
    #[cfg(test)]
    eprintln!("loopback peer failed: {_error:?}");
    NETWORK
}

pub(super) struct Codec {
    encoder: OpusEncoder,
    decoder: OpusDecoder,
    frame: u64,
}

impl Codec {
    pub fn new() -> Result<Self> {
        Ok(Self {
            encoder: OpusEncoder::new(SampleRate::Hz16000, Channels::Mono, Application::Voip)
                .map_err(|_| NETWORK)?,
            decoder: OpusDecoder::new(SampleRate::Hz24000, Channels::Mono).map_err(|_| NETWORK)?,
            frame: 0,
        })
    }
    pub fn send(&mut self, peer: &mut Peer, mid: Mid, pcm: &[i16]) -> Result<()> {
        let mut frame = [0i16; 320];
        let n = pcm.len().min(frame.len());
        frame[..n].copy_from_slice(&pcm[..n]);
        let mut packet = [0u8; 1275];
        let size = self
            .encoder
            .encode_i16(&frame, 320, &mut packet)
            .map_err(|_| NETWORK)?;
        let writer = peer.rtc.writer(mid).ok_or(NETWORK)?;
        let pt = writer.payload_params().next().ok_or(NETWORK)?.pt();
        writer
            .write(
                pt,
                Instant::now(),
                MediaTime::from_millis(self.frame * 20),
                &packet[..size],
            )
            .map_err(|_| NETWORK)?;
        self.frame += 1;
        Ok(())
    }
    pub fn decode(&mut self, data: &[u8]) -> Result<Vec<i16>> {
        let mut samples = vec![0; 2880];
        let n = self
            .decoder
            .decode_i16(data, 2880, &mut samples)
            .map_err(|_| NETWORK)?;
        samples.truncate(n);
        Ok(samples)
    }
}

pub(super) const FRAME: Duration = Duration::from_millis(20);
