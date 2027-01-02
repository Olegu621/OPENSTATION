use super::{
    template::{Mode, Values, render},
    *,
};
use std::net::UdpSocket;

#[derive(Default)]
struct Fixture {
    reads: Vec<(bool, String)>,
    mac: bool,
    long: String,
}
impl Values for Fixture {
    fn lookup(&mut self, arg: bool, key: &str) -> Option<&str> {
        self.reads.push((arg, key.into()));
        match (arg, key) {
            (true, "mac") if self.mac => Some("11:22:33:44:55:66"),
            (false, "mac") => Some("12:34:56:78:9a:bc"),
            (true, "q") => Some("A b&+?/#~_-.Х"),
            (true, "x") => Some("{{settings.token}}"),
            (true, "text") => Some("привет\t\"мир\"\n\0"),
            (true, "empty") => Some(""),
            (true, "long") => Some(&self.long),
            (false, "base") => Some("https://example.test/a\r\n\u{7f}\t"),
            (false, "token") => Some("not-requested"),
            _ => None,
        }
    }
}

#[test]
fn fallback_is_lazy_and_only_manifest_text_is_executable() {
    let mut values = Fixture::default();
    let mac = "{{args.mac|{{settings.mac}}}}";
    assert_eq!(
        render(mac, &mut values, Mode::Plain).unwrap(),
        "12:34:56:78:9a:bc"
    );
    assert_eq!(values.reads, [(true, "mac".into()), (false, "mac".into())]);
    values.reads.clear();
    values.mac = true;
    assert_eq!(
        render(mac, &mut values, Mode::Plain).unwrap(),
        "11:22:33:44:55:66"
    );
    assert_eq!(values.reads, [(true, "mac".into())]);
    assert_eq!(
        render("a {{ args.x }} b", &mut values, Mode::Plain).unwrap(),
        "a {{settings.token}} b"
    );
    assert!(!values.reads.iter().any(|(_, key)| key == "token"));
}

#[test]
fn component_encoding_removes_controls_from_settings_and_escapes_arguments() {
    let mut values = Fixture::default();
    assert_eq!(
        render(
            "{{settings.base}}?q={{args.q}}&m={{args.empty|foo bar}}",
            &mut values,
            Mode::Url
        )
        .unwrap(),
        "https://example.test/a?q=A+b%26%2B%3F%2F%23~_-.%D0%A5&m=foo+bar"
    );
    for input in [
        "{{args.q}}",
        "{{settings.missing|{{args.q}}}}",
        "{{args.a|{{args.q}}}}",
    ] {
        assert_eq!(
            render(input, &mut values, Mode::Url).unwrap(),
            "A+b%26%2B%3F%2F%23~_-.%D0%A5"
        );
    }
    assert_eq!(
        render("{{unknown| x|y }}", &mut values, Mode::Plain).unwrap(),
        " x|y"
    );
    assert_eq!(
        render("{{args.empty|}}\u{1f4bf}{{broken", &mut values, Mode::Plain).unwrap(),
        "\u{1f4bf}{{broken"
    );
}

#[test]
fn json_mode_round_trips_every_control_and_russian_letters() {
    let mut values = Fixture {
        long: (0..=127).map(char::from).collect(),
        ..Fixture::default()
    };
    let rendered = render(
        r#"{"text":"{{args.text}}","bytes":"{{args.long}}","other":"{{args.empty|✓}}"}"#,
        &mut values,
        Mode::Json,
    )
    .unwrap();
    let parsed: serde_json::Value = serde_json::from_str(&rendered).unwrap();
    assert_eq!(parsed["text"], "привет\t\"мир\"\n\0");
    assert_eq!(parsed["bytes"], values.long);
    assert_eq!(parsed["other"], "✓");
}

#[test]
fn template_is_bounded_and_unclosed_input_is_linear() {
    let mut values = Fixture {
        long: "!".repeat(template::LIMIT / 2),
        ..Fixture::default()
    };
    assert!(matches!(
        render("no variables", &mut values, Mode::Plain),
        Some(std::borrow::Cow::Borrowed(_))
    ));
    assert!(render("{{args.long}}{{args.long}}", &mut values, Mode::Plain).is_some());
    assert!(render("{{args.long}}{{args.long}}!", &mut values, Mode::Plain).is_none());
    assert!(render("{{args.long}}", &mut values, Mode::Url).is_none());
    let broken = "{".repeat(template::LIMIT);
    assert_eq!(render(&broken, &mut values, Mode::Plain).unwrap(), broken);
    let nested = "{{args.none|".repeat(12) + "ok" + &"}}".repeat(12);
    assert!(render(&nested, &mut values, Mode::Plain).is_none());
}

#[test]
fn recognize_voice_commands_in_both_cyrillic_utf8_ranges() {
    assert_eq!(phrase("  РОСТОВ,\t  Ёлка "), "ростов елка");
    assert_eq!(phrase("СМЕНИ\u{a0}ПЕРСОНАЖА!"), "смени персонажа");
    assert_eq!(
        phrase("АЗБУКА АаЯя, ёЁ. ёлка!?  A2-B +"),
        "азбука ааяя ее елка a2b"
    );
    assert_eq!(phrase(" ... \n "), "");
    assert_eq!(phrase("  谢谢,   мир!  "), "谢谢 мир");
}

#[test]
fn station_commands_and_flags_are_explicit() {
    fn flag(k: u32, s: &str, def: bool) -> bool {
        unsafe { abi::os_runner_flag(k, s.as_ptr(), s.len(), def) }
    }
    for cmd in [
        "music_control",
        "set_volume",
        "radio_control",
        "remote_control",
        "set_led_screen",
        "manage_timer",
    ] {
        assert!(flag(0, cmd, false));
    }
    for cmd in [
        "other",
        "shell_exec",
        "set_volume\0",
        " manage_timer",
        "SET_VOLUME",
    ] {
        assert!(!flag(0, cmd, true));
    }
    for yes in ["1", "yEs", " On ", "TRUE"] {
        assert!(flag(3, yes, false));
    }
    for no in ["FALSE", "0", "No", " OFF\n"] {
        assert!(!flag(3, no, true));
    }
    for def in [false, true] {
        assert_eq!(flag(3, "unknown", def), def);
    }
    assert!(unsafe { abi::os_runner_flag(2, std::ptr::null(), 1, false) });
}

#[test]
fn download_and_local_route_checks_use_the_authority_only() {
    for s in [
        "https://example.test/plugin.json?ref=2",
        "http://127.0.0.1:8000/plugin.json",
    ] {
        assert!(download(s));
    }
    for s in [
        "file:///tmp/manifest",
        "https://name@example.test/file",
        "http://example.test",
        "https://example.test/q#tag",
        "http://example.test:0/a",
        "http://example.test:65536/p",
        "http://example.test/\na",
        "https://example.test/\0",
        "https://example.test\\a/path",
    ] {
        assert!(!download(s), "{s}");
    }
    for s in [
        "https://example.test/ok?url=localhost",
        "https://api.example.test:8443/path",
        "https://[2606:4700:4700::1111]/",
        "http://8.8.8.8/",
    ] {
        assert!(!local(s), "{s}");
    }
    for s in [
        "https://localhost./",
        "http://localhost.localdomain/",
        "https://test.local/",
        "http://printer/",
        "https://10.2.3.4/",
        "http://[::1]/",
        "http://[::ffff:127.0.0.1]/",
        "http://[fe80::1]/",
        "http://[fd00::1]/",
        "http://192.168.3.10/",
        "http://127.1/",
        "no url",
    ] {
        assert!(local(s), "{s}");
    }
}

#[test]
fn wake_packet_has_three_equal_local_datagrams_and_no_external_target() {
    let socket = UdpSocket::bind(("127.0.0.1", 0)).unwrap();
    socket
        .set_read_timeout(Some(std::time::Duration::from_secs(2)))
        .unwrap();
    let port = socket.local_addr().unwrap().port();
    let raw = "10:20:30:ab:cd:EF";
    let host = "127.0.0.1";
    assert!(unsafe {
        abi::os_runner_wol(
            raw.as_ptr(),
            raw.len(),
            host.as_ptr(),
            host.len(),
            port.into(),
            std::ptr::null_mut(),
            None,
        )
    });
    for _ in 0..3 {
        let mut bytes = [0; 160];
        let (size, from) = socket.recv_from(&mut bytes).unwrap();
        assert_eq!(size, 102);
        assert!(from.ip().is_loopback());
        assert_eq!(bytes[..6], [0xff; 6]);
        for &chunk in bytes[6..size].as_chunks::<6>().0 {
            assert_eq!(chunk, [0x10, 0x20, 0x30, 0xab, 0xcd, 0xef]);
        }
    }
    socket.set_nonblocking(true).unwrap();
    assert_eq!(
        socket.recv(&mut [0; 16]).unwrap_err().kind(),
        std::io::ErrorKind::WouldBlock
    );
}

#[test]
fn reject_invalid_mac_and_ip_before_opening_a_socket() {
    for s in [
        "",
        "aa:bb:cc",
        "zz:aa:bb:cc:dd:ee",
        "102030abcdef8",
        "1020/30abcdef",
        "1020\x0030abcdef",
    ] {
        assert_eq!(wol::packet(s).unwrap_err(), wol::MAC_ERROR);
    }
    let expected = wol::packet("102030ABCDEF").unwrap();
    assert_eq!(expected, wol::packet("10-20-30-ab-cd-ef").unwrap());
    assert_eq!(expected, wol::packet("10 20 30 ab cd ef").unwrap());
    assert_eq!(
        wol::send("10 20 30 ab cd ef", "not-an-ip", 1).unwrap_err(),
        wol::IP_ERROR
    );
}

#[test]
fn plugin_digest_uses_the_same_hex_format_with_no_terminator() {
    let mut dst = [b'!'; 65];
    assert!(unsafe { abi::os_package_sha256(b"abc".as_ptr(), 3, dst.as_mut_ptr()) });
    assert_eq!(
        &dst[..64],
        b"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    );
    assert_eq!(dst[64], b'!');
    assert!(unsafe { abi::os_package_sha256(std::ptr::null(), 0, dst.as_mut_ptr()) });
    assert_eq!(
        &dst[..64],
        b"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
    );
    assert!(!unsafe { abi::os_package_sha256(std::ptr::null(), 3, dst.as_mut_ptr()) });
}

#[test]
fn abi_preserves_literal_nul_and_borrows_a_single_value_until_next_call() {
    use std::ffi::c_void;
    unsafe extern "C" fn write(p: *mut c_void, bytes: *const u8, len: usize) {
        let v = unsafe { &mut *p.cast::<Vec<u8>>() };
        v.extend_from_slice(unsafe { std::slice::from_raw_parts(bytes, len) });
    }
    unsafe extern "C" fn value(
        p: *mut c_void,
        arg: bool,
        key: *const u8,
        size: usize,
        len: *mut usize,
    ) -> *const u8 {
        let ctx = unsafe { &mut *p.cast::<Fixture>() };
        let Some(key) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(key, size) }).ok()
        else {
            return std::ptr::null();
        };
        let Some(found) = ctx.lookup(arg, key) else {
            return std::ptr::null();
        };
        unsafe { *len = found.len() };
        found.as_ptr()
    }
    let mut inputs = Fixture::default();
    let mut out: Vec<u8> = Vec::new();
    let s = "text\0{{args.mac|{{settings.mac}}}} {{args.x}}";
    assert!(unsafe {
        abi::os_runner_text(
            s.as_ptr(),
            s.len(),
            0,
            std::ptr::from_mut(&mut inputs).cast(),
            Some(value),
            std::ptr::from_mut(&mut out).cast(),
            Some(write),
        )
    });
    assert_eq!(out, b"text\0\x31\x32:34:56:78:9a:bc {{settings.token}}");
    assert_eq!(inputs.reads.len(), 3);
    assert!(!unsafe {
        abi::os_runner_text(
            std::ptr::null(),
            2,
            0,
            std::ptr::null_mut(),
            None,
            std::ptr::from_mut(&mut out).cast(),
            Some(write),
        )
    });
}

#[test]
fn profile_typical_templates_and_unnormalized_phrases() {
    // Loopback transports are measured separately. No network, disk or
    // mutable station settings. Timings are descriptive, never pass criteria.
    struct ValuesOnly;
    impl Values for ValuesOnly {
        fn lookup(&mut self, arg: bool, key: &str) -> Option<&str> {
            match (arg, key) {
                (true, "title") => Some("Тест 100% & день"),
                (false, "base") => Some("https://example.test/"),
                _ => None,
            }
        }
    }
    const N: u128 = 200;
    fn samples(label: &str, mut work: impl FnMut()) {
        let mut data = [0u128; 51];
        for value in &mut data {
            let begin = std::time::Instant::now();
            for _ in 0..N {
                work();
            }
            *value = begin.elapsed().as_nanos() / N;
        }
        data.sort_unstable();
        println!(
            "{label} 51 x {N}: batch mean p50={}ns p95={}ns",
            data[25], data[48]
        );
    }
    use std::hint::black_box;
    samples("template", || {
        let v = render(
            black_box("{{settings.base}}search?q={{args.title}}&page={{args.page|1}}"),
            &mut ValuesOnly,
            Mode::Url,
        )
        .unwrap();
        assert!(v.ends_with("&page=1") && v.contains("%25+%26"));
        drop(black_box(v));
    });
    samples("phrase", || {
        let v = phrase(black_box("  СМЕНИ   Персонажа! "));
        assert_eq!(v, "смени персонажа");
        drop(black_box(v));
    });
}
