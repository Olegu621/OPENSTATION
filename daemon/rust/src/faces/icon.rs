//! Custom task icons may be sent as rows or as one packed bitmap.
//! Render straight into the compositor. Do not construct rows on every tick.
#[repr(C)]
pub struct Color(u8, u8, u8);

fn bitmap(data: &[u8], default: Color, gain: f32, width: usize, target: &mut [[f32; 3]]) {
    let sep = |b: &u8| matches!(b, b'\n' | b';' | b'|');
    let body = data
        .strip_suffix(b"\n")
        .or_else(|| data.strip_suffix(b"|"))
        .or_else(|| data.strip_suffix(b";"))
        .unwrap_or(data);
    let packed = !body.iter().any(sep)
        && body.iter().filter(|b| **b != b'\r').take(2 * width).count() >= 2 * width;
    let (mut x, mut y) = (0, 0);
    for &b in body {
        if b == b'\r' {
            continue;
        }
        if sep(&b) {
            x = 0;
            y += 1;
            continue;
        }
        if x == width {
            if !packed {
                continue;
            }
            x = 0;
            y += 1;
        }
        let Some(p) = target.get_mut(y * width + x) else {
            break;
        };
        x += 1;
        let rgb = match b.to_ascii_lowercase() {
            b'.' | b'0' | b' ' => continue,
            b'r' => [255, 38, 56],
            b'g' => [30, 235, 130],
            b'b' => [40, 145, 255],
            b'c' => [0, 228, 255],
            b'y' => [255, 200, 60],
            b'm' => [210, 75, 255],
            b'w' => [255; 3],
            _ => [default.0, default.1, default.2],
        };
        *p = rgb.map(|c| (c as f32 * gain) as u8 as f32);
    }
}

/// # Safety
/// Caller lends a byte string of the given length and an exclusive array
/// of width × height packed RGB float triples for this synchronous draw.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_face_bitmap(
    data: *const u8,
    len: usize,
    color: Color,
    gain: f32,
    width: u32,
    height: u32,
    target: *mut [f32; 3],
) {
    if data.is_null()
        || target.is_null()
        || !gain.is_finite()
        || !(1..=128).contains(&width)
        || !(1..=128).contains(&height)
        || !(1..=65536).contains(&len)
    {
        return;
    }
    let bytes = unsafe { std::slice::from_raw_parts(data, len) };
    let out = unsafe { std::slice::from_raw_parts_mut(target, (width * height) as usize) };
    bitmap(bytes, color, gain.clamp(0., 1.), width as usize, out);
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rows_rgb_blanks_and_clipping() {
        let mut out = [[1.; 3]; 12];
        bitmap(b"rGc...\r\nB.y|Mww;#0 ", Color(4, 5, 6), 1., 3, &mut out);
        assert_eq!(
            out,
            [
                [255., 38., 56.],
                [30., 235., 130.],
                [0., 228., 255.],
                [40., 145., 255.],
                [1.; 3],
                [255., 200., 60.],
                [210., 75., 255.],
                [255.; 3],
                [255.; 3],
                [4., 5., 6.],
                [1.; 3],
                [1.; 3]
            ]
        );
        let mut bytes = [0u8; 402];
        bytes[0] = b'w';
        bytes[25] = b'r';
        bytes[399] = b'g';
        bytes[400] = b'x';
        bytes[401] = b'\n';
        let mut buf = [[0.; 3]; 402];
        unsafe {
            os_face_bitmap(
                bytes.as_ptr(),
                bytes.len(),
                Color(0, 0, 0),
                0.5,
                25,
                16,
                buf[1..].as_mut_ptr(),
            )
        };
        assert_eq!(buf[0], [0.; 3]);
        assert_eq!(buf[1], [127.; 3]);
        assert_eq!(buf[26], [127., 19., 28.]);
        assert_eq!(buf[400], [15., 117., 65.]);
        assert_eq!(buf[401], [0.; 3]);
    }
}
