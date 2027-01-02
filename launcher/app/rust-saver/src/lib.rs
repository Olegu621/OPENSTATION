mod agents;
mod caption;
mod choreography;
mod display;
mod dsp;
mod equalizer;
#[cfg(not(test))]
mod jni;
mod keys;
mod layout;
mod navigation;
mod pairing;
mod path;
mod playback;
mod sleep;
mod song;
#[path = "../../../../daemon/rust/src/song_request.rs"]
mod song_request;
mod sprites;
mod transport;

/// One evaluation per frame. Field order matches SaverPhases.
struct SaverFrame {
    values: [f32; 7],
}

#[inline]
fn phase(progress: f32, start: f32, end: f32) -> f32 {
    let t = ((progress - start) / (end - start)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// The same timeline is sampled in reverse on wake, including interrupted transitions.
fn os_saver_frame(progress: f32) -> SaverFrame {
    let p = if progress.is_nan() { 0.0 } else { progress };
    SaverFrame {
        values: [
            phase(p, 0.00, 0.90), // wallpaper
            phase(p, 0.08, 0.96), // clock
            phase(p, 0.00, 0.58), // tabs
            phase(p, 0.00, 0.56), // dock
            phase(p, 0.04, 0.68), // side widgets
            phase(p, 0.42, 1.00), // weather and player
            phase(p, 0.18, 0.88), // Alice
        ],
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn limits_and_abi() {
        assert_eq!(core::mem::size_of::<SaverFrame>(), 28);
        for p in [f32::NEG_INFINITY, -1.0, 0.0, f32::NAN] {
            assert_eq!(os_saver_frame(p).values, [0.0; 7]);
        }
        for p in [1.0, 2.0, f32::INFINITY] {
            assert_eq!(os_saver_frame(p).values, [1.0; 7]);
        }
    }

    #[test]
    fn bounded_smooth_and_monotonic() {
        let mut last = [0.0; 7];
        for step in 0..=4096 {
            let frame = os_saver_frame(step as f32 / 4096.0).values;
            for (prev, current) in last.iter().zip(frame) {
                assert!((*prev..=1.0).contains(&current));
                assert!(current - prev < 0.001);
            }
            last = frame;
        }
    }

    #[test]
    fn chrome_leaves_before_details_appear() {
        let [bg, clock, top, dock, widgets, details, alice] = os_saver_frame(0.42).values;
        assert!(top > 0.8 && dock > 0.8 && widgets > 0.6 && details == 0.0);
        assert!(bg > clock && clock > alice && alice > 0.0);
    }
}
