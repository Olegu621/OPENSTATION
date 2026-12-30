//! The station's 50 x 54 pixel cast. All part meshes and animation tracks
//! are static. Only the output buffer is written on a cache miss.

pub const W: usize = 50;
pub const H: usize = 54;
const TOP: i32 = 6;
pub const COUNT: usize = W * H;
const INK: u32 = 0x090D21;
const NIGHT: u32 = 0x171C42;
const HAIR: u32 = 0x263164;
const SKY: u32 = 0x435597;
const GLINT: u32 = 0x98B7FB;
const SKIN: u32 = 0xFFF0DE;
const PEACH: u32 = 0xFFBDAB;
const CORAL: u32 = 0xFF5065;
const GOLD: u32 = 0xFFD25C;
const TEAL: u32 = 0x42E9D1;
const WHITE: u32 = 0xF9FCFF;
const STEEL: u32 = 0x8FA0C9;
const COLORS: [u32; 6] = [CORAL, 0x417BF0, 0x00B2A2, 0x9455F4, 0xE64279, 0xFA9738];
const LIGHTS: [u32; 6] = [PEACH, 0x72DEFF, 0x78FDE8, 0xD5B2FF, 0xFFB4CC, 0xFFE979];
const CURVE: [i32; 22] = [
    12, 13, 13, 13, 14, 14, 14, 15, 15, 15, 16, 16, 16, 16, 16, 16, 16, 15, 15, 14, 13, 12,
];
const WIDTH: [i32; 22] = [
    1, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 1, 1, 0,
];
const SWISH: [i32; 8] = [0, 1, 1, 1, 0, -1, -1, -1];
const CHATTER: [i32; 8] = [0, 1, 2, 1, 0, 2, 3, 1];
const PACE: [i32; 8] = [-4, -2, 0, 3, 4, 2, 0, -2];
const WALK: [i32; 8] = [-6, -4, 0, 4, 6, 3, 0, -3];
const RUN: [i32; 8] = [-9, -7, -1, 6, 9, 6, 1, -5];
const WALK_LIFT: [i32; 8] = [0, 2, 3, 2, 0, 0, 0, 0];
const CLIMB: [i32; 8] = [2, 4, 6, 6, 4, 2, 0, 1];
const LEAP: [i32; 8] = [1, 0, -1, -2, -2, -1, 0, 1];
const REACH: [i32; 8] = [0, 1, 3, 5, 6, 5, 3, 1];

const fn palette(symbol: u8) -> u32 {
    match symbol {
        b'#' => INK,
        b'n' => NIGHT,
        b'h' => HAIR,
        b's' => SKY,
        b'g' => GLINT,
        b'p' => PEACH,
        b'f' => SKIN,
        b'w' => WHITE,
        b'r' => CORAL,
        b'b' => TEAL,
        b'd' => 0xA72B57,
        b'o' => GOLD,
        b'.' => 0,
        _ => panic!("unknown pixel color"),
    }
}

const fn decode<const X: usize, const Y: usize>(lines: [&[u8; X]; Y]) -> [[u32; X]; Y] {
    let mut image = [[0; X]; Y];
    let mut j = 0;
    while j < Y {
        let mut i = 0;
        while i < X {
            image[j][i] = palette(lines[j][i]);
            i += 1;
        }
        j += 1;
    }
    image
}
const HEAD: [[u32; 25]; 24] = decode([
    b".........#######.........",
    b"......###hhhhhhh###......",
    b"....##hhssssssshhhh##....",
    b"...#hhsshhhhhhhhhhhhh#...",
    b"..#hsshhhhhhhhhhhhhhnh#..",
    b"..#shhhhhhshhhhhhhhhhn#..",
    b".#hhssshhhsshhsshhshhnn#.",
    b".#hsggsshhgshhssshgshhn#.",
    b"#nshsshhnhhshhhhhhshhnnn#",
    b"#nhhhhhnnhhhhhnhhhhhhnnn#",
    b"#nhhhnnhnhhnnhnpnhhhhnnn#",
    b"#nhhnhnnnhnnnpffpnhhnnnn#",
    b"#nnhnnpfnnnpfffffpnhnnhn#",
    b"#nnhnppppppfffffffppnhhn#",
    b"#nhhpfffffffffffffffphhn#",
    b"#nhnpfffffffffffffffpnhn#",
    b".#hnpfffffffffffffffpnh#.",
    b".#nhpfffffffffffffffpnh#.",
    b".#nhpfffffffffffffffpnh#.",
    b".#nnpfffffffffffffffpnn#.",
    b"..#nnppfffffffffffppnn#..",
    b"..#nn##pppfffffppp##nn#..",
    b"..#n#..###########..#n#..",
    b"..##.................##..",
]);
const JACKET: [[u32; 17]; 14] = decode([
    b"....###ppp###....",
    b"..##rrwwpwwrr##..",
    b".#rrrwww#wwwrrr#.",
    b".#rrrbbbwbbbrrr#.",
    b"..#drsbbbbbsrd#..",
    b"..#drrr#b#rrrd#..",
    b"..#drrr#w#rrrd#..",
    b"..#drrr#o#rrrd#..",
    b".#drrrd#w#drrrd#.",
    b".#dddd#nnn#dddd#.",
    b"..#nhsnhnhnhsn#..",
    b".#nnhsnhnhnhsnn#.",
    b".#hhhhhhhhhhhhh#.",
    b"#################",
]);

#[derive(Copy, Clone, PartialEq, Eq)]
enum Role {
    Alice,
    System,
    Search,
    Media,
    Artist,
    Home,
}
#[derive(Copy, Clone, PartialEq, Eq)]
enum Pose {
    Idle,
    Walk,
    Run,
    Climb,
    Perch,
    Look,
    Jump,
    Listen,
    Think,
    Speak,
    Summon,
    Watch,
    Type,
    Press,
    Draw,
    Wave,
    Error,
}
use Pose::*;
use Role::*;

const ROLES: [Role; 6] = [Alice, System, Search, Media, Artist, Home];
const POSES: [Pose; 17] = [
    Idle, Walk, Run, Climb, Perch, Look, Jump, Listen, Think, Speak, Summon, Watch, Type, Press,
    Draw, Wave, Error,
];

struct Painter<'a> {
    pixels: &'a mut [u32; COUNT],
    role: Role,
    pose: Pose,
    step: usize,
    blink: bool,
    voice: i32,
    color: u32,
    light: u32,
}

pub fn render(
    pixels: &mut [u32; COUNT],
    role: usize,
    pose: usize,
    step: usize,
    blink: bool,
    voice: i32,
) -> bool {
    let (Some(&kind), Some(&pose)) = (ROLES.get(role), POSES.get(pose)) else {
        return false;
    };
    if step >= 8 || !(0..=2).contains(&voice) {
        return false;
    }
    Painter {
        pixels,
        role: kind,
        pose,
        step,
        blink,
        voice,
        color: COLORS[role],
        light: LIGHTS[role],
    }
    .paint();
    true
}

impl Painter<'_> {
    fn dot(&mut self, x: i32, y: i32, rgb: u32) {
        let col = (W as i32 / 2 + x) as usize;
        let row = (y + TOP) as usize;
        if col < W && row < H {
            self.pixels[row * W + col] = rgb | 0xff000000;
        }
    }

    fn rect(&mut self, x: i32, y: i32, w: i32, h: i32, rgb: u32) {
        let left = (W as i32 / 2 + x).max(0);
        let right = (W as i32 / 2 + x + w).min(W as i32);
        if left >= right {
            return;
        }
        let top = (TOP + y).max(0);
        let bottom = (TOP + y + h).min(H as i32);
        for row in top..bottom {
            let at = row as usize * W;
            self.pixels[at + left as usize..at + right as usize].fill(rgb | 0xff000000);
        }
    }

    fn star(&mut self, x: i32, y: i32, r: i32, rgb: u32) {
        self.rect(x - r, y, r * 2 + 1, 1, rgb);
        self.rect(x, y - r, 1, r * 2 + 1, rgb);
        self.dot(x, y, WHITE);
    }

    fn line(&mut self, x: i32, y: i32, x2: i32, y2: i32, size: i32, rgb: u32) {
        let count = (x - x2).abs().max((y - y2).abs()).max(1);
        // Pixel centers with half-way ties toward positive infinity, including negative deltas.
        for i in 0..=count {
            let t = i as f32 / count as f32;
            let dx = (((x2 - x) as f32 * t) as f64 + 0.5).floor() as i32;
            let dy = (((y2 - y) as f32 * t) as f64 + 0.5).floor() as i32;
            self.rect(x + dx - size / 2, y + dy - size / 2, size, size, rgb);
        }
    }

    fn stamp<const N: usize>(&mut self, x: i32, y: i32, rows: &[[u32; N]]) {
        for (r, row) in rows.iter().enumerate() {
            for (i, &color) in row.iter().enumerate() {
                if color != 0 {
                    self.dot(x + i as i32, y + r as i32, color);
                }
            }
        }
    }

    fn paint(&mut self) {
        self.pixels.fill(0);
        let (pose, role, step, color, light, voice) = (
            self.pose, self.role, self.step, self.color, self.light, self.voice,
        );
        let human = role == Alice;
        let moving = matches!(pose, Run | Walk);
        let lean = match pose {
            Run => 4,
            Walk => 2,
            Watch | Look | Listen | Draw => {
                if step < 4 {
                    1
                } else {
                    2
                }
            }
            Press => {
                if (2..=5).contains(&step) {
                    3
                } else {
                    0
                }
            }
            Error | Summon => -1,
            _ => 0,
        };
        let bob = match pose {
            Walk | Run => -i32::from(matches!(step % 4, 1 | 2)),
            Climb => -i32::from(step % 4 == 2),
            Jump => LEAP[step],
            Perch => 4,
            Type => (step % 2) as i32,
            Press => i32::from(step == 4),
            Error => {
                if (2..=6).contains(&step) {
                    2
                } else {
                    1
                }
            }
            Listen => -i32::from(voice > 1),
            Speak => -i32::from(voice > 1 || matches!(step, 1 | 2)),
            _ => -i32::from((2..=4).contains(&step)),
        };
        let wind = match pose {
            Run => -7,
            Walk => -2,
            Jump => -3,
            _ => 0,
        };
        if human {
            self.tail(lean, bob, -1, step, wind);
            self.tail(lean, bob, 1, (step + 1) % 8, wind);
        } else {
            self.rect(-9, 25 + bob, 3, 10, INK);
            self.rect(-8, 26 + bob, 2, 7, color);
        }
        if moving {
            self.arm(1, bob);
        }
        self.leg(-1, (step + 4) % 8, bob);
        self.leg(1, step, bob);
        if human {
            self.stamp(if moving { -7 } else { -8 }, 23 + bob, &JACKET);
            let sash = SWISH[step] + if pose == Run { -2 } else { 0 };
            self.line(-1, 27 + bob, -2 + sash, 30 + bob, 1, TEAL);
        } else {
            self.rect(-7, 23 + bob, 15, 14, INK);
            self.rect(-6, 24 + bob, 13, 9, color);
            self.rect(-4, 25 + bob, 9, 7, NIGHT);
            match role {
                Media => {
                    for i in -1..=1 {
                        let h = 3 + SWISH[((step as i32 + 2 * i + 8) % 8) as usize];
                        self.rect(i * 2, 31 + bob - h, 1, h, light);
                    }
                }
                System => {
                    self.dot(-2, 27 + bob, light);
                    self.dot(-1, 28 + bob, WHITE);
                    self.dot(-2, 29 + bob, light);
                    if step < 5 {
                        self.rect(0, 29 + bob, 3, 1, light);
                    }
                }
                Artist => {
                    self.rect(-2, 27 + bob, 2, 2, GOLD);
                    self.rect(1, 27 + bob, 2, 2, TEAL);
                    self.rect(0, 29 + bob, 2, 2, color);
                }
                Home => {
                    for i in [-1, 1] {
                        for j in 0..=1 {
                            self.rect(i * 2 - 1, 26 + bob + j * 3, 2, 2, light);
                        }
                    }
                }
                _ => self.rect(-2, 27 + bob, 5, 2, light),
            }
            self.rect(-5, 34 + bob, 11, 2, STEEL);
            self.rect(-1, 34 + bob, 3, 2, light);
        }
        let head_y = bob + i32::from(matches!(pose, Think | Error));
        if human {
            self.face(lean, head_y);
        } else {
            self.helmet(lean, head_y);
        }
        self.arm(-1, bob);
        if !moving {
            self.arm(1, bob);
        }
        self.expression(lean, head_y);
        // Compare only opaque neighbours. A new rim pixel never seeds a second row.
        for i in W..COUNT - W {
            if self.pixels[i] != 0 {
                continue;
            }
            if self.pixels[i + W] >> 24 == 255 {
                self.pixels[i] = 0x797DBBFF;
            } else if self.pixels[i + 1] >> 24 == 255 || self.pixels[i - 1] >> 24 == 255 {
                self.pixels[i] = 0x455EA8FF;
            }
        }
    }

    fn tail(&mut self, x: i32, y: i32, dir: i32, step: usize, wind: i32) {
        for j in 0..CURVE.len() {
            let i = j as i32;
            let a = x + dir * CURVE[j] + (wind * i + SWISH[(step + 8 - j / 6) % 8] * i) / 17;
            let b = y + 15 + i - wind.abs() * i / 24;
            let r = WIDTH[j];
            self.rect(a - r, b, 2 * r + 1, 1, INK);
            if r > 0 {
                self.rect(a - r + 1, b, r * 2 - 1, 1, if i < 9 { NIGHT } else { HAIR });
            }
            if r >= 2 && (6..=18).contains(&i) {
                self.dot(
                    a + dir * (r - 1),
                    b,
                    if (10..=12).contains(&i) { GLINT } else { SKY },
                );
            }
            if r > 2 && (8..=10).contains(&i) {
                self.dot(a + dir, b, SKY);
            }
        }
        let tie = x + dir * 12;
        self.rect(tie - 2, y + 14, 5, 5, INK);
        self.rect(tie - 1, y + 15, 3, 3, CORAL);
        self.rect(tie - 1, y + 15, 2, 1, PEACH);
    }

    fn face(&mut self, x: i32, y: i32) {
        let (pose, step, voice) = (self.pose, self.step, self.voice);
        self.stamp(x - 12, y + 2, &HEAD);
        let tuft = x + SWISH[step];
        self.line(x, y + 3, tuft - 2, y, 2, INK);
        self.rect(tuft - 5, y, 4, 1, INK);
        self.dot(tuft - 6, y + 1, INK);
        self.rect(tuft - 4, y + 1, 3, 1, GLINT);
        self.star(x - 8, y + 10, 2, if step == 2 { WHITE } else { GOLD });
        self.dot(x - 5, y + 9, WHITE);
        let look = match pose {
            Think => -1,
            Watch | Run | Walk | Climb | Type | Draw | Press => 1,
            Look | Perch => SWISH[step],
            Listen => i32::from(step < 2),
            _ => 0,
        };
        let lower = match pose {
            Think | Climb => -1,
            Type | Press | Draw | Error => 1,
            _ => 0,
        };
        let smile = (pose == Wave && (2..=5).contains(&step)) || (pose == Speak && step == 6);
        for sign in [-1, 1] {
            let cx = x + sign * 5 + i32::from(matches!(pose, Run | Walk));
            let cy = y + 15;
            if smile || self.blink || pose == Error && matches!(step, 3 | 4) {
                self.rect(cx - 2, cy + 2, 5, 1, INK);
                if smile {
                    self.rect(cx - 1, cy + 1, 3, 1, INK);
                    self.dot(cx + sign * 3, cy + 3, INK);
                } else {
                    self.dot(cx + sign * 3, cy + 1, INK);
                }
            } else {
                self.rect(cx - 2, cy, 5, 5, WHITE);
                let iris = cx + look;
                self.rect(iris - 1, cy, 3, 5, INK);
                self.rect(iris - 1, cy + 3 + lower, 3, 1, 0x375B9A);
                self.rect(iris - 1, cy + 4, 3, 1, 0x64E6E5);
                self.rect(cx - 2, cy - 1, 5, 1, INK);
                self.dot(cx + sign * 2, cy, INK);
                self.dot(cx + sign * 3, cy - 1, INK);
                self.rect(
                    iris - 1,
                    cy + 1,
                    2,
                    if pose == Listen { 2 } else { 1 },
                    WHITE,
                );
                self.dot(iris - 1, cy + 4, TEAL);
                self.dot(iris + 1, cy + 3, WHITE);
                if pose == Error {
                    self.line(cx - sign, cy - 4, cx + sign, cy - 3, 1, NIGHT);
                }
            }
            self.rect(cx + sign * 2 - 1, cy + 5, 3, 1, 0xFF918B);
        }
        let mouth = x + look;
        let row = y + 21;
        match pose {
            Speak | Summon => {
                let opening = if voice > 0 { voice } else { CHATTER[step] };
                self.rect(mouth - 1, row, 3, 1 + opening / 2, 0x9E3652);
                if opening > 1 {
                    self.rect(mouth - 1, row + 1, 3, 1, CORAL);
                }
            }
            Listen | Think => self.rect(mouth, row, 2, 1, 0xAE5B64),
            Error => {
                self.rect(mouth - 1, row, 3, 1, 0xAE5B64);
                self.dot(mouth - 2, row + 1, 0xAE5B64);
                self.dot(mouth + 2, row + 1, 0xAE5B64);
            }
            _ => {
                self.rect(mouth - 1, row + 1, 3, 1, 0xA73657);
                self.dot(mouth - 2, row, 0xCE6470);
                self.dot(mouth + 2, row, 0xCE6470);
            }
        }
    }

    fn helmet(&mut self, x: i32, y: i32) {
        let (color, light) = (self.color, self.light);
        self.rect(x - 10, y + 6, 21, 18, INK);
        self.rect(x - 8, y + 4, 17, 21, INK);
        self.rect(x - 9, y + 7, 19, 16, STEEL);
        self.rect(x - 7, y + 5, 15, 19, WHITE);
        self.rect(x - 8, y + 6, 17, 15, 0xDCEBFF);
        self.rect(x - 9, y + 10, 19, 11, INK);
        self.rect(x - 8, y + 9, 17, 13, INK);
        self.rect(x - 7, y + 10, 15, 10, NIGHT);
        self.rect(x - 6, y + 10, 13, 1, SKY);
        for dir in [-1, 1] {
            let side = x + dir * 11;
            self.rect(side - 2, y + 12, 5, 8, INK);
            self.rect(side - 1, y + 13, 3, 6, color);
            self.rect(side - 1, y + 13, 3, 2, light);
            let gaze = if self.pose == Type {
                (self.step % 2) as i32
            } else {
                0
            };
            let eye = x + dir * 4 + i32::from(matches!(self.pose, Watch | Press));
            self.rect(
                eye - 1,
                y + 14 + gaze,
                3,
                if self.blink { 1 } else { 4 },
                light,
            );
            if !self.blink {
                self.rect(eye - 1, y + 14 + gaze, 2, 1, WHITE);
            }
        }
        self.rect(x - 1, y + 19, 3, 1, color);
        match self.role {
            Search => {
                self.rect(x - 4, y + 1, 8, 7, INK);
                self.rect(x - 3, y + 2, 6, 5, color);
                self.rect(x - 2, y + 3, 4, 3, NIGHT);
                self.dot(x - 2, y + 3, WHITE);
                self.line(x + 3, y + 6, x + 5, y + 8, 2, INK);
            }
            Home => {
                self.line(x - 9, y + 6, x, y, 4, INK);
                self.line(x, y, x + 9, y + 6, 4, INK);
                self.line(x - 9, y + 6, x, y, 2, color);
                self.line(x, y, x + 9, y + 6, 2, color);
                self.rect(x - 1, y + 5, 3, 3, NIGHT);
            }
            Artist => {
                self.rect(x - 9, y + 2, 15, 5, INK);
                self.rect(x - 7, y + 1, 10, 5, INK);
                self.rect(x - 11, y + 5, 20, 3, INK);
                self.rect(x - 8, y + 3, 13, 4, color);
                self.rect(x - 6, y + 2, 9, 2, light);
                self.rect(x - 10, y + 5, 18, 2, color);
                self.rect(x - 4, y - 1, 2, 3, INK);
                self.star(x + 3, y + 5, 1, WHITE);
            }
            Media => {
                self.rect(x - 8, y + 2, 17, 3, INK);
                self.rect(x - 7, y + 3, 15, 1, color);
                for dir in [-1, 1] {
                    self.line(x + dir * 12, y + 12, x + dir * 8, y + 4, 3, INK);
                    self.line(x + dir * 12, y + 12, x + dir * 8, y + 4, 1, color);
                }
                self.rect(x, y + 2, 2, 5, NIGHT);
                self.rect(x - 2, y + 6, 4, 2, NIGHT);
                self.rect(x + 2, y + 3, 2, 2, NIGHT);
            }
            System => {
                self.line(x - 5, y + 6, x - 6, y, 2, INK);
                self.rect(x - 8, y - 1, 5, 4, INK);
                self.rect(
                    x - 7,
                    y,
                    3,
                    2,
                    if self.step & 1 == 0 { color } else { light },
                );
                self.rect(x - 2, y + 4, 6, 4, NIGHT);
                self.rect(x - 1, y + 5, 4, 2, color);
            }
            Alice => {}
        }
    }

    fn leg(&mut self, side: i32, step: usize, dy: i32) {
        let moving = matches!(self.pose, Walk | Run);
        let human = self.role == Alice;
        let hip = if moving { side } else { side * 3 };
        let stride = SWISH[step];
        let (foot, lift) = match self.pose {
            Walk => (WALK[step], WALK_LIFT[step]),
            Run => (RUN[step], WALK_LIFT[step] * 2),
            Climb => (hip + side * 2, CLIMB[step]),
            Jump => (hip + side * 2, 2 + side - dy),
            Perch => (hip + 2 + stride, 1 + stride),
            Press | Draw => (hip + side, 0),
            _ => (hip, 0),
        };
        let heel = 44 - lift;
        let knee = (hip + foot) / 2 + if lift > 0 { 2 } else { 0 };
        let mid = (35 + dy + heel) / 2;
        self.line(hip, 34 + dy, knee, mid, 5, INK);
        self.line(knee, mid, foot, heel, 5, INK);
        self.line(
            hip,
            34 + dy,
            knee,
            mid,
            3,
            if human { PEACH } else { STEEL },
        );
        self.line(
            knee,
            mid,
            foot,
            heel,
            3,
            if moving && side < 0 { HAIR } else { NIGHT },
        );
        self.dot(knee - 1, mid - 1, if human { WHITE } else { GLINT });
        self.rect(foot - 2, heel - 1, 6, 4, INK);
        self.rect(foot - 1, heel - 1, 4, 2, self.color);
        self.dot(foot - 1, heel - 1, PEACH);
        self.dot(foot + 2, heel - 1, WHITE);
    }

    fn arm(&mut self, side: i32, dy: i32) {
        let (pose, step, color, light, human) = (
            self.pose,
            self.step,
            self.color,
            self.light,
            self.role == Alice,
        );
        let right = side > 0;
        let phase = if right { step } else { (step + 4) % 8 };
        let (hx, hy) = match pose {
            Idle => (side * (9 + SWISH[step]), 32 + dy),
            Walk => (side * 4 - PACE[phase] * 2, 32 + dy - PACE[phase].abs() / 2),
            Run => (side * 4 - RUN[phase], 28 + dy - SWISH[phase]),
            Jump => (side * 13, 23 + dy + SWISH[phase]),
            Climb => (side * 11, 26 - CLIMB[phase]),
            Perch => (side * 8, 35),
            Look if right => (11, 21 + SWISH[step]),
            Listen if right => (12, 19 + SWISH[step]),
            Think if right => (2, 23 + SWISH[step] + dy),
            Think => (-1, 30 + dy),
            Speak if right => (13, 25 + SWISH[step] * 2),
            Summon => (side * (11 + SWISH[step]), 23 + SWISH[step] * 2),
            Watch => (side * 3, 28 + dy + SWISH[phase]),
            Type => (if right { 12 } else { 3 }, 31 + SWISH[phase] * 2),
            Press if right => (10 + REACH[step], 27 + dy),
            Draw if right => (12 + SWISH[step] * 2, 26 + SWISH[(step + 2) % 8] * 3),
            Wave if right => (12 + SWISH[step] * 2, 18 + SWISH[step].abs()),
            Error => (side * 7, 25 + dy + SWISH[phase]),
            _ => (side * 9, 32 + dy),
        };
        let moving = matches!(pose, Walk | Run);
        let shoulder = side * if moving { 4 } else { 6 };
        let elbow = (hx + shoulder) / 2 + side * if hy < 26 || moving { 3 } else { 1 };
        let bend = (hy + dy + 27) / 2 + if hy < 26 || pose == Run { 3 } else { 1 };
        self.line(shoulder, 27 + dy, elbow, bend, 6, INK);
        self.line(elbow, bend, hx, hy, 5, INK);
        self.line(shoulder, 27 + dy, elbow, bend, 4, color);
        self.line(elbow, bend, hx, hy, 3, color);
        if human {
            self.line(shoulder, 26 + dy, elbow, bend - 1, 1, 0xFF7380);
            self.line(elbow, bend + 1, hx, hy + 1, 1, 0xC52D54);
        }
        self.dot(shoulder, 26 + dy, light);
        self.rect(hx - 2, hy - 2, 5, 5, INK);
        self.rect(hx - 1, hy - 1, 3, 3, if human { SKIN } else { WHITE });
        self.rect(hx - 1, hy + 1, 3, 1, if human { PEACH } else { STEEL });
        if human {
            let cuff_x = hx + (elbow - hx).clamp(-1, 1) * 2;
            let cuff_y = hy + (bend - hy).clamp(-1, 1) * 2;
            if (hy - bend).abs() >= (hx - elbow).abs() {
                self.rect(hx - 1, cuff_y, 3, 1, WHITE);
            } else {
                self.rect(cuff_x, hy - 1, 1, 3, WHITE);
            }
        }
        if right && pose == Draw {
            self.line(hx - 2, hy + 4, hx + 4, hy - 4, 3, INK);
            self.line(hx - 2, hy + 4, hx + 4, hy - 4, 1, GOLD);
            self.rect(hx + 3, hy - 5, 3, 3, color);
            self.dot(hx + 5, hy - 6, light);
        }
        if right && pose == Press {
            self.rect(hx + 2, hy - 1, 3, 2, WHITE);
        }
    }

    fn expression(&mut self, x: i32, y: i32) {
        let step = self.step;
        match self.pose {
            Listen => {
                for i in 0..=self.voice / 2 + (step % 2) as i32 {
                    let ear = x + 16 + i * 2;
                    self.rect(ear, y + 15 - i, 1, 4 + i * 2, TEAL);
                    self.dot(ear - 1, y + 14 - i, WHITE);
                    self.dot(ear - 1, y + 19 + i, WHITE);
                }
            }
            Think => {
                for i in 0..=step as i32 / 3 {
                    self.rect(x + 12 + 4 * i, y + 7 - i * 2, 2, 2, WHITE);
                }
            }
            Summon => {
                self.star(x + 16, y + 16 + SWISH[step], 2, GOLD);
                self.star(x - 15, y + 18 - SWISH[step], 1, TEAL);
            }
            Press if step == 4 => self.star(x + 20, y + 26, 2, self.light),
            Error => {
                let drop = y + 8 + step as i32;
                self.rect(x + 12, drop, 2, 4, TEAL);
                self.rect(x + 11, drop + 2, 4, 2, TEAL);
                self.dot(x + 12, drop + 2, WHITE);
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rejects_out_of_range_metadata_before_writing() {
        let mut pixels = [123; COUNT];
        for (role, pose, step, voice) in [
            (6, 0, 0, 0),
            (0, 17, 0, 0),
            (0, 0, 8, 2),
            (0, 0, 0, -1),
            (0, 0, 0, 3),
        ] {
            assert!(!render(&mut pixels, role, pose, step, false, voice));
            assert_eq!(pixels, [123; COUNT]);
        }
    }
    #[test]
    fn every_frame_has_a_visible_body_and_only_the_rim_is_translucent() {
        let mut pixels = [0; COUNT];
        for role in 0..ROLES.len() {
            for pose in 0..POSES.len() {
                for step in 0..8 {
                    for blink in [false, true] {
                        for voice in 0..=2 {
                            assert!(render(&mut pixels, role, pose, step, blink, voice));
                            let mut opaque = 0;
                            for &px in &pixels {
                                if px >> 24 == 255 {
                                    opaque += 1;
                                } else {
                                    assert!(matches!(px, 0 | 0x797DBBFF | 0x455EA8FF));
                                }
                            }
                            assert!(opaque > 400);
                        }
                    }
                }
            }
        }
    }
}
