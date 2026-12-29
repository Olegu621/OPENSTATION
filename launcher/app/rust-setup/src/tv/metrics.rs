//! Captions and last successful measurement per typeface. Keep hot keys
//! across changes in network names and progress counters without holding
//! unbounded JNI references for the lifetime of the setup activity.
use std::collections::HashMap;

const LIMIT: usize = 256;

pub(crate) struct Caption<T> {
    pub value: T,
    metrics: [Option<(f32, f32)>; 2],
    used: u64,
}
impl<T> Caption<T> {
    pub fn width(&self, medium: bool, size: f32) -> Option<f32> {
        self.metrics[medium as usize].and_then(|(sz, w)| (sz == size).then_some(w))
    }
    pub fn measured(&mut self, medium: bool, size: f32, width: f32) {
        self.metrics[medium as usize] = Some((size, width));
    }
}
pub(crate) struct Captions<T> {
    count: u64,
    entries: HashMap<String, Caption<T>>,
}
impl<T> Default for Captions<T> {
    fn default() -> Self {
        Self {
            count: 0,
            entries: HashMap::new(),
        }
    }
}
impl<T> Captions<T> {
    pub fn resolve(
        &mut self,
        s: &str,
        create: impl FnOnce() -> Option<T>,
    ) -> Option<&mut Caption<T>> {
        self.count = self.count.wrapping_add(1);
        if !self.entries.contains_key(s) {
            let item = create()?;
            if self.entries.len() >= LIMIT {
                self.entries
                    .retain(|_, entry| self.count.wrapping_sub(entry.used) < LIMIT as u64 / 2);
            }
            self.entries.insert(
                s.to_owned(),
                Caption {
                    value: item,
                    metrics: [None; 2],
                    used: self.count,
                },
            );
        }
        let entry = self.entries.get_mut(s)?;
        entry.used = self.count;
        Some(entry)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bounded_cache_preserves_keyboard_captions_and_typefaces() {
        let mut c = Captions::default();
        let k = c.resolve("АБВ", || Some(64)).unwrap();
        k.measured(true, 34., 62.);
        k.measured(false, 34., 54.);
        for n in 0..4000 {
            c.resolve(&format!("Сеть {n}"), || Some(n)).unwrap();
            let key = c
                .resolve("АБВ", || panic!("hot key was discarded"))
                .unwrap();
            assert_eq!(key.value, 64);
            assert_eq!(key.width(true, 34.), Some(62.));
            assert_eq!(key.width(false, 34.), Some(54.));
            assert_eq!(key.width(true, 33.), None);
            assert!(c.entries.len() <= LIMIT);
        }
        assert!(c.resolve("missing", || None).is_none());
        assert_eq!(c.resolve("missing", || Some(77)).unwrap().value, 77);
    }
}
