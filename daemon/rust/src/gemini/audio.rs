use base64::{
    Engine as _, alphabet,
    engine::{DecodePaddingMode, GeneralPurpose, GeneralPurposeConfig},
};

const DECODER: GeneralPurpose = GeneralPurpose::new(
    &alphabet::STANDARD,
    GeneralPurposeConfig::new().with_decode_padding_mode(DecodePaddingMode::Indifferent),
);

pub(super) fn rate(mime: &str) -> Option<i32> {
    let mut parts = mime.split(';');
    let format = parts.next()?.trim();
    if !format.eq_ignore_ascii_case("audio/pcm") && !format.eq_ignore_ascii_case("audio/l16") {
        return None;
    }
    for part in parts {
        if let Some((name, value)) = part.split_once('=') {
            if name.trim().eq_ignore_ascii_case("rate") {
                let rate = value.trim().parse::<i32>().unwrap_or_default();
                if (8000..=48000).contains(&rate) {
                    return Some(rate);
                }
                break;
            }
        }
    }
    Some(24000)
}

pub(super) fn decode(value: &str) -> Option<Vec<u8>> {
    if value.is_empty() {
        return None;
    }
    // Decode the ordinary standard alphabet in one pass. Only scan for
    // legacy whitespace or URL-safe forms if the fast path failed.
    let pcm = DECODER
        .decode(value)
        .or_else(|error| {
            if !value
                .bytes()
                .any(|b| b.is_ascii_whitespace() || b == b'-' || b == b'_')
            {
                return Err(error);
            }
            let normalized = value
                .bytes()
                .filter(|b| !b.is_ascii_whitespace())
                .map(|b| match b {
                    b'-' => b'+',
                    b'_' => b'/',
                    other => other,
                })
                .collect::<Vec<_>>();
            DECODER.decode(normalized)
        })
        .ok()?;
    (!pcm.is_empty() && pcm.len() % 2 == 0).then_some(pcm)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_pcm_media_type_and_rate_parameter() {
        assert_eq!(rate("Audio/L16;bitrate=32000; RATE = 16000"), Some(16000));
        assert_eq!(rate("audio/pcm;rate=48000"), Some(48000));
        assert_eq!(rate("audio/pcm;rate=128000"), Some(24000));
        assert_eq!(rate("audio/pcmu"), None);
        assert_eq!(rate("audio/pcmnoise"), None);
    }
    #[test]
    fn invalid_or_truncated_samples_are_never_played() {
        for data in ["", "AA", "AAEC", "AAEC!", "AAA=abc", "A???AA=", "AAAA=="] {
            assert!(decode(data).is_none(), "{data}");
        }
        assert_eq!(decode("AAA="), Some(vec![0, 0]));
        assert_eq!(decode("__8\n"), Some(vec![255, 255]));
        assert_eq!(decode("AAEC AwQF"), Some(vec![0, 1, 2, 3, 4, 5]));
    }
}
