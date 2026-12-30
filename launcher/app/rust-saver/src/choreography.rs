//! Timed entry, approach, contact, retreat and hand-off of the on-screen assistant.
//! The animation observes the execution clock. It never schedules a real click.
const STILL: u32 = 1;
const TUTORIAL: u32 = 2;
const EXTERNAL: u32 = 4;
const SETTINGS: u32 = 8;
const FAILED: u32 = 16;
const ART: u32 = 32;
const CONTINUE: u32 = 64;
const TYPE: u32 = 128;
const LOOK: u32 = 256;
const TOUCH: u32 = 512;

const FACE_RIGHT: u32 = 1;
const SHOW_TARGET: u32 = 2;
const REBIND: u32 = 4;
const CURSOR: u32 = 8;
const FINISHED: u32 = 16;
const STARTED: u32 = 32;

const RUN: u32 = 0;
const ERROR: u32 = 1;
const WAVE: u32 = 2;
const TYPING: u32 = 3;
const PRESS: u32 = 4;
const OBSERVE: u32 = 5;

#[inline]
fn smooth(value: f32) -> f32 {
    let t = value.clamp(0., 1.);
    t * t * (3. - 2. * t)
}
fn unit(v: f32, fallback: f32) -> f32 {
    if v.is_finite() {
        v.clamp(0., 1.)
    } else {
        fallback
    }
}

#[repr(C)]
#[derive(Default)]
pub struct Motion {
    age: i64,
    life: i64,
    stamp: i64,
    leave: f32,
    fade: f32,
    rise: f32,
    opening: f32,
    portal_x: f32,
    portal_y: f32,
    cx: f32,
    cy: f32,
    terminal_x: f32,
    terminal_y: f32,
    terminal_scale: f32,
    x: f32,
    y: f32,
    artist_opening: f32,
    pose: u32,
    status: u32,
    characters: i32,
    terminal_slot: i32,
    last_id: i64,
    born: i64,
    arrive: i64,
    terminal_at: i64,
    ax: f32,
    ay: f32,
    from_x: f32,
    from_y: f32,
}

const _: () = assert!(core::mem::size_of::<Motion>() == 144);

#[derive(Default, Copy, Clone)]
pub struct Cue {
    pub id: i64,
    pub began: i64,
    pub start: i64,
    pub end: i64,
    pub now: i64,
    pub expires: i64,
    pub target_x: f32,
    pub target_y: f32,
    pub dock_x: f32,
    pub alice_x: f32,
    pub flags: u32,
}

impl Motion {
    pub fn tick(&mut self, c: Cue) {
        let has = |flag| c.flags & flag != 0;
        let still = has(STILL);
        let touch = has(TOUCH);
        let settings = has(SETTINGS);
        let tutorial = has(TUTORIAL);
        let finished = c.end > 0 && c.now >= c.end;
        let age = if still {
            5000
        } else {
            c.now.saturating_sub(c.start).max(0)
        };
        let life = if still {
            5000
        } else {
            c.now.saturating_sub(c.began).max(0)
        };
        self.age = age;
        self.life = life;
        let remaining = c.expires.saturating_sub(c.now);
        let leave = if still || remaining >= 470 || (!tutorial && has(CONTINUE)) {
            0.
        } else {
            smooth(1. - remaining as f32 / 470.)
        };
        self.leave = leave;
        self.fade = if still {
            1.
        } else {
            smooth(life as f32 / 315.) * (1. - leave)
        };
        let first = self.status & STARTED == 0 || self.born != c.began;
        if first {
            self.portal_x = if c.dock_x < 480. { 551. } else { 404. };
        }
        self.portal_y = if tutorial { 436. } else { 505. };
        self.cx = unit(c.target_x, 0.61) * 960.;
        self.cy = unit(c.target_y, 0.69) * 540.;
        let right = self.cx > 116.;
        let dx = if touch {
            (self.cx + if right { -35. } else { 35. }).clamp(42., 916.)
        } else {
            self.portal_x
        };
        let dy = if touch {
            (self.cy + 33.).clamp(85., 528.)
        } else {
            self.portal_y
        };
        let changed = first || c.id != self.last_id;
        if changed {
            self.from_x = if first { self.portal_x } else { self.ax };
            self.from_y = if first { self.portal_y } else { self.ay };
            self.born = c.began;
            self.arrive = if !touch && !first {
                c.now.saturating_add(315)
            } else {
                c.began
                    .saturating_add(735)
                    .max(c.start.saturating_add(if touch { 320 } else { 110 }))
            };
            self.last_id = c.id;
        }
        let moving = if still {
            1.
        } else {
            smooth(c.now.saturating_sub(self.arrive).saturating_add(315) as f32 / 315.)
        };
        self.ax = self.from_x + (dx - self.from_x) * moving;
        self.ay = self.from_y + (dy - self.from_y) * moving;
        self.rise = if still {
            1.
        } else {
            smooth((life - 215) as f32 / 490.)
        };
        self.opening = smooth(life as f32 / 300.) * (1. - smooth((life - 680) as f32 / 420.));
        self.artist_opening = if still {
            0.
        } else {
            smooth(age as f32 / 245.) * (1. - smooth((age - 425) as f32 / 325.))
        };
        self.status =
            STARTED | if changed { REBIND } else { 0 } | if finished { FINISHED } else { 0 };
        if has(ART) && !has(FAILED) {
            // An artist has a separate board. A later terminal must enter anew.
            self.terminal_slot = -1;
            return;
        }
        let left = if touch {
            self.cx > 480.
        } else {
            c.dock_x > 480.
        };
        self.terminal_x = if left { 41. } else { 555. };
        let y = if touch {
            110.
        } else if tutorial {
            244.
        } else if has(EXTERNAL) && c.alice_x > 480. {
            184.
        } else {
            310.
        };
        let slot = 2 * i32::from(left) + i32::from(touch);
        if first || self.terminal_slot != slot {
            self.terminal_at = if first { c.began } else { c.now };
            self.terminal_slot = slot;
        }
        self.terminal_scale = self.rise
            * (1. - leave)
            * if still {
                1.
            } else {
                smooth(c.now.saturating_sub(self.terminal_at) as f32 / 165.)
            };
        self.terminal_y = y + 50. * (1. - self.terminal_scale);
        let typing = age.min((life - 500).max(0));
        self.characters = if still || finished {
            i32::MAX
        } else {
            (1 + typing / 32).min(i32::MAX as i64) as i32
        };
        if !still && !finished && life % 880 < 490 {
            self.status |= CURSOR;
        }
        let since = c.now.saturating_sub(self.arrive.max(c.end));
        if touch && (!finished || (!settings && since < 125)) {
            self.status |= SHOW_TARGET;
        }
        let retreat = if touch && finished {
            if still {
                1.
            } else {
                smooth(since.saturating_sub(if settings { 0 } else { 125 }) as f32 / 300.)
            }
        } else {
            0.
        };
        let back_x = if settings { 499. } else { self.portal_x };
        let back_y = if settings { 480. } else { self.portal_y };
        self.ax += (back_x - self.ax) * retreat;
        self.ay += (back_y - self.ay) * retreat;
        let leaving = retreat > 0. && retreat < 1.;
        let action = if leaving {
            RUN
        } else if has(FAILED) {
            ERROR
        } else if moving < 1. && touch {
            RUN
        } else if touch && finished && since >= 220 {
            WAVE
        } else if has(TYPE) {
            TYPING
        } else if touch {
            PRESS
        } else if c.end > 0 && c.now.saturating_sub(c.end) > 820 {
            WAVE
        } else if has(LOOK) {
            OBSERVE
        } else {
            TYPING
        };
        let facing = if leaving {
            back_x > dx
        } else if moving < 1. && (dx - self.from_x).abs() > 4. {
            dx > self.from_x
        } else if touch {
            right
        } else {
            !left
        };
        let exit = if self.ax < 480. { -58. } else { 1018. };
        self.ax += (exit - self.ax) * leave;
        if if leave > 0. { exit > self.ax } else { facing } {
            self.status |= FACE_RIGHT;
        }
        self.x = self.ax;
        self.y = self.ay + 96. * (1. - self.rise);
        self.pose = if leave > 0. { RUN } else { action };
        self.stamp = if still {
            480
        } else if action == PRESS {
            c.now.saturating_sub(self.arrive).max(0).saturating_add(380)
        } else {
            age
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn public_layout_is_stable() {
        assert_eq!(core::mem::offset_of!(Motion, leave), 24);
        assert_eq!(core::mem::offset_of!(Motion, x), 68);
        assert_eq!(core::mem::offset_of!(Motion, pose), 80);
        assert_eq!(core::mem::offset_of!(Motion, status), 84);
        assert_eq!(core::mem::offset_of!(Motion, characters), 88);
    }
    #[test]
    fn instant_click_keeps_contact_then_releases_the_target() {
        let mut m = Motion::default();
        let mut c = Cue {
            id: 7,
            began: 100,
            start: 100,
            end: 160,
            now: 100,
            expires: 2350,
            target_x: 0.25,
            target_y: 0.5,
            flags: TOUCH,
            ..Cue::default()
        };
        m.tick(c);
        assert!(m.status & REBIND != 0);
        assert_eq!(m.pose, RUN);
        c.now = 835;
        m.tick(c);
        assert_eq!((m.x, m.y, m.pose), (205., 303., PRESS));
        assert!(m.status & SHOW_TARGET != 0);
        c.now = 1020;
        m.tick(c);
        assert_eq!((m.status & SHOW_TARGET, m.pose), (0, RUN));
        c.now = 1260;
        m.tick(c);
        assert_eq!((m.x, m.y, m.pose), (551., 505., WAVE));
    }
    #[test]
    fn reduced_motion_never_leaves_a_settings_button_covered() {
        let mut m = Motion::default();
        m.tick(Cue {
            id: i64::MIN,
            began: 100,
            start: 100,
            end: 600,
            now: 700,
            expires: 1200,
            target_x: f32::NAN,
            target_y: f32::INFINITY,
            flags: STILL | SETTINGS | TOUCH,
            ..Cue::default()
        });
        assert_eq!((m.x, m.y, m.terminal_scale, m.leave), (499., 480., 1., 0.));
        assert_eq!(m.status & SHOW_TARGET, 0);
        assert!(m.cx.is_finite() && m.cy.is_finite());
        assert_eq!(m.stamp, 480);
    }
    #[test]
    fn parent_handoff_keeps_terminal_and_actor_visible() {
        let mut m = Motion::default();
        let mut c = Cue {
            id: 1,
            now: 2550,
            start: 60,
            began: 60,
            expires: 2600,
            flags: CONTINUE,
            ..Cue::default()
        };
        m.tick(c);
        assert_eq!(m.leave, 0.);
        c.flags = 0;
        m.tick(c);
        let x = m.x;
        assert!(m.leave > 0.);
        c.id = 2;
        c.start = 2550;
        c.expires = 9000;
        m.tick(c);
        assert_eq!(x, m.x);
    }
}
