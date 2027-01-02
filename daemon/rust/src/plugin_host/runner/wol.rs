use std::net::{Ipv4Addr, SocketAddrV4, UdpSocket};

pub(super) const MAC_ERROR: &str = "Invalid MAC address (expected AA:BB:CC:DD:EE:FF)";
pub(super) const IP_ERROR: &str = "Invalid broadcast IP address";

pub(super) fn packet(raw: &str) -> Result<[u8; 102], &'static str> {
    let mut mac = [0u8; 6];
    let mut count = 0;
    for c in raw.bytes() {
        if matches!(c, b' ' | b':' | b'-') {
            continue;
        }
        let nibble = (c as char).to_digit(16).ok_or(MAC_ERROR)? as u8;
        let byte = mac.get_mut(count / 2).ok_or(MAC_ERROR)?;
        *byte = (*byte << 4) | nibble;
        count += 1;
    }
    if count != 12 {
        return Err(MAC_ERROR);
    }
    let mut pkt = [0xff; 102];
    for chunk in pkt[6..].as_chunks_mut::<6>().0 {
        chunk.copy_from_slice(&mac);
    }
    Ok(pkt)
}

pub(super) fn send(raw: &str, broadcast: &str, port: i32) -> Result<(), String> {
    let payload = packet(raw)?;
    let address = if broadcast.is_empty() {
        Ipv4Addr::BROADCAST
    } else {
        broadcast.parse::<Ipv4Addr>().map_err(|_| IP_ERROR)?
    };
    let address = SocketAddrV4::new(address, port.clamp(1, 65535) as u16);
    let sock =
        UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).map_err(|e| format!("socket() failed: {e}"))?;
    sock.set_broadcast(true)
        .map_err(|e| format!("SO_BROADCAST failed: {e}"))?;
    let mut delivered = false;
    let mut error = None;
    for _ in 0..3 {
        match sock.send_to(&payload, address) {
            Ok(n) if n == payload.len() => delivered = true,
            Ok(_) => {}
            Err(e) => error = Some(e),
        }
    }
    if delivered {
        Ok(())
    } else if let Some(e) = error {
        Err(format!("sendto() failed: {e}"))
    } else {
        Err("sendto() failed: short packet".into())
    }
}
