//! A held press belongs to the screen that saw DOWN, even across a fade-out.
//! The tuple includes the remote id so a second remote remains usable.
const PASS: u32 = 0;
const CONSUME: u32 = 1;
const DISMISS: u32 = 2;
const PREVIOUS: u32 = 3;
const NEXT: u32 = 4;
const MAX: usize = 8;

#[derive(Default)]
#[repr(C)]
pub struct Keys {
    held: [u64; MAX],
    count: u32,
    reserved: u32,
}
const _: () = assert!(core::mem::size_of::<Keys>() == 72);

impl Keys {
    pub fn route(&mut self, open: bool, device: i32, key: i32, action: i32, repeat: i32) -> u32 {
        if self.count > MAX as u32 {
            self.count = 0;
        }
        let id = (device as u64) << 32 | u64::from(key as u32);
        let fresh = action == 0 && repeat == 0;
        for i in 0..MAX {
            if i >= self.count as usize {
                break;
            }
            if self.held[i] != id {
                continue;
            }
            if fresh || action == 1 {
                self.count -= 1;
                self.held[i] = self.held[self.count as usize & (MAX - 1)];
            }
            if !fresh {
                return CONSUME;
            }
            break;
        }
        // Android volume keys and media controls pass straight through.
        if !open || matches!(key, 24 | 25 | 164 | 85..=88 | 126 | 127) {
            return PASS;
        }
        if !fresh {
            return CONSUME;
        }
        if self.count >= MAX as u32 {
            self.held.copy_within(1.., 0);
            self.count = (MAX - 1) as u32;
        }
        self.held[self.count as usize & (MAX - 1)] = id;
        self.count += 1;
        match key {
            21 => PREVIOUS,
            22 => NEXT,
            _ => DISMISS,
        }
    }

    pub fn pending(&self) -> bool {
        self.count != 0
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn release_survives_close_and_simultaneous_remotes() {
        let mut keys = Keys::default();
        for (code, want) in [(21, PREVIOUS), (22, NEXT), (23, DISMISS)] {
            assert_eq!(keys.route(true, -1, code, 0, 0), want);
            assert_eq!(keys.route(false, 4, code, 0, 0), PASS);
            assert_eq!(keys.route(false, -1, code, 0, 1), CONSUME);
            assert_eq!(keys.route(false, -1, code, 1, 0), CONSUME);
            assert!(!keys.pending());
        }
    }

    #[test]
    fn missing_key_up_does_not_discard_a_fresh_press() {
        let mut keys = Keys::default();
        for n in 0..64 {
            assert_eq!(keys.route(true, n, 23, 0, 0), DISMISS);
        }
        assert_eq!(keys.route(false, 55, 23, 1, 0), PASS);
        for n in 56..64 {
            assert_eq!(keys.route(false, n, 23, 0, 0), PASS);
        }
        assert!(!keys.pending());
        for key in [24, 25, 164, 85, 86, 87, 88, 126, 127] {
            for (action, repeat) in [(0, 0), (0, 1), (1, 0)] {
                assert_eq!(keys.route(true, 0, key, action, repeat), PASS);
            }
        }
        assert!(!keys.pending());
    }
}
