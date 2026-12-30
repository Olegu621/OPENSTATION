use super::ffi::*;
use super::*;
use std::collections::BTreeSet;
use std::time::Instant;

fn sample(mood: i32, time: f64, voice: f32) -> Frame {
    Frame {
        mood,
        time,
        gaze_x: 0.0,
        gaze_y: 0.0,
        lid: 1.0,
        voice,
        background: true,
        glitches: true,
        effects: true,
        emotions: true,
        ..Frame::default()
    }
}

#[test]
fn catalogue_roundtrips_and_unknown_names_do_not_activate() {
    let mut keys = BTreeSet::new();
    for (index, (key, title)) in NAMES.iter().enumerate() {
        assert!(keys.insert(key.to_bytes()));
        assert!(!title.is_empty());
        assert_eq!(
            unsafe { os_face_id(key.as_ptr().cast(), key.to_bytes().len()) },
            index as i32
        );
        assert_eq!(unsafe { CStr::from_ptr(os_face_name(index as i32)) }, *key);
    }
    assert_eq!(keys.len(), 27);
    assert_eq!(id(b"none"), Some(25));
    assert_eq!(id(b"mishanya"), Some(26));
    for v in [
        b"".as_slice(),
        b"kitty",
        b"auto",
        b"pixels",
        b"robot\0cat",
        b"none ",
    ] {
        assert_eq!(unsafe { os_face_id(v.as_ptr(), v.len()) }, -1);
    }
    assert_eq!(unsafe { os_face_id(std::ptr::null(), 32) }, -1);
    assert_eq!(unsafe { CStr::from_ptr(os_face_name(-1)) }, c"classic");
}

#[test]
fn monochrome_poses_read_distinctly_and_move_with_voice() {
    let mut seen = BTreeSet::new();
    for index in (FIRST..NAMES.len()).filter(|&i| i != CLOCK) {
        let regular = render(index, sample(0, 0.65, 0.0)).unwrap();
        let mask = regular.map(|rgb| u8::from(rgb.into_iter().max().unwrap() >= 95));
        let dots = mask.iter().filter(|&&b| b != 0).count();
        assert!((14..240).contains(&dots), "{index} has {dots} lit dots");
        assert!(seen.insert(mask), "{index} shares its silhouette");
        let loud = render(index, sample(5, 0.65, 1.0)).unwrap();
        let soft = render(index, sample(5, 0.65, 0.0)).unwrap();
        let difference = loud.iter().zip(soft).filter(|(l, r)| **l != *r).count();
        assert!(difference > 0, "{index} ignores speech");
        let listen = render(index, sample(3, 0.65, 0.4)).unwrap();
        let think = render(index, sample(4, 0.65, 0.4)).unwrap();
        assert_ne!(
            listen, think,
            "{index} has no distinction between listening and thinking"
        );
        assert_ne!(regular, loud, "{index} has no expression");
    }
}

#[test]
fn toggles_are_respected_and_invalid_inputs_stay_bounded() {
    for index in FIRST..NAMES.len() {
        let still = Frame {
            effects: false,
            ..sample(4, 0.0, 0.3)
        };
        assert_eq!(
            render(index, still),
            render(
                index,
                Frame {
                    time: 19.8,
                    ..still
                }
            )
        );
        let bad = Frame {
            gaze_x: f32::MAX,
            gaze_y: f32::NAN,
            lid: f32::NAN,
            voice: f32::INFINITY,
            time: f64::MAX,
            ..sample(i32::MIN, 0.0, 0.0)
        };
        assert!(render(index, bad).is_some());
        assert!(
            render(
                index,
                Frame {
                    time: f64::NAN,
                    ..bad
                }
            )
            .is_some()
        );
    }
    assert!(render(usize::MAX, Frame::default()).is_none());
    assert!(render(0, Frame::default()).is_none());
}

#[test]
fn clock_only_never_hides_other_alerts_or_overrides_an_explicit_style() {
    unsafe {
        assert!(os_face_clock(true, c"auto".as_ptr(), c"none".as_ptr()));
        assert!(os_face_clock(true, c"none".as_ptr(), c"robot".as_ptr()));
        assert!(!os_face_clock(false, c"none".as_ptr(), c"none".as_ptr()));
        assert!(!os_face_clock(true, c"cat".as_ptr(), c"none".as_ptr()));
        for voice in 0..4 {
            for kind in [c"alarm", c"pair", c"weather", c"timer", c"network"] {
                let current = os_face_scene(c"none".as_ptr(), voice, true, kind.as_ptr());
                assert_eq!(current.voice, 0);
                assert!(current.alert);
            }
            assert!(!os_face_scene(c"none".as_ptr(), voice, true, c"face_robot".as_ptr()).alert);
            assert!(!os_face_scene(c"cat".as_ptr(), voice, true, c"face_none".as_ptr()).alert);
            let normal = os_face_scene(c"cat".as_ptr(), voice, true, c"face_robot".as_ptr());
            assert!(normal.alert);
            assert_eq!(normal.voice, voice);
        }
    }
}

#[test]
fn ffi_matches_preview_pixels_and_never_touches_guard_bytes() {
    for (w, h) in [(25, 16), (50, 32), (13, 8), (1, 1)] {
        let mut guarded = vec![0x51; w * h * 3 + 2];
        let out = guarded[1..].as_mut_ptr();
        for style in FIRST..NAMES.len() {
            let frame = sample(3, 0.25, 0.7);
            assert!(unsafe { os_face_render(style as i32, frame, w as i32, h as i32, out) });
            let pixels = render(style, frame).unwrap();
            for y in 0..h {
                for x in 0..w {
                    let i = 1 + 3 * (y * w + x);
                    assert_eq!(
                        &guarded[i..i + 3],
                        &pixels[y * HEIGHT / h * WIDTH + x * WIDTH / w]
                    );
                }
            }
            assert_eq!(guarded[0], 0x51);
            assert_eq!(guarded[guarded.len() - 1], 0x51);
        }
        let before = guarded.clone();
        assert!(!unsafe { os_face_render(-1, Frame::default(), 1, 1, out) });
        assert!(!unsafe { os_face_render(9, Frame::default(), 0, 1, out) });
        assert!(!unsafe { os_face_render(9, Frame::default(), 1, 1, std::ptr::null_mut()) });
        assert_eq!(guarded, before);
    }
}

#[test]
fn full_animation_cycle_at_matrix_resolution() {
    let start = Instant::now();
    let mut count = 0;
    for style in (FIRST..NAMES.len()).filter(|&i| i != CLOCK) {
        for i in 0..360 {
            let t = i as f64 / 60.0;
            let f = Frame {
                gaze_x: (t * 3.1).sin() as f32 * 1.5,
                gaze_y: (t * 1.6).cos() as f32 * 0.6,
                lid: if i % 90 < 6 { 0.05 } else { 1.0 },
                ..sample(i / 60, t, 0.5 + (t * 11.0).sin() as f32 * 0.49)
            };
            let pixels = std::hint::black_box(render(style, f).unwrap());
            assert!(
                pixels.iter().any(|rgb| rgb.iter().any(|&v| v > 64)),
                "empty frame {style} {i}"
            );
            count += 1;
        }
    }
    println!(
        "matrix {count} frames in {} us",
        start.elapsed().as_micros()
    );
}

#[test]
fn continuous_frames_extend_the_deadline_without_resetting_pop() {
    fn next(
        last: IconWindow,
        prev: &CStr,
        pixels: bool,
        key: &CStr,
        incoming: bool,
        now: i64,
        ms: i32,
    ) -> IconWindow {
        unsafe { os_face_icon_window(prev.as_ptr(), pixels, key.as_ptr(), incoming, last, now, ms) }
    }
    let empty = IconWindow {
        start_ns: 0,
        end_ns: 0,
    };
    let mut time = next(empty, c"", false, c"custom", true, 1, 200);
    assert_eq!(time.start_ns, 1);
    assert_eq!(time.end_ns, 1_200_000_001);
    for frame in 1..=240_i64 {
        let now = frame * 20_000_000;
        time = next(
            time,
            c"custom",
            true,
            if frame % 2 == 0 { c"" } else { c"custom" },
            true,
            now,
            1500,
        );
        assert_eq!(time.start_ns, 1);
        assert_eq!(time.end_ns, now + 1_500_000_000);
    }
    for (prev, pixels, key, incoming) in [
        (c"custom", true, c"timer", true),
        (c"alarm", true, c"custom", true),
        (c"custom", false, c"custom", true),
        (c"custom", true, c"custom", false),
    ] {
        let now = time.end_ns - 1;
        let fresh = next(time, prev, pixels, key, incoming, now, 90_000);
        assert_eq!(fresh.start_ns, now);
        assert_eq!(fresh.end_ns, now + 20_000_000_000);
    }
    let after_pause = next(time, c"custom", true, c"custom", true, time.end_ns, 2300);
    assert_eq!(after_pause.start_ns, time.end_ns);
}

#[test]
fn original_gallery_pixels_and_motion() {
    use petrovich::*;
    use sha2::{Digest, Sha256};
    let mut hasher = Sha256::new();
    let mut seen = BTreeSet::new();
    for (emotion, name, _) in GALLERY {
        assert_eq!(Emotion::parse(name), Some(emotion));
        let p = thumbnail(emotion);
        assert!(seen.insert(p), "{name}");
        hasher.update(p);
        assert_eq!(
            sample(emotion, 2.2, 2200),
            render(
                Pose::default(),
                if emotion == Emotion::Neutral {
                    (3.0_f32 + 2.2) as f64
                } else {
                    2.2_f32 as f64
                },
                Reaction::default()
            )
        );
        let mut f = Pose {
            mood: 5,
            ..Pose::default()
        };
        let r = Reaction::at(emotion, 1., 2200);
        let quiet = render(f, 1., r);
        f.voice = 1.;
        let loud = render(f, 1., r);
        assert_ne!(&quiet[11 * 25..], &loud[11 * 25..], "{name}");
        f.emotions = false;
        assert_eq!(render(f, 1., r), render(f, 1., Reaction::default()));
        f.emotions = true;
        f.effects = false;
        assert_eq!(
            render(f, 1., r),
            render(f, 2., Reaction { elapsed: 1.75, ..r })
        );
    }
    // Red channel, row-major, t=1 s, in GALLERY order. Golden digest
    // calculated from the supplied renderer compiled with strict FP.
    assert_eq!(
        format!("{:x}", hasher.finalize()),
        "d0d7ffd6094257a6db5cc1927f1eeba10080ea4b3157df5cf10277352a924a23"
    );
    assert_ne!(
        sample(Emotion::Suspicious, 0.27, 2200),
        sample(Emotion::Suspicious, 0.95, 2200)
    );
    assert_ne!(
        sample(Emotion::EyeRoll, 0.4, 2200),
        sample(Emotion::EyeRoll, 1.3, 2200)
    );
    assert_ne!(
        sample(Emotion::Laugh, 0.53, 2200),
        sample(Emotion::Laugh, 0.68, 2200)
    );
    assert_ne!(
        sample(Emotion::Left, 1., 2200),
        sample(Emotion::Right, 1., 2200)
    );
    assert!(Emotion::parse("surprise ").is_none());
}
