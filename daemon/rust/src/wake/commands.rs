//! Local, final-transcript controls. Never consume a title, a quote or only
//! half of a compound request. Remote player I/O stays outside this module.
use super::{Bytes, Spoken};

pub(super) fn quoted(raw: &str) -> bool {
    raw.contains(['"', '«', '“', '»', '”', '„'])
}

// Match the normalized words in the actual transcript. Wake detection ignores
// digits, but a number must never be swallowed as part of a name in a command.
pub(super) fn without_name<'a>(text: &'a str, names: &str) -> &'a str {
    let mut matched = 0;
    for line in names.split(['/', ';', ',', '\n']) {
        let entry = line.split([':', '#', '@']).next().unwrap_or_default();
        let mut tail = text;
        let found = Spoken::new(entry, entry.contains('▁'), false, false).all(|c| {
            if let Some(next) = tail.strip_prefix(c) {
                tail = next;
                true
            } else {
                false
            }
        });
        if found && (tail.is_empty() || tail.starts_with(' ')) {
            matched = matched.max(text.len() - tail.len());
        }
    }
    text[matched..].trim_start()
}

#[repr(i32)]
#[derive(Clone, Copy, PartialEq, Debug)]
enum Music {
    None,
    Next,
    Prev,
    Pause,
    Resume,
    Stop,
    RepeatTrack,
    RepeatAll,
    RepeatOff,
    RepeatToggle,
}

impl Music {
    fn from_code(n: i32) -> Self {
        match n {
            1 => Self::Next,
            2 => Self::Prev,
            3 => Self::Pause,
            4 => Self::Resume,
            5 => Self::Stop,
            6 => Self::RepeatTrack,
            7 => Self::RepeatAll,
            8 => Self::RepeatOff,
            9 => Self::RepeatToggle,
            _ => Self::None,
        }
    }

    fn accepts(self, state: u8) -> bool {
        match self {
            Self::None => false,
            Self::Resume => state == 2,
            Self::RepeatTrack | Self::RepeatAll | Self::RepeatOff | Self::RepeatToggle => {
                matches!(state, 2 | 3)
            }
            _ => state == 3,
        }
    }
}

fn music(raw: &str, names: &str, interrupt: bool) -> Music {
    if quoted(raw) || raw.bytes().any(|b| b.is_ascii_digit() || b == b'%') {
        return Music::None;
    }
    let text: String = Spoken::new(raw, false, false, false).collect();
    let text = without_name(&text, names);
    if interrupt {
        return if text == "стоп" {
            Music::Stop
        } else {
            Music::None
        };
    }
    let text = text.strip_prefix("пожалуйста ").unwrap_or(text);
    match text.strip_suffix(" пожалуйста").unwrap_or(text) {
        "останови музыку" | "выключи музыку" | "останови воспроизведение" => {
            Music::Stop
        }
        "включи следующий трек"
        | "включи следующую песню"
        | "следующая композиция"
        | "пропусти трек"
        | "дальше"
        | "далее"
        | "следующая"
        | "следующее"
        | "следующий"
        | "следующая песня"
        | "следующий трек" => Music::Next,
        "включи предыдущий трек"
        | "включи предыдущую песню"
        | "предыдущая композиция"
        | "предыдущая"
        | "предыдущее"
        | "предыдущий"
        | "предыдущая песня"
        | "предыдущий трек" => Music::Prev,
        "поставь музыку на паузу"
        | "музыку на паузу"
        | "поставь на паузу музыку"
        | "приостанови музыку"
        | "пауза"
        | "на паузу"
        | "поставь на паузу" => Music::Pause,
        "продолжи музыку"
        | "возобнови музыку"
        | "продолжить воспроизведение"
        | "сними музыку с паузы"
        | "продолжить"
        | "продолжи"
        | "продолжай"
        | "возобнови"
        | "сними с паузы" => Music::Resume,
        "одну песню на репит"
        | "песню на репит"
        | "трек на репит"
        | "этот трек на репит"
        | "эту песню на репит"
        | "на репит"
        | "поставь на репит"
        | "включи репит"
        | "включи повтор трека"
        | "повтор одного трека"
        | "повтор трека"
        | "повторяй этот трек"
        | "повторяй эту песню"
        | "повторяй трек"
        | "повторяй песню"
        | "на повтор"
        | "поставь на повтор"
        | "зацикли трек"
        | "зацикли песню"
        | "закрути на репит" => Music::RepeatTrack,
        "повторяй очередь"
        | "повторяй плейлист"
        | "повтор очереди"
        | "повтор плейлиста"
        | "повторяй все" => Music::RepeatAll,
        "выключи повтор"
        | "убери повтор"
        | "отключи повтор"
        | "выключи репит"
        | "убери репит"
        | "без повтора" => Music::RepeatOff,
        _ => Music::None,
    }
}

/// # Safety
/// Caller provides immutable, readable transcript and name buffers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_voice_music(raw: Bytes, names: Bytes, interrupt: u8) -> i32 {
    // SAFETY: borrowed only for this call.
    let (text, names) = unsafe { (raw.read(), names.read()) };
    let (Ok(text), Ok(names)) = (core::str::from_utf8(text), core::str::from_utf8(names)) else {
        return 0;
    };
    music(text, names, interrupt != 0) as i32
}

#[repr(C)]
#[derive(Debug, PartialEq)]
pub struct Choice {
    index: i32,
    idle: u8,
}

fn select(cmd: Music, states: &[u8], dialog: bool) -> Choice {
    let result = |index, idle| Choice {
        index,
        idle: u8::from(idle),
    };
    if cmd == Music::None {
        return result(-1, false);
    }
    let mut chosen = None;
    let mut multiple = false;
    let mut paused = false;
    let mut playing = false;
    for (i, &state) in states.iter().enumerate() {
        match state {
            1 => {}
            2 => paused = true,
            3 => playing = true,
            _ => return result(-2, false),
        }
        if cmd.accepts(state) && chosen.replace(i).is_some() {
            multiple = true;
        }
    }
    if multiple {
        return result(
            if matches!(cmd, Music::Pause | Music::Stop) {
                -3
            } else {
                -4
            },
            false,
        );
    }
    if let Some(i) = chosen {
        return result(i as i32, false);
    }
    let idle = !paused && !playing;
    let code = match cmd {
        Music::Next if dialog => -1,
        Music::Next => -5,
        Music::Resume => -6,
        Music::Pause if paused => -7,
        _ => -8,
    };
    result(code, idle)
}

/// # Safety
/// The array contains one readable status byte per service for the call.
/// 0 means uncertain, 1 idle, 2 paused, 3 playing.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_voice_pick(cmd: i32, states: Bytes, dialog: u8) -> Choice {
    if states.size > i32::MAX as usize {
        return Choice { index: -2, idle: 0 };
    }
    // SAFETY: the C++ owner lends this buffer for the duration of the call.
    select(Music::from_code(cmd), unsafe { states.read() }, dialog != 0)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_spoken_name_and_phrases() {
        assert_eq!(
            music("Окей Алиса, дальше", "▁о кей ▁а ли са @alice", false),
            Music::Next
        );
        assert_eq!(music("Серёга, пауза", "серега", false), Music::Pause);
        assert_eq!(music("Серёга, пауза", "сер", false), Music::None);
        assert_eq!(music("дальше и тише", "", false), Music::None);
        assert_eq!(music("Алиса, далее", "алиса", false), Music::Next);
        assert_eq!(music("далее по списку", "", false), Music::None);
        assert_eq!(music("Пауза»", "", false), Music::None);
        assert_eq!(music("Алиса стоп", "алиса", true), Music::Stop);
        assert_eq!(music("Алиса стоп 2", "алиса", true), Music::None);
        assert_eq!(music("Алиса стоп", "алиса", false), Music::None);
    }
    #[test]
    fn selection_is_command_specific() {
        assert_eq!(select(Music::Pause, &[1, 2, 3], false).index, 2);
        assert_eq!(select(Music::Resume, &[1, 2, 3], false).index, 1);
        assert_eq!(select(Music::Stop, &[3, 3], false).index, -3);
        assert_eq!(select(Music::Pause, &[3, 3], false).index, -3);
        assert_eq!(select(Music::Resume, &[2, 2], false).index, -4);
        assert_eq!(select(Music::Stop, &[3, 3, 0], false).index, -2);
        assert_eq!(select(Music::Next, &[3, 3], false).index, -4);
        assert_eq!(
            select(Music::Next, &[1, 1], true),
            Choice { index: -1, idle: 1 }
        );
    }
}
