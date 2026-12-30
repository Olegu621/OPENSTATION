//! DNS messages used by the assistant's A record lookups.
//! All packet buffers belong to the caller. Never follow a forward pointer.
const MAX_QUESTION: usize = 259;
const MAX_RECORDS: usize = 128;
const A_IN: [u8; 4] = [0, 1, 0, 1];

fn question(domain: &[u8], output: &mut [u8]) -> Option<usize> {
    if domain.len() > 253 || output.len() < domain.len() + 6 || domain.contains(&0) {
        return None;
    }
    let mut pos = 0;
    for label in domain.split(|&v| v == b'.') {
        if label.is_empty() || label.len() > 63 {
            return None;
        }
        output[pos] = label.len() as u8;
        pos += 1;
        output[pos..pos + label.len()].copy_from_slice(label);
        pos += label.len();
    }
    output[pos] = 0;
    output[pos + 1..pos + 5].copy_from_slice(&A_IN);
    Some(pos + 5)
}

fn packet(id: u16, q: &[u8], out: &mut [u8]) -> Option<usize> {
    if !(7..=MAX_QUESTION).contains(&q.len()) || out.len() < q.len() + 12 {
        return None;
    }
    out[..2].copy_from_slice(&id.to_be_bytes());
    out[2..12].copy_from_slice(&[1, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
    out[12..12 + q.len()].copy_from_slice(q);
    Some(q.len() + 12)
}

fn b64(data: &[u8], output: &mut [u8]) -> Option<usize> {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    let size = data.len().checked_mul(4)?.div_ceil(3);
    if output.len() < size {
        return None;
    }
    for (bytes, dst) in data.chunks(3).zip(output[..size].chunks_mut(4)) {
        let block = u32::from_be_bytes([
            0,
            bytes[0],
            bytes.get(1).copied().unwrap_or(0),
            bytes.get(2).copied().unwrap_or(0),
        ]);
        for (i, p) in dst.iter_mut().enumerate() {
            *p = TABLE[((block >> (18 - 6 * i)) & 63) as usize];
        }
    }
    Some(size)
}

/// # Safety
/// Caller provides disjoint byte ranges, readable input and writable output.
/// Output never aliases the source and lives through this synchronous call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_dns_encode(
    kind: u32,
    id: u16,
    src: *const u8,
    len: usize,
    dst: *mut u8,
    cap: usize,
) -> usize {
    if src.is_null() || dst.is_null() || len > 65535 || cap > isize::MAX as usize {
        return 0;
    }
    // SAFETY: checked sizes and the caller lends these separate buffers.
    let (src, dst) = unsafe {
        (
            std::slice::from_raw_parts(src, len),
            std::slice::from_raw_parts_mut(dst, cap),
        )
    };
    match kind {
        0 => question(src, dst),
        1 => packet(id, src, dst),
        2 => b64(src, dst),
        _ => None,
    }
    .unwrap_or(0)
}

fn number(bytes: &[u8], off: usize) -> Option<usize> {
    Some(u16::from_be_bytes(bytes.get(off..off + 2)?.try_into().ok()?) as usize)
}

// Decode into length-prefixed lowercase labels. A literal dot in one label
// must not compare equal to a separator between two different labels.
fn name(bytes: &[u8], cursor: &mut usize) -> Option<Vec<u8>> {
    let mut pos = *cursor;
    let mut hops = 0;
    let mut full = Vec::with_capacity(64);
    loop {
        let n = *bytes.get(pos)? as usize;
        if n & 0xc0 == 0xc0 {
            let ptr = number(bytes, pos)? & 0x3fff;
            if ptr < 12 || ptr >= pos || hops >= 32 {
                return None;
            }
            if hops == 0 {
                *cursor = pos + 2;
            }
            hops += 1;
            pos = ptr;
            continue;
        }
        if n > 63 || full.len() + n + 1 > 255 {
            return None;
        }
        pos += 1;
        full.push(n as u8);
        if n == 0 {
            if hops == 0 {
                *cursor = pos;
            }
            return Some(full);
        }
        let label = bytes.get(pos..pos + n)?;
        full.extend(label.iter().map(u8::to_ascii_lowercase));
        pos += n;
    }
}

fn routable(ip: [u8; 4]) -> bool {
    !matches!(
        ip,
        [0 | 10 | 127 | 224..=255, ..]
            | [169, 254, ..]
            | [172, 16..=31, ..]
            | [192, 168, ..]
            | [100, 64..=127, ..]
            | [198, 18..=19, ..]
    )
}

fn parse(input: &[u8], id: u16, q: &[u8], out: &mut [u32]) -> Option<usize> {
    if !(7..=MAX_QUESTION).contains(&q.len())
        || !q.ends_with(&A_IN)
        || input.len() < 12 + q.len()
        || number(input, 0)? != id as usize
        || input[2] & 0xfa != 0x80
        || input[3] & 0xf != 0
        || number(input, 4)? != 1
        || !input[12..12 + q.len()].eq_ignore_ascii_case(q)
    {
        return None;
    }
    let count = number(input, 6)?;
    if count == 0 || count > MAX_RECORDS || count > (input.len() - 12 - q.len()) / 11 {
        return None;
    }
    let mut off = 12;
    let root = name(input, &mut off)?;
    if off + 4 != 12 + q.len() {
        return None;
    }
    off += 4;
    let mut aliases = Vec::new();
    let mut addresses = Vec::new();
    for _ in 0..count {
        let owner = name(input, &mut off)?;
        let ty = number(input, off)?;
        let class = number(input, off + 2)?;
        let size = number(input, off + 8)?;
        off += 10;
        let end = off + size;
        let body = input.get(off..end)?;
        if class == 1 {
            match ty {
                1 => {
                    let ipv4: [u8; 4] = body.try_into().ok()?;
                    if routable(ipv4) {
                        addresses.push((owner, u32::from_ne_bytes(ipv4)));
                    }
                }
                5 => {
                    let target = name(input, &mut off)?;
                    if off != end {
                        return None;
                    }
                    aliases.push((owner, target));
                }
                _ => {}
            }
        }
        off = end;
    }
    // Answers can be out of order. Never use an unrelated A record just
    // because it happened to follow the requested name in the same packet.
    let mut valid = vec![&root];
    for _ in 0..16 {
        let mut added = false;
        for (from, to) in &aliases {
            if valid.contains(&from) && !valid.contains(&to) {
                valid.push(to);
                added = true;
            }
        }
        if !added {
            break;
        }
    }
    let mut n = 0;
    for (owner, addr) in addresses {
        if n == out.len() {
            break;
        }
        if valid.contains(&&owner) && !out[..n].contains(&addr) {
            out[n] = addr;
            n += 1;
        }
    }
    Some(n)
}

/// # Safety
/// Both inputs are immutable for the call. Output is a disjoint, aligned
/// array of initialized u32s. Addresses are returned in network byte order.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_dns_parse(
    p: *const u8,
    n: usize,
    id: u16,
    q: *const u8,
    len: usize,
    dst: *mut u32,
    cap: usize,
) -> usize {
    if p.is_null()
        || q.is_null()
        || dst.is_null()
        || n > 65535
        || len > MAX_QUESTION
        || cap > MAX_RECORDS
    {
        return 0;
    }
    // SAFETY: sizes checked, storage provided by the caller as described above.
    let (p, q, out) = unsafe {
        (
            std::slice::from_raw_parts(p, n),
            std::slice::from_raw_parts(q, len),
            std::slice::from_raw_parts_mut(dst, cap),
        )
    };
    parse(p, id, q, out).unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn q() -> Vec<u8> {
        vec![1, b'x', 0, 0, 1, 0, 1]
    }
    fn reply(n: u8) -> Vec<u8> {
        let mut b = vec![0x12, 0x34, 0x81, 0x80, 0, 1, 0, n, 0, 0, 0, 0];
        b.extend(q());
        b
    }
    fn a(b: &mut Vec<u8>, name: &[u8], ip: [u8; 4]) {
        b.extend(name);
        b.extend([0, 1, 0, 1, 0, 0, 0, 30, 0, 4]);
        b.extend(ip);
    }
    fn result(b: &[u8]) -> Vec<[u8; 4]> {
        let mut out = [0; 32];
        let n = parse(b, 0x1234, &q(), &mut out).unwrap_or(0);
        out[..n].iter().map(|x| x.to_ne_bytes()).collect()
    }
    #[test]
    fn domain_limits() {
        let mut b = [0; MAX_QUESTION];
        for d in ["", ".x", "x.", "x..a", "ab\0x", &"a".repeat(64)] {
            assert_eq!(question(d.as_bytes(), &mut b), None);
        }
        assert_eq!(question(b"x", &mut b), Some(7));
        assert_eq!(b[..7], q());
        let d = [
            "x".repeat(63),
            "y".repeat(63),
            "z".repeat(63),
            "w".repeat(61),
        ]
        .join(".");
        assert_eq!(question(d.as_bytes(), &mut b), Some(259));
        assert_eq!(question((d + "e").as_bytes(), &mut b), None);
        assert!(packet(12, &q(), &mut b[..18]).is_none());
        assert_eq!(b64(&[0xfb, 0xff], &mut b), Some(3));
        assert_eq!(&b[..3], b"-_8");
    }
    #[test]
    fn aliases_and_unrelated_owners() {
        let mut b = reply(5);
        a(&mut b, &[1, b'p', 0], [8, 8, 4, 4]);
        a(&mut b, &[1, b'y', 0], [1, 1, 1, 1]);
        b.extend([0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 30, 0, 3, 1, b'P', 0]);
        a(&mut b, &[0xc0, 12], [10, 0, 0, 1]);
        a(&mut b, &[0xc0, 12], [8, 8, 4, 4]);
        b[13] = b'X';
        assert_eq!(result(&b), [[8, 8, 4, 4]]);
        for i in 0..b.len() {
            assert!(result(&b[..i]).is_empty());
        }
        b[13] = b'q';
        assert!(result(&b).is_empty());
    }
    #[test]
    fn malformed_owner_or_bad_header() {
        for n in [[0xc0, 19], [0xc0, 240], [0xc0, 0], [64, 0], [0xc0, 18]] {
            let mut b = reply(1);
            a(&mut b, &n, [8, 8, 8, 8]);
            assert!(result(&b).is_empty());
        }
        for (i, v) in [(0, 99), (2, 0), (2, 0x83), (3, 3), (5, 2), (7, 255)] {
            let mut b = reply(1);
            a(&mut b, &[0xc0, 12], [8, 8, 8, 8]);
            b[i] = v;
            assert!(result(&b).is_empty());
        }
    }
    #[test]
    fn ignore_private_and_shared_networks() {
        for ip in [
            [0, 0, 0, 0],
            [127, 0, 0, 1],
            [224, 0, 0, 1],
            [100, 64, 1, 1],
            [169, 254, 1, 2],
            [198, 19, 0, 1],
            [192, 168, 0, 1],
            [172, 31, 255, 255],
        ] {
            let mut b = reply(1);
            a(&mut b, &[0xc0, 12], ip);
            assert!(result(&b).is_empty());
        }
    }
}
