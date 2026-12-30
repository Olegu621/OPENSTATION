//! Ambient light does not move. Bake it once at 1/6 width for a single
//! opaque, bilinearly filtered draw instead of three full-size shader passes.
pub const WIDTH: usize = 320;
pub const HEIGHT: usize = 180;
const LIGHTS: [(f32, f32, f32, u32); 3] = [
    (1370., 462., 910., 0x44045b99),
    (1740., 998., 740., 0x4857349a),
    (120., 15., 700., 0x211c739e),
];
pub fn pixels() -> Vec<i32> {
    let mut field = Vec::with_capacity(WIDTH * HEIGHT);
    for j in 0..HEIGHT {
        for i in 0..WIDTH {
            let mut clr = [10., 15., 27.];
            let x = (i as f32 + 0.5) * 6.;
            let y = (j as f32 + 0.5) * 6.;
            for (cx, cy, r, c) in LIGHTS {
                let d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
                if d2 < r * r {
                    let alpha = (1. - d2.sqrt() / r) * ((c >> 24) as f32 / 255.);
                    for (ch, shift) in clr.iter_mut().zip([16, 8, 0]) {
                        *ch += ((((c >> shift) & 255u32) as f32) - *ch) * alpha;
                    }
                }
            }
            field.push(clr.iter().fold(0xffu32, |a, n| (a << 8) | n.round() as u32) as i32);
        }
    }
    field
}
#[test]
fn ambient_layer_is_small_opaque_and_covers_the_screen() {
    let colors = pixels();
    assert_eq!(colors.len(), WIDTH * HEIGHT);
    assert!(colors.iter().all(|n| (*n as u32) >> 24 == 255));
    assert_ne!(colors[0], colors[WIDTH * HEIGHT - 1]);
    assert!(colors.len() * 4 <= 256 * 1024);
}
