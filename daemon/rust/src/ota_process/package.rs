//! Verify a launcher update by comparing the installed bytes for user 0.
//! A PackageManager success string is neither necessary nor sufficient.
use serde_json::Value;
use std::ffi::CStr;

#[cfg(any(target_os = "android", target_os = "linux"))]
pub(super) mod device;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Failure {
    File,
    Stage,
    Space,
    Signature,
    Conflict,
    Downgrade,
    Interrupted,
    Unverified,
    Rejected,
    Unavailable,
}

impl Failure {
    fn message(self) -> &'static CStr {
        match self {
            Self::File => c"Не удалось проверить файл лаунчера. Загрузите обновление заново.",
            Self::Stage => c"Не удалось подготовить копию лаунчера для Android. Проверьте свободное место.",
            Self::Space => c"Недостаточно места для лаунчера. Освободите место на станции и повторите обновление.",
            Self::Signature => c"Подпись лаунчера отличается. Установленный лаунчер сохранён. Обратитесь в поддержку.",
            Self::Conflict => c"Конфликт с установленным лаунчером (INSTALL_FAILED_UPDATE_INCOMPATIBLE). Не удаляйте его. Обратитесь в поддержку.",
            Self::Downgrade => c"На станции уже установлен более новый лаунчер (INSTALL_FAILED_VERSION_DOWNGRADE).",
            Self::Interrupted => c"Android не завершил установку лаунчера вовремя. Проверьте версию в разделе «Система».",
            Self::Unverified => c"Android сообщил об установке, но подтвердить файл лаунчера не удалось.",
            Self::Rejected => c"Android отклонил установку лаунчера. Проверьте журнал обновления.",
            Self::Unavailable => c"Не удалось получить подтверждение от установщика Android.",
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Mode {
    Stream,
    Path,
    Legacy,
}

struct Attempt {
    code: Option<i32>,
    timeout: bool,
    output: Vec<u8>,
}

impl Attempt {
    fn failure(&self) -> Failure {
        let msg = String::from_utf8_lossy(&self.output);
        if [
            "INSUFFICIENT_STORAGE",
            "No space left",
            "not enough space",
            "not enough free space",
            "not enough available space",
        ]
        .iter()
        .any(|needle| msg.contains(needle))
        {
            Failure::Space
        } else if ["INCONSISTENT_CERTIFICATES", "signatures do not match"]
            .iter()
            .any(|needle| msg.contains(needle))
        {
            Failure::Signature
        } else if msg.contains("INSTALL_FAILED_UPDATE_INCOMPATIBLE") {
            Failure::Conflict
        } else if msg.contains("INSTALL_FAILED_VERSION_DOWNGRADE") {
            Failure::Downgrade
        } else if self.timeout || matches!(self.code, Some(124 | 137 | 143)) {
            Failure::Interrupted
        } else if msg.contains("INSTALL_FAILED_") || msg.contains("INSTALL_PARSE_FAILED_") {
            Failure::Rejected
        } else if msg.lines().any(|line| line.trim() == "Success") || self.code == Some(0) {
            Failure::Unverified
        } else {
            Failure::Unavailable
        }
    }
}

fn install(
    legacy: bool,
    mut submit: impl FnMut(Mode) -> Result<Attempt, Failure>,
    mut matches: impl FnMut(Mode, bool) -> bool,
) -> Result<(), Failure> {
    let mut mode = if legacy { Mode::Legacy } else { Mode::Stream };
    loop {
        let response = submit(mode)?;
        let failure = response.failure();
        // A lost Binder reply is recoverable if PM already committed the
        // exact APK. Never start another install while the first may commit.
        if matches(mode, false) {
            return Ok(());
        }
        if matches!(failure, Failure::Unverified | Failure::Interrupted) {
            return if matches(mode, true) {
                Ok(())
            } else {
                Err(failure)
            };
        }
        if failure != Failure::Unavailable || mode != Mode::Stream {
            return Err(failure);
        }
        mode = Mode::Path;
    }
}

struct Candidate<'a> {
    file: &'a str,
    bytes: u64,
    sha: &'a str,
}

const MAX_APK: u64 = 64 * 1024 * 1024;

pub(super) fn available(manifest: &Value, version: &str) -> bool {
    candidate(manifest, version).is_some()
}

fn candidate<'a>(manifest: &'a Value, version: &str) -> Option<Candidate<'a>> {
    let target = manifest["version"]
        .as_str()?
        .trim()
        .trim_start_matches(['v', 'V']);
    if target.is_empty() || target != version {
        return None;
    }
    let item = &manifest["files"]["launcher"];
    let file = match item.get("fileName") {
        Some(name) => name.as_str()?,
        None => "OpenStationLauncher.apk",
    };
    let bytes = item["size"].as_u64()?;
    let sha = item["sha256"].as_str()?;
    if !(256..=MAX_APK).contains(&bytes)
        || sha.len() != 64
        || !sha.bytes().all(|c| c.is_ascii_hexdigit())
        || file.len() > 96
        || !file.ends_with(".apk")
        || file.contains("..")
        || !file
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))
    {
        return None;
    }
    Some(Candidate { file, bytes, sha })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn reply(code: i32, msg: &str) -> Result<Attempt, Failure> {
        Ok(Attempt {
            code: Some(code),
            timeout: false,
            output: msg.as_bytes().to_vec(),
        })
    }

    #[test]
    fn only_a_matching_staged_manifest_can_name_the_launcher() {
        let sha = "47".repeat(32);
        let mut m = json!({"version":"v2.0.51","files":{"launcher":{"size":400,"sha256":sha}}});
        let c = candidate(&m, "2.0.51").unwrap();
        assert_eq!(
            (c.file, c.bytes, c.sha),
            ("OpenStationLauncher.apk", 400, sha.as_str())
        );
        assert!(candidate(&m, "2.0.49").is_none());
        for name in [
            "../other.apk",
            "/tmp/x.apk",
            "file.apk\n",
            "a..b.apk",
            "openstationd",
            "a/b.apk",
            "x.apk;",
        ] {
            m["files"]["launcher"]["fileName"] = json!(name);
            assert!(candidate(&m, "2.0.51").is_none());
        }
        m["files"]["launcher"]["fileName"] = json!("OpenStationOne.apk");
        for size in [0, 255, MAX_APK + 1] {
            m["files"]["launcher"]["size"] = json!(size);
            assert!(candidate(&m, "2.0.51").is_none());
        }
        m["files"]["launcher"]["size"] = json!(600);
        m["files"]["launcher"]["sha256"] = json!("x".repeat(64));
        assert!(candidate(&m, "2.0.51").is_none());
    }

    #[test]
    fn timeout_or_unconfirmed_success_never_resubmits() {
        for (code, msg, why) in [
            (124, "", Failure::Interrupted),
            (0, "Success\n", Failure::Unverified),
        ] {
            let mut attempts = 0;
            let mut checks = 0;
            let result = install(
                false,
                |mode| {
                    attempts += 1;
                    assert_eq!(mode, Mode::Stream);
                    reply(code, msg)
                },
                |_, late| {
                    checks += 1;
                    assert_eq!(late, checks == 2);
                    false
                },
            );
            assert_eq!(result, Err(why));
            assert_eq!((attempts, checks), (1, 2));
            assert!(install(false, |_| reply(code, msg), |_, late| late).is_ok());
        }
        let mut count = 0;
        assert!(
            install(
                false,
                |_| {
                    count += 1;
                    Ok(Attempt {
                        code: None,
                        timeout: true,
                        output: vec![],
                    })
                },
                |_, _| true
            )
            .is_ok()
        );
        assert_eq!(count, 1);
    }

    #[test]
    fn legacy_copy_never_switches_modes_and_stream_has_one_fallback() {
        let mut seen = vec![];
        assert!(
            install(
                false,
                |mode| {
                    seen.push(mode);
                    reply(1, "unknown flag")
                },
                |mode, _| mode == Mode::Path
            )
            .is_ok()
        );
        assert_eq!(seen, [Mode::Stream, Mode::Path]);
        assert_eq!(
            install(
                true,
                |mode| {
                    assert_eq!(mode, Mode::Legacy);
                    reply(1, "fail")
                },
                |_, _| false
            ),
            Err(Failure::Unavailable)
        );
    }

    #[test]
    fn rejection_is_not_retried_and_only_public_messages_escape() {
        for (msg, why) in [
            ("INSTALL_FAILED_INSUFFICIENT_STORAGE", Failure::Space),
            ("not enough free space", Failure::Space),
            ("INSTALL_FAILED_UPDATE_INCOMPATIBLE", Failure::Conflict),
            ("INCONSISTENT_CERTIFICATES", Failure::Signature),
            ("INSTALL_FAILED_VERSION_DOWNGRADE", Failure::Downgrade),
            ("INSTALL_PARSE_FAILED_BAD_MANIFEST", Failure::Rejected),
        ] {
            let result = install(
                false,
                |mode| {
                    assert_eq!(mode, Mode::Stream);
                    reply(1, &format!("private {msg}"))
                },
                |_, _| false,
            );
            assert_eq!(result, Err(why));
            assert!(!why.message().to_str().unwrap().contains("private"));
        }
        for f in [Failure::Stage, Failure::File] {
            assert!(!f.message().is_empty());
        }
        assert_eq!(
            install(false, |_| Err(Failure::File), |_, _| panic!()),
            Err(Failure::File)
        );
    }
}
