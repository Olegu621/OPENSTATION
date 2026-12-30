//! Independent decoder fixture. Input must be a silent constant-rate Annex B
//! stream at 1280x720, 30 fps. The example creates no audio track.
use openstation_plugin_panel::mp4::Muxer;
use openstation_plugin_panel::protocol::{
    Profile,
    avc::{AnnexB, HEADER},
};
use std::io::{self, Read, Write};
fn main() -> io::Result<()> {
    let mut args = std::env::args_os().skip(1);
    let mut input = std::fs::File::open(args.next().unwrap())?;
    let mut out = std::fs::File::create_new(args.next().unwrap())?;
    let mut frames = std::fs::File::create_new(args.next().unwrap())?;
    let mut avc = AnnexB::default();
    let mut mux = Muxer::default();
    let mut count = 0u64;
    let mut write = |_, mut packet: Vec<u8>| {
        let ts = count * 1_000_000 / 30;
        packet[1..HEADER].copy_from_slice(&ts.to_be_bytes());
        count += 1;
        frames.write_all(&(packet.len() as u32).to_be_bytes())?;
        frames.write_all(&packet)?;
        let seg = mux
            .packet(Profile::ALL[1], &packet)
            .ok_or(io::ErrorKind::InvalidData)?;
        out.write_all(&seg)
    };
    let mut buf = [0; 257];
    loop {
        let n = input.read(&mut buf)?;
        if n == 0 {
            break;
        }
        avc.push(&buf[..n], &mut write)?;
    }
    avc.finish(write)?;
    out.write_all(&mux.finish(33333).ok_or(io::ErrorKind::InvalidData)?)?;
    println!("muxed {count} video frames");
    Ok(())
}
