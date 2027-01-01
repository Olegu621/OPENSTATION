//! Extend only the two foreground graphs. Never add anything to the common
//! base, reply, echo or interrupted-command graphs.
use super::{Bytes, Lexicon, MARKER};
use crate::wake::instant;
use core::ffi::c_void;
use std::fmt::Write as _;

/// Unlike arbitrary wake names, partial spelling is unsafe here. Dropping
/// even one unknown syllable can turn a different word into a command.
pub(super) fn tokens(lex: &Lexicon, phrase: &str) -> Option<String> {
    let mut result = String::new();
    for word in phrase.split_ascii_whitespace() {
        let token = format!("{MARKER}{word}");
        let mut rest = token.as_str();
        while !rest.is_empty() {
            let size = lex.longest(rest.as_bytes());
            if size == 0 {
                // Older dictionaries have word-initial pieces without a marker.
                rest = rest.strip_prefix(MARKER)?;
                continue;
            }
            if !result.is_empty() {
                result.push(' ')
            }
            result.push_str(rest.get(..size)?);
            rest = rest.get(size..)?;
        }
    }
    (!result.is_empty()).then_some(result)
}

/// The small Russian model can segment a word ending both ways, e.g.
/// "дел а й"/"де ла й" or "нов и"/"но ви". Rebalance a short vowel
/// suffix only if every replacement exists AND the spelling stays exact.
/// At most one variant per rule, no phonetic guesses or shorter phrases.
pub(super) fn alternate(lex: &Lexicon, spelling: &str) -> Option<String> {
    let mut parts: Vec<String> = spelling
        .split_ascii_whitespace()
        .map(str::to_owned)
        .collect();
    let mut changed = false;
    for i in 1..parts.len() {
        let right = parts[i].as_str();
        if right.chars().count() != 1 || !"аеёиоуыэюя".contains(right) {
            continue;
        }
        let Some((at, c)) = parts[i - 1].char_indices().last() else {
            continue;
        };
        if !matches!(c, 'а'..='я') || "аеёиоуыэюяйьъ".contains(c) {
            continue;
        }
        let left = &parts[i - 1][..at];
        if left.trim_start_matches(MARKER).chars().count() < 2 || !lex.contains(left.as_bytes()) {
            continue;
        }
        let join = format!("{c}{right}");
        if !lex.contains(join.as_bytes()) {
            continue;
        }
        parts[i - 1].truncate(at);
        parts[i] = join;
        changed = true;
    }
    changed.then(|| parts.join(" "))
}

/// Preserve the original quick actions. Add complete, alternative token
/// paths before shorter suffixes can take over, and consume negated phrases.
/// This also protects the built-in player with the custom list switched off.
fn protect_playback(lex: &Lexicon, stock: &str, graph: &mut String) {
    let no = tokens(lex, "не");
    let dont = tokens(lex, "не делай");
    // Match the word-initial variants that the stock graph already uses
    // for "тише". A suffix-only hit on a long request is intentionally
    // ineligible. Keep every syllable of the verb in the graph too.
    for (spelling, title) in [
        ("▁с де ла й ▁ ти ше", "сделайтише"),
        ("▁с дел а й ▁ ти ше", "сделайтише"),
        ("▁у б а в ь ▁гр ом ко сть", "убавьгромкость"),
    ] {
        if !stock.lines().any(|line| {
            line.ends_with(" @music_quieter_long")
                && line
                    .split(" :")
                    .next()
                    .unwrap_or("")
                    .replace([' ', '▁'], "")
                    == title
        }) || !spelling
            .split_ascii_whitespace()
            .all(|s| lex.contains(s.as_bytes()))
        {
            continue;
        }
        let _ = writeln!(graph, "{spelling} :1.42 #0.17 @music_quieter_long");
        if let Some(prefix) = &no {
            let _ = writeln!(graph, "{prefix} {spelling} :1.42 #0.17 @os_ic_deny");
        }
    }
    for line in stock.lines() {
        let Some((body, tag)) = line.rsplit_once(" @music_") else {
            continue;
        };
        let Some((spelling, props)) = body.split_once(" :") else {
            continue;
        };
        let Some((_, min)) = props.split_once(" #") else {
            continue;
        };
        if let Some(other) = alternate(lex, spelling) {
            let _ = writeln!(graph, "{other} :1.42 #{min} @music_{tag}");
            if let Some(prefix) = &no {
                let _ = writeln!(graph, "{prefix} {other} :1.42 #{min} @os_ic_deny");
            }
        }
        if let Some(prefix) = &no {
            let _ = writeln!(graph, "{prefix} {body} @os_ic_deny");
        }
        let word = spelling.replace(' ', "");
        // A single short conjunction or pronoun can fit inside the
        // encoder's onset uncertainty. Keep common sentence fragments
        // non-executable even when their last syllables match a command.
        if matches!(tag, "quieter" | "louder" | "next") {
            for before in ["а", "я", "он", "мы", "ты", "что", "это", "как"] {
                if let Some(prefix) = tokens(lex, before) {
                    let _ = writeln!(graph, "{prefix} {body} @os_ic_deny");
                }
            }
        }
        if let Some(prefix) = &dont {
            if matches!(
                word.trim_start_matches(MARKER),
                "тише" | "потише" | "громче" | "погромче"
            ) {
                let _ = writeln!(graph, "{prefix} {body} @os_ic_deny");
            }
        }
    }
}

fn conflicts(words: &str, graph: &str) -> bool {
    graph.lines().any(|line| {
        let old = line.split([':', '#', '@']).next().unwrap_or("").trim();
        if old.is_empty() {
            return false;
        }
        let a = old.replace(' ', "").replace(MARKER, " ");
        let b = words.replace(' ', "").replace(MARKER, " ");
        let (a, b) = (a.trim(), b.trim());
        // Even when the tokenizer offers alternate segmentations the same
        // spoken keyword must remain owned by the original feature.
        !a.is_empty() && (instant::overlaps(a, b) || instant::overlaps(b, a))
    })
}

fn append(lex: &Lexicon, phrase: &str, ticket: u32, graph: &mut String) -> bool {
    let Some(spelling) = tokens(lex, phrase) else {
        return false;
    };
    if conflicts(&spelling, graph) {
        return false;
    }
    if !graph.is_empty() && !graph.ends_with('\n') {
        graph.push('\n')
    }
    let (boost, threshold) = if phrase.contains(' ') {
        ("1.42", "0.16")
    } else {
        ("1.05", "0.23")
    };
    // A word before the command can be acoustically short enough to lie
    // inside one encoder chunk. Keep an explicit negative branch, consumed
    // by the recognizer without a ticket, as well as the history guard.
    let deny = tokens(lex, "не");
    // Use one complete spelling. Competing branches with the same label
    // displace one another in the four hypotheses available to the decoder.
    let spelling = alternate(lex, &spelling).unwrap_or(spelling);
    if let Some(no) = deny {
        let _ = writeln!(graph, "{no} {spelling} :{boost} #{threshold} @os_ic_deny");
    }
    writeln!(
        graph,
        "{spelling} :{boost} #{threshold} @os_ic_{ticket:08x}"
    )
    .is_ok()
}

/// # Safety
/// Owner provides a live vocabulary and lends both graphs until this call
/// returns. The callback must copy the supplied bytes synchronously without
/// altering any input or retaining the pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_instant_graph(
    lex: *const Lexicon,
    names: Bytes,
    base: Bytes,
    revision: u32,
    playing: bool,
    ctx: *mut c_void,
    write: extern "C" fn(*mut c_void, Bytes),
) {
    if revision == 0 && !playing {
        return;
    }
    // SAFETY: held by the detector worker for this call.
    let (Some(lex), Ok(names), Ok(base)) = (unsafe {
        (
            lex.as_ref(),
            std::str::from_utf8(names.read()),
            std::str::from_utf8(base.read()),
        )
    }) else {
        return;
    };
    let mut graph = if base.is_empty() { names } else { base }.to_owned();
    let before = graph.len();
    if playing {
        protect_playback(lex, base, &mut graph);
    }
    instant::compile(revision, playing, |r, id| {
        append(lex, &r.phrase, id, &mut graph)
    });
    if graph.len() > before {
        write(
            ctx,
            Bytes {
                data: graph.as_ptr(),
                size: graph.len(),
            },
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn preserve_letters_and_require_complete_dictionary_for_an_alternative() {
        let spelling = "▁с дел а й ▁по ти ше";
        let lex = Lexicon::parse(
            "▁не 1\nде 2\nла 3\n▁по 4\nти 5\nше 6\nдел 7\nа 8\nй 9\n▁с 10\n".as_bytes(),
        );
        let alt = alternate(&lex, spelling).unwrap();
        assert_eq!(alt, "▁с де ла й ▁по ти ше");
        assert_eq!(alt.replace(' ', ""), spelling.replace(' ', ""));
        assert!(alternate(&lex, &alt).is_none());
        assert!(alternate(&Lexicon::parse("де 1\n".as_bytes()), spelling).is_none());
        let mut extra = String::new();
        let music = format!("{spelling} :1.20 #0.17 @music_quieter_long\n");
        protect_playback(&lex, &music, &mut extra);
        assert!(extra.contains(&format!("{alt} :1.42 #0.17 @music_quieter_long")));
        assert!(extra.contains("▁не ▁с дел а й ▁по ти ше :1.20 #0.17 @os_ic_deny"));
    }
    #[test]
    fn exact_spelling_or_no_rule() {
        let lex = Lexicon::parse("▁слу 1\nшай 2\n▁пес 3\nню 4\n".as_bytes());
        let mut s = "▁а ли са @алиса".to_owned();
        assert!(!append(&lex, "слушай эту песню", 67, &mut s));
        assert_eq!(s, "▁а ли са @алиса");
        assert!(append(&lex, "слушай песню", 67, &mut s));
        assert_eq!(
            s,
            "▁а ли са @алиса\n▁слу шай ▁пес ню :1.42 #0.16 @os_ic_00000043\n"
        );
        assert!(!append(&lex, "слушай песню", 69, &mut s));
    }
    #[test]
    fn a_negated_command_gets_a_non_executable_label() {
        let lex = Lexicon::parse("▁не 1\n▁открой 2\n▁радио 3\n".as_bytes());
        let mut graph = String::new();
        assert!(append(&lex, "открой радио", 79, &mut graph));
        assert!(graph.starts_with("▁не ▁открой ▁радио "));
        assert!(graph.contains("@os_ic_deny\n▁открой ▁радио "));
        assert_eq!(graph.matches("@os_ic_0000004f").count(), 1);
    }
    #[test]
    fn short_words_inside_a_sentence_are_not_actions() {
        let lex = Lexicon::parse("▁он 1\n▁ти 2\nше 3\n▁а 4\n▁да 5\nль 6\n".as_bytes());
        let stock = "▁ти ше :1.35 #0.17 @music_quieter\n▁да ль ше :1.10 #0.19 @music_next\n";
        let mut extra = String::new();
        protect_playback(&lex, stock, &mut extra);
        assert!(extra.contains("▁он ▁ти ше :1.35 #0.17 @os_ic_deny"));
        assert!(extra.contains("▁а ▁да ль ше :1.10 #0.19 @os_ic_deny"));
        assert!(!extra.contains("@music_"));
    }
    #[test]
    fn preserve_names_and_native_music() {
        let g = "▁а ли са :1.2 #0.18 @алиса\n▁с де лай ▁ти ше @music_quieter_long\n";
        for bad in [
            "▁али са",
            "▁а ли са ▁до мой",
            "▁сде лай ▁ти ше",
            "▁ти ше",
            "▁с де лай",
        ] {
            assert!(conflicts(bad, g), "{bad}");
        }
        assert!(!conflicts("▁али са ми", g));
        assert!(!conflicts("▁у бавь ▁му зы ку", g));
    }
}
