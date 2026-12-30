//! Single pass over literal text. Only a fallback written in the original
//! template can be another expression. Input values are always opaque.
use std::borrow::Cow;

pub(super) const LIMIT: usize = 1024 * 1024;
const MAX_DEPTH: usize = 8;

pub(super) trait Values {
    fn lookup(&mut self, argument: bool, key: &str) -> Option<&str>;
}

#[derive(Clone, Copy)]
pub(super) enum Mode {
    Plain,
    Url,
    Json,
}

struct Buffer(Vec<u8>);
impl Buffer {
    fn append(&mut self, bytes: &[u8]) -> Option<()> {
        if bytes.len() > LIMIT - self.0.len() {
            return None;
        }
        self.0.extend_from_slice(bytes);
        Some(())
    }
    fn value(&mut self, s: &str, mode: Mode, argument: bool) -> Option<()> {
        const HEX: &[u8] = b"0123456789ABCDEF";
        if s.len() > LIMIT {
            return None;
        }
        match mode {
            Mode::Plain => self.append(s.as_bytes()),
            Mode::Json => {
                let quoted = serde_json::to_string(s).ok()?;
                self.append(&quoted.as_bytes()[1..quoted.len() - 1])
            }
            Mode::Url => {
                // An argument is one form component. A setting can be a base
                // URL, so keep its separators, but strip HTTP control bytes.
                let mut start = 0;
                for (i, c) in s.bytes().enumerate() {
                    let escape = if argument {
                        !(c.is_ascii_alphanumeric() || matches!(c, b'-' | b'_' | b'.' | b'~'))
                    } else {
                        c.is_ascii_control()
                    };
                    if !escape {
                        continue;
                    }
                    self.append(&s.as_bytes()[start..i])?;
                    if argument {
                        if c == b' ' {
                            self.append(b"+")?;
                        } else {
                            self.append(&[b'%', HEX[(c >> 4) as usize], HEX[(c & 15) as usize]])?;
                        }
                    }
                    start = i + 1;
                }
                self.append(&s.as_bytes()[start..])
            }
        }
    }
}

fn close(s: &str) -> Option<usize> {
    let bytes = s.as_bytes();
    let mut i = 0;
    let mut depth = 1;
    while i + 1 < bytes.len() {
        match &bytes[i..i + 2] {
            b"{{" => {
                depth += 1;
                i += 2;
            }
            b"}}" => {
                depth -= 1;
                if depth == 0 {
                    return Some(i);
                }
                i += 2;
            }
            _ => i += 1,
        }
    }
    None
}

fn substitute(
    out: &mut Buffer,
    mut expr: &str,
    values: &mut impl Values,
    mode: Mode,
) -> Option<()> {
    let mut escape = false;
    for _ in 0..MAX_DEPTH {
        let expr_trimmed = expr.trim_ascii();
        let (key, default) = expr_trimmed.split_once('|').unwrap_or((expr_trimmed, ""));
        let key = key.trim_ascii();
        let reference = key
            .strip_prefix("args.")
            .map(|k| (true, k))
            .or_else(|| key.strip_prefix("settings.").map(|k| (false, k)));
        if let Some((arg, name)) = reference {
            escape |= arg;
            if let Some(value) = values.lookup(arg, name).filter(|v| !v.is_empty()) {
                return out.value(value, mode, escape);
            }
        }
        let Some(nested) = default
            .strip_prefix("{{")
            .and_then(|v| v.strip_suffix("}}"))
        else {
            return out.value(default, mode, escape);
        };
        expr = nested;
    }
    None
}

pub(super) fn render<'a>(
    input: &'a str,
    values: &mut impl Values,
    mode: Mode,
) -> Option<Cow<'a, str>> {
    if input.len() > LIMIT {
        return None;
    }
    if !input.contains("{{") {
        return Some(Cow::Borrowed(input));
    }
    let mut rest = input;
    let mut out = Buffer(Vec::with_capacity(
        input.len().saturating_add(32).min(LIMIT),
    ));
    while let Some(open) = rest.find("{{") {
        let after = &rest[open + 2..];
        let Some(end) = close(after) else {
            break;
        };
        out.append(&rest.as_bytes()[..open])?;
        substitute(&mut out, &after[..end], values, mode)?;
        rest = &after[end + 2..];
    }
    out.append(rest.as_bytes())?;
    Some(Cow::Owned(String::from_utf8(out.0).ok()?))
}
