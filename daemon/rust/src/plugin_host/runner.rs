//! Policy and data conversion shared by declarative plug-in runners.
//! The caller owns the station transports. Never evaluate substituted text
//! as another template, and never expose unrelated settings to a request.
mod abi;
mod template;
#[cfg(test)]
mod tests;
mod wol;

use http::Uri;

fn station_tool(name: &str) -> bool {
    matches!(
        name,
        "set_led_ring"
            | "set_led_screen"
            | "show_screen_banner"
            | "set_volume"
            | "set_eq_preset"
            | "set_audio_route"
            | "set_mic_mute"
            | "play_sound"
            | "music_control"
            | "radio_control"
            | "manage_apps"
            | "manage_timer"
            | "tv_hdmi_cec"
            | "remote_control"
            | "bluetooth_control"
    )
}

// Identical normalization on manifest phrases and spoken commands. Only
// ASCII and Russian are case folded. Preserve letters from other scripts.
fn phrase(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let mut space = false;
    for c in input.chars() {
        let c = match c {
            'Ё' | 'ё' => 'е',
            'А'..='Я' => c.to_lowercase().next().unwrap_or(c),
            _ if c.is_ascii_alphanumeric() => c.to_ascii_lowercase(),
            _ if c.is_whitespace() => {
                space = !out.is_empty();
                continue;
            }
            _ if c.is_ascii() => continue,
            _ => c,
        };
        if space {
            out.push(' ');
            space = false;
        }
        out.push(c);
    }
    out
}

fn url(input: &str) -> Option<Uri> {
    if !input.starts_with("https://") && !input.starts_with("http://") {
        return None;
    }
    if input
        .bytes()
        .any(|b| b <= b' ' || matches!(b, b'\\' | b'#' | 127))
    {
        return None;
    }
    let parsed = input.parse::<Uri>().ok()?;
    let authority = parsed.authority()?;
    if authority.host().is_empty() || authority.as_str().contains('@') {
        return None;
    }
    let port = authority.as_str().strip_prefix(authority.host())?;
    if !port.is_empty() && authority.port_u16().is_none_or(|n| n == 0) {
        return None;
    }
    Some(parsed)
}

fn download(input: &str) -> bool {
    url(input).is_some_and(|uri| uri.path().len() > 1 && !uri.path().ends_with('/'))
}

// Literal endpoint check shared between initial URLs, redirects and replies.
// This does not resolve a DNS name or authorize a resolved address.
fn local(input: &str) -> bool {
    let Some(uri) = url(input) else {
        return true;
    };
    let Some(host) = uri.host() else {
        return true;
    };
    let host = host.strip_suffix('.').unwrap_or(host);
    !crate::proxy::public_host(host) || host.eq_ignore_ascii_case("localhost.localdomain")
}
