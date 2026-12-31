use super::{Control, Key, Network, Scene, Stage, draw::Surface, keyboard::Input};
use crate::art::{Color, Path};
use serde_json::json;

fn scene(names: &[&str]) -> Scene {
    let mut scene = Scene::new(false);
    scene.client.stage = Stage::Network;
    scene.client.networks = names.iter().map(|n| Network::hidden((*n).into())).collect();
    scene.step(0);
    scene
}

#[test]
fn failed_update_allows_deferral_but_never_turns_a_stale_press_into_a_reboot() {
    for changed in [false, true] {
        let mut s = scene(&[]);
        s.client.stage = Stage::Update;
        s.client.data = json!({"revision":4,"update":{
            "phase":"retry","canRetry":true,"canChangeNetwork":true,"canDefer":true
        }});
        s.step(50);
        assert_eq!(s.selected(), Some(Control::Op("retry")));
        s.key(Key::Right, false, 60);
        s.key(Key::Right, false, 80);
        assert_eq!(s.selected(), Some(Control::Op("defer_update")));
        if changed {
            s.client.data = json!({"revision":5,"update":{"canResumeBoot":true}});
            s.client.dirty = true;
        }
        s.key(Key::Enter, false, 100);
        if changed {
            assert_eq!(s.selected(), Some(Control::Op("resume_boot")));
            assert!(s.client.busy.is_none());
        } else {
            assert_eq!(
                s.client.busy,
                Some(crate::model::Kind::Action("defer_update"))
            );
        }
    }
}

#[test]
fn ensure_enter_follows_same_ssid_and_security_after_reordering() {
    let mut s = scene(&["Дом", "Гости", "Дом"]);
    s.key(Key::Down, false, 10);
    s.client.networks.swap(1, 2);
    s.client.networks[1].open = true;
    s.client.dirty = true;
    s.key(Key::Enter, false, 85);
    assert_eq!(s.selected(), Some(Control::Station(2)));
    assert_eq!(s.dialog.as_ref().unwrap().network.name, "Гости");
    assert!(s.client.busy.is_none());
}

#[test]
fn never_fall_through_to_an_open_or_reconfigured_network() {
    for change in 0..3 {
        let mut s = scene(&["Дом", "Гости"]);
        let previous = s.client.networks.clone();
        let n = &mut s.client.networks[0];
        match change {
            0 => n.open = true,
            1 => n.security = "WEP".into(),
            _ => n.name = "Чужая сеть".into(),
        }
        s.client.dirty = true;
        s.step(60);
        assert_eq!(s.selected(), Some(Control::Refresh));
        s.client.networks = previous;
        s.client.dirty = true;
        s.step(65);
        assert_eq!(s.selected(), Some(Control::Refresh));
        s.key(Key::Enter, false, 100);
        assert!(s.client.scanning && !s.is_editing() && s.client.busy.is_none());
    }
}

#[test]
fn pin_only_user_selected_controls_on_first_scan() {
    for key in [None, Some(Key::Down), Some(Key::Enter)] {
        let mut s = scene(&[]);
        if let Some(key) = key {
            s.key(key, false, 10);
        }
        s.client.networks = vec![Network::hidden("Кухня".into())];
        s.client.dirty = true;
        s.step(85);
        let target = match key {
            Some(Key::Down) => Control::Hidden,
            Some(Key::Enter) => Control::Refresh,
            _ => Control::Station(0),
        };
        assert_eq!(s.selected(), Some(target));
    }
}
#[test]
fn status_tick_and_reversal_preserve_interpolated_scroll() {
    let mut s = scene(&["1", "2", "3", "4", "5", "6", "7"]);
    for i in 0..4 {
        s.key(Key::Down, false, 100 + 200 * i);
    }
    let before = s.networks.offset(744);
    assert!(before[0] > 3. && before[0] < 4. && before[1] > 0. && before[1] < 1.);
    s.client.dirty = true;
    s.step(744);
    assert_eq!(before, s.networks.offset(744));
    s.key(Key::Up, false, 744);
    assert_eq!(before, s.networks.offset(744));
    assert_eq!(s.networks.offset(900), [3., 0.]);
    for i in 0..9 {
        s.key(Key::Down, true, 1000 + i * 32);
    }
    assert_eq!(s.selected(), Some(Control::Hidden));
    assert_eq!(s.networks.offset(1700), [8., 4.]);
}

#[test]
fn entering_connected_network_promotes_continue_and_preserves_a_shortcut() {
    let mut s = scene(&["1", "2"]);
    s.client.data = json!({"online":true});
    s.client.networks[0].connected = true;
    s.client.dirty = true;
    s.step(11);
    assert_eq!(s.selected(), Some(Control::Op("network")));
    s.key(Key::Down, false, 14);
    s.client.data = json!({"online":false});
    s.client.dirty = true;
    s.step(120);
    assert_eq!(s.selected(), Some(Control::Station(1)));
}

#[test]
fn layout_switches_describe_the_keys_they_act_on() {
    let mut input = Input::new(Network::hidden(String::new()), false, 50);
    input.row = 4;
    for (command, current, upper, lower) in [("АБВ", "ABC ↑", "Q", "q"), ("!?#", "АБВ ↑", "Й", "й")]
    {
        assert_eq!(input.label(4, 0), command);
        assert_eq!(input.label(4, 1), current);
        assert_eq!(input.label(1, 0), lower);
        input.col = 1;
        input.key(Key::Enter, 101);
        assert_eq!(input.label(1, 0), upper);
        assert!(input.label(4, 1).ends_with('↓'));
        for row in 0..4 {
            for col in 0..12 {
                assert_eq!(input.label(row, col).chars().count(), 1);
                assert_ne!(input.label(row, col), " ");
            }
        }
        input.col = 0;
        input.key(Key::Enter, 102);
    }
    assert_eq!(input.label(4, 1), "АБВ");
    assert_eq!(input.label(0, 0), "!");
    input.col = 1;
    input.key(Key::Enter, 103);
    assert_eq!(input.label(1, 0), "й");
}

#[test]
fn held_enter_only_repeats_deletion_and_back_restores_hidden_name() {
    let mut s = scene(&[]);
    s.key(Key::Down, false, 10);
    s.key(Key::Enter, false, 100);
    for c in "Дом".chars() {
        s.key(Key::Letter(c), false, 120);
    }
    s.key(Key::Up, false, 150);
    s.key(Key::Left, false, 170);
    s.key(Key::Enter, true, 190);
    assert!(s.dialog.as_ref().unwrap().ssid);
    s.key(Key::Enter, false, 210);
    assert!(!s.dialog.as_ref().unwrap().ssid);
    for c in "key".chars() {
        s.key(Key::Letter(c), false, 250);
    }
    s.key(Key::Enter, true, 270);
    assert_eq!(s.dialog.as_ref().unwrap().text, "key");
    for key in [Key::Up, Key::Left, Key::Left, Key::Enter] {
        s.key(key, false, 280);
    }
    s.key(Key::Enter, true, 301);
    assert_eq!(s.dialog.as_ref().unwrap().text, "k");
    s.key(Key::Back, false, 350);
    let input = s.dialog.as_ref().unwrap();
    assert!(input.ssid && input.network.name.is_empty());
    assert_eq!(input.text, "Дом");
    s.key(Key::Back, true, 400);
    assert!(s.is_editing());
    s.key(Key::Back, false, 450);
    assert!(!s.is_editing());
}
#[test]
fn keyboard_returns_to_idle_after_animations() {
    let mut s = scene(&["Дом"]);
    s.key(Key::Enter, false, 1000);
    assert_eq!(s.delay(1010), 0);
    assert!(s.delay(1200) > 0);
    s.key(Key::Right, false, 1400);
    let input = s.dialog.as_ref().unwrap();
    let a = input.level(0, 1, 1450);
    assert!(a > 0. && a < 1.);
    assert_eq!(a + input.level(0, 0, 1450), 1.);
    assert_eq!(s.delay(1450), 0);
    assert!(s.delay(1520) > 0);
}
#[derive(Default)]
struct Screen {
    captions: Vec<String>,
    clips: usize,
    stack: usize,
    queries: usize,
    caret: f32,
}
impl Path for Screen {
    fn rect(&mut self, box_: [f32; 4], _: f32, color: Color) {
        if color == crate::art::CYAN && box_[1] == 286. {
            self.caret = box_[2];
        }
    }
    fn line(&mut self, _: [f32; 4], _: f32, _: Color) {}
    fn arc(&mut self, _: [f32; 2], _: f32, _: [f32; 2], _: f32, _: Color) {}
    fn circle(&mut self, _: f32, _: f32, _: f32, _: Color) {}
    fn glow(&mut self, _: [f32; 2], _: f32, _: Color) {}
    fn push(&mut self, _: f32, _: f32, _: f32, _: f32) {
        self.stack += 1;
    }
    fn pop(&mut self) {
        self.stack -= 1;
    }
}
impl Surface for Screen {
    fn text(&mut self, s: &str, _: [f32; 2], _: f32, _: bool, _: Color) {
        self.captions.push(s.to_string());
    }
    fn width(&mut self, s: &str, size: f32, _: bool) -> f32 {
        self.queries += 1;
        s.chars().count() as f32 * size
    }
    fn clip(&mut self, b: [f32; 4]) {
        assert!(b[1] >= 418. && b[3] <= 880.);
        assert!(self.stack > 0);
        self.clips += 1;
    }
    fn brand(&mut self, _: [f32; 2], _: f32) {}
    fn qr(&mut self, _: &str, _: [f32; 2], _: f32) {}
    fn opacity(&mut self, a: f32) {
        assert!((0.0..=1.0).contains(&a));
    }
    fn clear(&mut self, _: Color) {}
    fn backdrop(&mut self) {}
}

#[test]
fn fits_cyrillic_supplementary_and_combined_width_without_linear_probes() {
    let mut p = Screen::default();
    let raw = "Я字☼\u{1fa90}".repeat(90);
    let s = p.fit(&raw, 431., 40., false);
    assert_eq!(s, "Я字☼\u{1fa90}Я字☼\u{1fa90}Я…");
    assert!(p.queries < 16);
    assert_eq!(
        p.fit(&raw, 440., 40., false),
        "Я字☼\u{1fa90}Я字☼\u{1fa90}Я字…"
    );
    assert_eq!(p.fit("Ёлка", 27., 40., false), "");
    assert_eq!(p.fit("Ёлка", 40., 40., false), "…");
    assert_eq!(p.fit("Ёлка", 160., 40., false), "Ёлка");
}

#[test]
fn keyboard_draws_only_bullets_and_keeps_caret_within_field() {
    let mut s = scene(&["Дом"]);
    s.key(Key::Enter, false, 1000);
    for _ in 0..128 {
        s.key(Key::Letter('x'), false, 1070);
    }
    let mut p = Screen::default();
    s.render(&mut p, 1300);
    assert!(p.caret > 292. && p.caret < 1480.);
    assert!(p.captions.iter().any(|a| a.starts_with("•••")));
    assert!(!p.captions.iter().any(|a| a.contains("xx")));
    assert!(p.captions.iter().any(|a| a == "128"));
    assert_eq!(p.stack, 0);
}

#[test]
fn clipping_wraps_only_in_flight_rows_and_leave_drops_credentials() {
    let mut s = scene(&["Дом", "Гости", "3", "4", "5", "6"]);
    let mut p = Screen::default();
    s.key(Key::Down, false, 1000);
    for t in (1000..1151).step_by(8) {
        s.render(&mut p, t);
        assert_eq!(p.stack, 0);
    }
    assert!(p.clips > 0);
    p.clips = 0;
    s.render(&mut p, 1201);
    assert_eq!(p.clips, 0);
    s.key(Key::Enter, false, 1220);
    s.key(Key::Letter('Z'), false, 1225);
    assert!(s.is_editing());
    s.client.stage = Stage::Update;
    s.step(1240);
    assert!(!s.is_editing());
}

#[test]
fn change_notes_preserve_long_unbroken_words_and_do_not_lose_utf8() {
    let mut s = scene(&[]);
    let long = "надёжность".repeat(12);
    s.client.stage = Stage::Changes;
    s.client.data = json!({"changes":long});
    s.step(10);
    s.film_event(true, 50);
    let mut p = Screen::default();
    s.render(&mut p, 1700);
    let (_, lines) = s.notes.as_ref().unwrap();
    assert!(s.pages > 1);
    assert!(lines.iter().all(|l| p.width(l, 40., false) <= 883.));
    assert_eq!(lines.join(""), long);
}

#[test]
fn idle_delay_tracks_real_motion_and_does_not_restart_the_whole_intro() {
    let mut scene = scene(&["Один", "Два"]);
    assert_eq!(scene.delay(640), 0);
    assert!(scene.delay(700) > 0);
    scene.key(Key::Down, false, 840);
    assert_eq!(scene.delay(985), 0);
    assert!(scene.delay(1010) > 0);
}
