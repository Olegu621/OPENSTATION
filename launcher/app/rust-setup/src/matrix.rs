//! QR modules, including the mandatory white quiet zone. No network service.
pub struct Matrix {
    pub side: usize,
    pub cells: Vec<bool>,
}
impl Matrix {
    pub fn new(target: &str) -> Option<Self> {
        if target.is_empty() || target.len() > 512 {
            return None;
        }
        let code = qrcode::QrCode::with_error_correction_level(target, qrcode::EcLevel::M).ok()?;
        let n = code.width();
        let side = n + 8;
        let mut cells = vec![false; side * side];
        for y in 0..n {
            for x in 0..n {
                cells[(y + 4) * side + x + 4] = code[(x, y)] == qrcode::Color::Dark;
            }
        }
        Some(Self { side, cells })
    }
}
