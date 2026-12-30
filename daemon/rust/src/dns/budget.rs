//! Each parallel batch gets one subdeadline. A completed batch returns all
//! unused time to the parent window, including time for the Live upgrade.

// ProxyPhase in dns_rust.hpp. Receive integers so invalid input fails closed.
const IO: u32 = 0;
const DNS: u32 = 1;
const TLS: u32 = 2;
const DOH: u32 = 3;
const RETRYABLE: u32 = 4;

#[unsafe(no_mangle)]
pub extern "C" fn os_dns_proxy_ms(left: i32, phase: u32, cancelled: bool) -> i32 {
    if cancelled || left <= 0 {
        return 0;
    }
    match phase {
        IO => left,
        DNS => left / 3,
        TLS => left / 2,
        // http_perform can spend 1500 ms on clock sync and raises small
        // timeouts to 500 ms on each redirect. Check before every hop.
        DOH if left >= 1500 => left,
        // Allow a normal setup attempt before trying another candidate.
        RETRYABLE => left.min((left / 2).max(3200)),
        _ => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cached_dns_probes_and_upgrades_share_the_remainder() {
        let limit = |ms, phase| os_dns_proxy_ms(ms, phase, false);
        let total = 8000;
        let cache = limit(total, RETRYABLE);
        assert_eq!(cache, 4000);
        let dns = limit(total - cache, DNS);
        let probes = limit(total - cache - dns, TLS);
        let upgrade = limit(total - cache - dns - probes, IO);
        assert_eq!((dns, probes, upgrade), (1333, 1333, 1334));
        // Fast failures release time for the next address.
        assert_eq!(limit(total - 500 - 500 - 200, RETRYABLE), 3400);
        assert_eq!(limit(2200, RETRYABLE), 2200);
    }

    #[test]
    fn never_renew_expired_or_cancelled_work() {
        for phase in [IO, DNS, TLS, DOH, RETRYABLE] {
            for left in [i32::MIN, -1, 0, 1, 1499, 1500, 3200, 8000, i32::MAX] {
                assert_eq!(os_dns_proxy_ms(left, phase, true), 0);
                assert!((0..=left.max(0)).contains(&os_dns_proxy_ms(left, phase, false)));
            }
        }
        assert_eq!(os_dns_proxy_ms(1499, DOH, false), 0);
        assert_eq!(os_dns_proxy_ms(1500, DOH, false), 1500);
        assert_eq!(os_dns_proxy_ms(8000, 99, false), 0);
    }
}
