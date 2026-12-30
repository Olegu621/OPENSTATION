//! VirtualMonitor wire format, shared by native capture and the browser.
pub mod avc;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Profile {
    pub id: &'static str,
    pub width: u16,
    pub height: u16,
    pub bitrate: u32,
}
impl Profile {
    const fn new(id: &'static str, width: u16, height: u16, bitrate: u32) -> Self {
        Self {
            id,
            width,
            height,
            bitrate,
        }
    }
    pub const ALL: [Self; 4] = [
        Self::new("480p", 848, 480, 1_500_000),
        Self::new("720p", 1280, 720, 4_000_000),
        Self::new("1080p", 1920, 1080, 12_000_000),
        Self::new("1080p-max", 1920, 1080, 16_000_000),
    ];
    pub fn from_id(id: &str) -> Option<Self> {
        Self::ALL.into_iter().find(|p| p.id == id)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_tested_encoder_settings_are_selectable() {
        for p in Profile::ALL {
            assert_eq!(Profile::from_id(p.id), Some(p));
            assert_eq!(p.width % 16, 0);
        }
        for id in ["", "4K", "720P", "--bugreport", "1080p 180"] {
            assert!(Profile::from_id(id).is_none());
        }
        assert_eq!(Profile::from_id("480p").unwrap().width, 848);
        assert!(Profile::ALL.into_iter().map(|p| p.bitrate).is_sorted());
    }
}
