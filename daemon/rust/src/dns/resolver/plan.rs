//! Share the caller's deadline across DNS, IPv4, IPv6 and retries. At most
//! two handshakes may overlap, including on hosts with a long address list.
use std::net::SocketAddr;
use std::time::Duration;

pub(super) const WIDTH: usize = 2;
const MAX_ENDPOINTS: usize = 32;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) enum Profile {
    Http,
    Voice,
    Radio,
    Gateway,
    Mqtt,
}

impl Profile {
    pub(super) fn from_id(id: u32) -> Option<Self> {
        match id {
            0 => Some(Self::Http),
            1 => Some(Self::Voice),
            2 => Some(Self::Radio),
            3 => Some(Self::Gateway),
            4 => Some(Self::Mqtt),
            _ => None,
        }
    }

    pub(super) fn dns_budget(self, total: Duration) -> Duration {
        total.min(Duration::from_secs(if self == Self::Http { 5 } else { 3 }))
    }

    pub(super) fn nodelay(self) -> bool {
        matches!(self, Self::Voice | Self::Radio)
    }

    pub(super) fn candidates(self, addresses: impl Iterator<Item = SocketAddr>) -> Vec<SocketAddr> {
        let mut v4 = Vec::new();
        let mut v6 = Vec::new();
        let mut prefer_v4 = matches!(self, Self::Http | Self::Voice | Self::Mqtt);
        for (index, addr) in addresses.enumerate() {
            if index == 0 {
                prefer_v4 |= addr.is_ipv4();
            }
            let family = if addr.is_ipv4() { &mut v4 } else { &mut v6 };
            if family.len() < MAX_ENDPOINTS && !family.contains(&addr) {
                family.push(addr);
            }
            if v4.len() == MAX_ENDPOINTS && v6.len() == MAX_ENDPOINTS {
                break;
            }
        }
        let (first, second) = if prefer_v4 { (v4, v6) } else { (v6, v4) };
        let mut order = Vec::with_capacity(MAX_ENDPOINTS.min(first.len() + second.len()));
        for index in 0..first.len().max(second.len()) {
            for family in [&first, &second] {
                if let Some(&addr) = family.get(index) {
                    order.push(addr);
                    if order.len() == MAX_ENDPOINTS {
                        return order;
                    }
                }
            }
        }
        order
    }

    // One dead route must not use the budget for every remaining address.
    // Always give a viable route a chance to complete even on a large RRset.
    pub(super) fn attempt(self, left: Duration, candidates_left: usize) -> Duration {
        let ceiling = Duration::from_millis(match self {
            Self::Voice => 3500,
            Self::Http => 4000,
            Self::Mqtt => 3000,
            Self::Gateway | Self::Radio => 30000,
        });
        let batches = candidates_left.div_ceil(WIDTH).clamp(1, MAX_ENDPOINTS) as u32;
        (left / batches)
            .max(Duration::from_millis(300))
            .min(ceiling)
            .min(left)
    }
}

pub(super) fn stagger(left: Duration) -> Duration {
    (left / 4).min(Duration::from_millis(200))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::{Ipv4Addr, Ipv6Addr, SocketAddrV6};

    #[test]
    fn interleave_families_remove_repeated_answers_and_keep_scopes() {
        let a = SocketAddr::from((Ipv4Addr::LOCALHOST, 443));
        let b = SocketAddr::from((Ipv4Addr::new(192, 0, 2, 1), 443));
        let x = SocketAddr::V6(SocketAddrV6::new(Ipv6Addr::LOCALHOST, 443, 0, 1));
        let y = SocketAddr::V6(SocketAddrV6::new(Ipv6Addr::LOCALHOST, 443, 0, 2));
        let data = [x, x, y, a, b, b];
        for profile in [Profile::Voice, Profile::Mqtt, Profile::Http] {
            assert_eq!(profile.candidates(data.into_iter()), [a, x, b, y]);
        }
        for profile in [Profile::Radio, Profile::Gateway] {
            assert_eq!(profile.candidates(data.into_iter()), [x, a, y, b]);
            assert_eq!(profile.candidates([a, x, b, y].into_iter()), [a, x, b, y]);
        }
        assert_eq!(Profile::Voice.candidates([x, y].into_iter()), [x, y]);
    }

    #[test]
    fn long_answer_never_hides_the_other_family() {
        let last = SocketAddr::from((Ipv6Addr::LOCALHOST, 123));
        let many = (1..=90).map(|i| SocketAddr::from(([192, 0, 2, i], 123)));
        let selected = Profile::Http.candidates(many.chain([last]));
        assert_eq!(selected.len(), MAX_ENDPOINTS);
        assert_eq!(selected[1], last);
    }

    #[test]
    fn every_deadline_includes_dns_and_socket_attempts() {
        assert!(Profile::from_id(5).is_none());
        for id in 0..5 {
            let profile = Profile::from_id(id).unwrap();
            assert_eq!(profile.nodelay(), id == 1 || id == 2);
            for ms in [0, 1, 25, 100, 800, 2765, 8000, 30000] {
                let left = Duration::from_millis(ms);
                assert!(profile.dns_budget(left) <= left);
                assert!(stagger(left) <= left / 4);
                for count in 1..=32 {
                    let budget = profile.attempt(left, count);
                    assert!(budget <= left);
                    if ms > 0 {
                        assert!(stagger(left) < budget);
                    }
                }
            }
        }
        assert_eq!(
            Profile::Http.dns_budget(Duration::from_secs(8)),
            Duration::from_secs(5)
        );
        assert_eq!(
            Profile::Voice.dns_budget(Duration::from_secs(8)),
            Duration::from_secs(3)
        );
        assert_eq!(
            Profile::Gateway.attempt(Duration::from_secs(8), 4),
            Duration::from_secs(4)
        );
    }
}
