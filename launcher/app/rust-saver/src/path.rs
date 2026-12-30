//! TV companion motion in fractions of a 960 x 540 stage. The destination
//! stays anchored while entering, crossing a page or approaching an agent.
const FLOOR: f32 = 0.962;
const IDLE: u32 = 0;
const WALK: u32 = 1;
const RUN: u32 = 2;
const CLIMB: u32 = 3;
const PERCH: u32 = 4;
const LOOK: u32 = 5;
const JUMP: u32 = 6;
const WAVE: u32 = 7;

const BUSY: u32 = 1;
const REDUCED: u32 = 2;
const BOARD: u32 = 4;
const SETTINGS: u32 = 8;
const GROUND: u32 = 16;

#[inline]
fn ease(t: f32) -> f32 {
    let v = t.clamp(0., 1.);
    v * v * (3. - 2. * v)
}

// sin(pi*t), 0..1. Fold at the apex to avoid a new libm dependency on TV.
// Return both endpoints exactly, so the next walk starts at floor level.
fn arc(t: f32) -> f32 {
    let x = core::f32::consts::PI * t.min(1. - t);
    let z = x * x;
    x * (1.
        + z * (-1. / 6. + z * (1. / 120. + z * (-1. / 5040. + z * (1. / 362880. - z / 39916800.)))))
}

// All fields accept every bit pattern. Android owns the direct buffer. Only
// offsets 0 through 31 are read by Kotlin, never the planner's private state.
#[repr(C)]
pub struct Path {
    x: f32,
    y: f32,
    goal_x: f32,
    height: f32,
    pose: u32,
    right: u32,
    until: i64,
    from_x: f32,
    from_y: f32,
    goal_y: f32,
    start_height: f32,
    start: i64,
    page_at: i64,
    round: u32,
    page: i32,
    speaking: u32,
    reduced: u32,
}
const _: () = assert!(core::mem::size_of::<Path>() == 80);

impl Path {
    pub fn new() -> Self {
        Self {
            x: 0.17,
            y: FLOOR,
            goal_x: 0.17,
            height: 94.,
            pose: IDLE,
            right: 1,
            until: 0,
            from_x: 0.17,
            from_y: FLOOR,
            goal_y: FLOOR,
            start_height: 94.,
            start: 0,
            page_at: 0,
            round: 0,
            page: 0,
            speaking: 0,
            reduced: 0,
        }
    }

    fn height(&self, now: i64, reduced: bool) -> f32 {
        let target = if self.page == 0 { 94. } else { 70.5 };
        let elapsed = now.saturating_sub(self.page_at);
        if reduced || elapsed >= 360 || target == self.start_height {
            return target;
        }
        self.start_height + (target - self.start_height) * ease(elapsed as f32 / 360.)
    }

    fn go(&mut self, now: i64, pose: u32, x: f32, y: f32, ms: i64) {
        self.from_x = self.x;
        self.from_y = self.y;
        self.goal_x = if x.is_finite() {
            x.clamp(0.066, 0.934)
        } else {
            0.43
        };
        self.goal_y = if y.is_finite() {
            y.clamp(0.255, FLOOR)
        } else {
            0.82
        };
        if (self.goal_x - self.x).abs() > 0.005 {
            self.right = u32::from(self.goal_x > self.x);
        }
        self.pose = pose;
        self.start = now;
        self.until = now.saturating_add(ms);
    }

    fn walk(&mut self, now: i64, x: f32) {
        let duration = ((self.x - x).abs() * 11100.) as i64;
        self.go(now, WALK, x, FLOOR, duration.max(620));
    }

    fn page_changed(&mut self, next: i32, now: i64) {
        if self.page == next {
            return;
        }
        let x = if next == 2 {
            0.515
        } else if self.page == 1 {
            0.81
        } else {
            0.17
        };
        self.start_height = self.height(now, false);
        self.page_at = now;
        self.page = next;
        self.round = 0;
        self.speaking = 0;
        self.go(now, JUMP, x, FLOOR, 690);
    }

    fn enter(&mut self, now: i64, right: bool) {
        self.x = if right { 1.07 } else { -0.07 };
        self.y = FLOOR;
        self.go(now, RUN, if right { 0.84 } else { 0.16 }, FLOOR, 430);
    }

    fn sample(&mut self, now: i64) -> bool {
        let duration = self.until.saturating_sub(self.start);
        let ratio = if duration <= 0 {
            1.
        } else {
            (now.saturating_sub(self.start) as f32 / duration as f32).clamp(0., 1.)
        };
        let t = if self.pose == WALK || self.pose == RUN {
            ratio
        } else {
            ease(ratio)
        };
        let rail = self.page == 0 && self.pose == CLIMB;
        let sideways = if rail { ease((ratio - 0.72) / 0.28) } else { t };
        self.x = self.from_x + (self.goal_x - self.from_x) * sideways;
        let from_hint = self.page == 0 && self.pose == JUMP && self.from_y < 0.85;
        let lift = if self.pose == JUMP {
            let room = (self.from_y.min(self.goal_y) - 0.21).max(0.);
            room.min(if from_hint { 0.038 } else { 0.112 }) * arc(t)
        } else {
            0.
        };
        let vertical = if rail {
            ease(ratio / 0.72)
        } else if from_hint {
            ease((ratio - 0.43) / 0.57)
        } else {
            t
        };
        self.y = (self.from_y + (self.goal_y - self.from_y) * vertical - lift).clamp(0.21, FLOOR);
        ratio >= 1.
    }

    fn tick(&mut self, now: i64, flags: u32, ledge_x: f32, ledge_y: f32) {
        let busy = flags & BUSY;
        let board = flags & BOARD != 0;
        let settings = flags & SETTINGS != 0;
        let ground = flags & GROUND != 0 && self.page == 0;
        if flags & REDUCED != 0 {
            self.x = if settings { 0.357 } else { 0.16 };
            self.y = FLOOR;
            self.from_x = self.x;
            self.from_y = self.y;
            self.goal_x = self.x;
            self.goal_y = self.y;
            self.pose = IDLE;
            self.right = 1;
            self.speaking = busy;
            self.round = 0;
            self.until = self.start;
            return;
        }

        if busy != self.speaking
            || (busy != 0 && ((board && self.goal_x > 0.5) || (settings && self.goal_x != 0.357)))
        {
            self.speaking = busy;
            let high = self.y < 0.85;
            if busy != 0 {
                let x = if settings {
                    0.357
                } else if !board && self.page != 2 && self.x > 0.5 {
                    0.81
                } else {
                    0.18
                };
                self.go(now, if high { JUMP } else { RUN }, x, FLOOR, 420);
            } else {
                self.round = 0;
                self.go(
                    now,
                    if high { JUMP } else { WAVE },
                    self.x,
                    FLOOR,
                    if high { 620 } else { 980 },
                );
            }
        }
        if ground && busy == 0 && self.goal_y < FLOOR {
            self.go(
                now,
                JUMP,
                if self.x < 0.5 { 0.13 } else { 0.87 },
                FLOOR,
                690,
            );
            self.round = 0;
        }
        if !self.sample(now) {
            return;
        }
        if busy != 0 {
            self.right = u32::from(self.x < 0.5);
            self.pose = IDLE;
            return;
        }
        let round = self.round;
        // The entire route repeats every 6 x 8 movements.
        self.round = round.wrapping_add(1) % 48;
        let left = 0.12 + ((round / 8) % 3) as f32 * 0.035;
        let right = (if self.page == 2 { 0.535 } else { 0.86 }) - ((round / 8) % 2) as f32 * 0.06;
        let point = if round & 8 == 0 { right } else { left };
        if ground {
            match round % 4 {
                0 => self.go(now, LOOK, self.x, FLOOR, 2100),
                2 => self.go(now, WAVE, self.x, FLOOR, 1240),
                _ => self.walk(now, if self.x < 0.5 { right } else { left }),
            }
            return;
        }
        let edge = if ledge_x.is_finite() {
            ledge_x.clamp(0.09, 0.91)
        } else {
            0.43
        };
        let ledge = if self.page == 2 { edge.min(0.55) } else { edge };
        let out = if ledge > 0.5 { 1. } else { -1. };
        match round % 8 {
            0 => self.go(now, LOOK, self.x, FLOOR, 1850),
            1 => self.walk(
                now,
                if self.page == 0 {
                    ledge + 0.062 * out
                } else {
                    ledge
                },
            ),
            2 => self.go(
                now,
                CLIMB,
                ledge,
                ledge_y,
                match self.page {
                    2 => 1460,
                    0 => 990,
                    _ => 680,
                },
            ),
            3 => self.go(now, PERCH, self.x, self.y, 3050),
            4 => self.go(now, LOOK, self.x, self.y, 1660),
            5 => {
                let x = if self.page == 0 {
                    self.x + 0.129 * out
                } else if point > self.x {
                    (self.x + 0.14).min(point)
                } else {
                    (self.x - 0.14).max(point)
                };
                self.go(now, JUMP, x, FLOOR, 780);
            }
            6 => self.walk(now, point),
            _ => {
                self.right = u32::from(self.x < 0.5);
                self.go(now, IDLE, self.x, self.y, 2820);
            }
        }
    }

    pub fn update(&mut self, op: i32, now: i64, flags: i32, x: f32, y: f32) -> bool {
        match op {
            0 => *self = Self::new(),
            1 => self.page_changed(flags, now),
            2 => self.enter(now, flags != 0),
            3 => self.tick(now, flags as u32, x, y),
            4 => {}
            _ => return false,
        }
        self.reduced = u32::from(matches!(op, 3 | 4) && flags as u32 & REDUCED != 0);
        self.height = self.height(now, self.reduced != 0);
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn layout_and_jump_curve() {
        assert_eq!(core::mem::offset_of!(Path, until), 24);
        assert_eq!(core::mem::offset_of!(Path, pose), 16);
        assert_eq!(core::mem::offset_of!(Path, goal_x), 8);
        for i in 0..=65536 {
            let t = i as f32 / 65536.;
            assert!((arc(t) - (std::f32::consts::PI * t).sin()).abs() < 0.000001);
        }
    }

    #[test]
    fn commands_start_on_the_requested_edge_and_ignore_bad_opcodes() {
        let mut path = Path::new();
        for (flag, edge, goal) in [(0, -0.07, 0.16), (1, 1.07, 0.84)] {
            assert!(path.update(0, 0, 0, 0., 0.));
            assert!(path.update(2, 500, flag, 0., 0.));
            assert_eq!(
                (path.x, path.goal_x, path.pose, path.until),
                (edge, goal, RUN, 930)
            );
            assert!(path.update(3, 715, 0, 0., 0.));
            assert!((path.x - (edge + goal) * 0.5).abs() < 0.000001);
            let before = (path.x, path.y, path.pose, path.until, path.height);
            assert!(!path.update(99, 900, flag, 0., 0.));
            assert_eq!((path.x, path.y, path.pose, path.until, path.height), before);
        }
    }

    #[test]
    fn change_direction_keeps_height_and_position() {
        let mut p = Path::new();
        p.page_changed(2, 340);
        p.tick(497, 0, 0.3, 0.48);
        let mid = (p.x, p.y, p.height(497, false));
        p.page_changed(1, 497);
        p.tick(497, 0, 0.5, 0.5);
        assert_eq!((p.x, p.y, p.height(497, false)), mid);
        assert_eq!(p.until, 1187);
        p.tick(1200, REDUCED, 0.5, 0.5);
        assert_eq!((p.x, p.y, p.pose), (0.16, FLOOR, IDLE));
    }

    #[test]
    fn a_full_day_of_schedules_remains_bounded() {
        let mut p = Path::new();
        let mut now = 0;
        let mut mask = 0;
        while now < 86_400_000 {
            p.tick(now, 0, 0.71, 0.58);
            assert!((0.066..=0.934).contains(&p.x));
            assert!((0.21..=FLOOR).contains(&p.y));
            assert!(p.until > now);
            mask |= 1 << p.pose;
            now = p.until;
        }
        assert_eq!(
            mask,
            (1 << IDLE) | (1 << LOOK) | (1 << WALK) | (1 << CLIMB) | (1 << PERCH) | (1 << JUMP)
        );
    }
}
