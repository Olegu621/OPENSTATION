//! Home and screensaver share the clock. Coordinates are measured by Android
//! in physical pixels, relative to the stage immediately below the top bar.
use super::os_saver_frame;

#[derive(Default, Copy, Clone)]
pub struct Viewport {
    pub width: i32,
    pub height: i32,
    pub bar_height: i32,
    pub dock_top: i32,
    pub hint_top: i32,
    pub left_edge: i32,
    pub right_edge: i32,
    pub clock_top: i32,
    pub clock_w: i32,
    pub clock_h: i32,
    pub compact: bool,
    pub weather_inset: i32,
    pub player_inset: i32,
}

#[derive(Default, Copy, Clone)]
pub struct Drift {
    pub x: f32,
    pub y: f32,
    pub progress: f32,
}

// One reusable native-order float buffer. Keep the order in SaverPhases.
pub type Placement = [f32; 20];

#[inline]
pub fn place(p: f32, view: Viewport, drift: Drift) -> Placement {
    let [backdrop, clock, top, dock, widgets, details, alice] = os_saver_frame(p).values;
    let width = view.width as f32;
    let height = view.height as f32;
    let bar = view.bar_height as f32;
    let stage = (width / 960.).min(height / 540.);
    let base = (view.clock_w as f32 / 480.).min(view.clock_h as f32 / 272.)
        * if view.compact { 0.66 } else { 1. };
    let zoom = if base > 0. && stage > 0. {
        1. + (1.29 * stage / base - 1.) * clock
    } else {
        1.
    };
    let origin = height * 0.432 - (bar + view.clock_top as f32 + view.clock_h as f32 * 0.5);
    // On dismissal leave the clock exactly where a drift animation paused.
    // Reversing midway must keep both offsets continuous.
    let amount = if drift.progress > 0. && !p.is_nan() {
        (p / drift.progress).clamp(0., 1.)
    } else {
        0.
    };
    let dy = drift.y * amount;
    [
        backdrop,
        clock,
        top,
        dock,
        widgets,
        details,
        alice,
        -bar * top,
        (height - view.dock_top as f32 - bar) * dock,
        (height - view.hint_top as f32 - bar) * dock,
        -(view.left_edge as f32) * widgets,
        (width - view.right_edge as f32) * widgets,
        zoom,
        drift.x * amount,
        origin * clock + dy,
        dy,
        -(1. - details) * view.weather_inset as f32,
        (1. - details) * view.player_inset as f32,
        (1. - alice / 0.45).clamp(0., 1.),
        origin,
    ]
}

#[cfg(test)]
mod tests {
    use super::*;
    fn tv() -> Viewport {
        Viewport {
            width: 1920,
            height: 1080,
            bar_height: 92,
            dock_top: 824,
            hint_top: 706,
            left_edge: 436,
            right_edge: 1484,
            clock_top: 36,
            clock_w: 960,
            clock_h: 544,
            compact: true,
            weather_inset: 20,
            player_inset: 28,
        }
    }

    #[test]
    fn edges_land_outside_the_viewport_and_the_clock_keeps_its_center() {
        let v = tv();
        let a = place(0., v, Drift::default());
        let b = place(1., v, Drift::default());
        assert_eq!(&a[7..12], &[0.; 5]);
        assert_eq!(a[12], 1.);
        assert_eq!(&a[13..19], &[0., 0., 0., -20., 28., 1.]);
        assert_eq!(&b[7..12], &[-92., 164., 282., -436., 436.]);
        assert_eq!(&b[15..19], &[0.; 4]);
        assert!((b[14] + 400. - 1080. * 0.432).abs() < 0.001);
        assert!((b[12] * 0.66 - 1.29).abs() < 0.00001);
        let full = place(
            1.,
            Viewport {
                compact: false,
                ..v
            },
            Drift::default(),
        );
        assert!((full[12] - 1.29).abs() < 0.00001);
    }

    #[test]
    fn reverse_during_drift_and_before_first_measurement() {
        let d = Drift {
            x: 12.,
            y: -8.,
            progress: 1.,
        };
        for i in 1..=128 {
            let p = i as f32 / 128.;
            let current = place(p, tv(), d);
            let reversed = Drift {
                x: current[13],
                y: current[15],
                progress: p,
            };
            assert_eq!(current, place(p, tv(), reversed));
            assert_eq!(place(0., tv(), reversed), place(0., tv(), Drift::default()));
        }
        for tick in [f32::NAN, 0., 0.5, 1.] {
            let f = place(tick, Viewport::default(), d);
            assert!(f.iter().all(|n| n.is_finite()));
            assert_eq!(f[12], 1.);
        }
    }
}
