use super::directory::{Cache, Directory, Match, Scope};
use super::inventory::{Projection, decode};
use super::voice::{Error, Target, select};
use serde_json::{Value, json};
use std::cell::Cell;
use std::time::{Duration, Instant};

fn reply() -> Value {
    json!({
        "status":"ok","rooms":[{"id":"a","name":"Детская"},{"id":"b","name":"Кухня"}],
        "devices":[
            {"id":"led.1","name":"Ночник","aliases":["Маячок","ночник","Ёжик"],"type":"devices.types.light","room":"a",
             "capabilities":[{"type":"devices.capabilities.on_off","state":{"instance":"on","value":false}},
                             {"type":"devices.capabilities.range","state":{"instance":"brightness","value":70}}],
             "properties":[{"type":"devices.properties.float","state":{"instance":"humidity","value":48}}]},
            {"id":"led.2","name":"Ночник","room":"b","aliases":["Свет у окна"]},
            {"id":"ac-1","name":"Кондиционер","room":"b",
             "capabilities":[{"type":"devices.capabilities.on_off","parameters":{}},
                {"type":"devices.capabilities.range","state":{"instance":"temperature","value":22.5},
                 "parameters":{"instance":"temperature","range":{"min":16,"max":32}}}]},
            {"id":"hidden","name":"Гирлянда","room":"a","aliases":["Секрет"]},
            {"id":"../x","name":"Повреждённое имя"}
        ],
        "scenarios":[{"id":"wake","name":"Утро"},{"id":"old","is_active":false}],
        "token":"sensitive","households":[{"id":"private"}]
    })
}

fn user() -> Scope<'static> {
    Scope::new(b"katya", "hidden\n").unwrap()
}

fn directory(scope: &Scope<'_>) -> Directory {
    decode(reply().to_string().as_bytes(), scope, Projection::Addresses)
        .unwrap()
        .1
}

fn target(scope: &Scope<'_>, cache: &Cache, q: Value) -> Result<Target, Error> {
    select(scope, cache, q.to_string().as_bytes(), || {
        panic!("unexpected catalogue request")
    })
}

#[test]
fn management_and_voice_share_addresses_but_never_states_or_denied_devices() {
    let raw = reply().to_string();
    let user = user();
    for manage in [false, true] {
        let output = if manage {
            Projection::Manage
        } else {
            Projection::Devices
        };
        let (v, d) = decode(raw.as_bytes(), &user, output).unwrap();
        let devices = v["devices"].as_array().unwrap();
        assert_eq!(devices.len(), if manage { 4 } else { 3 });
        let lamp = &devices[0];
        let ac = &devices[2];
        assert_eq!(lamp["room"], "Детская");
        assert_eq!(lamp["roomId"], "a");
        assert_eq!(lamp["hasOn"], true);
        assert_eq!(lamp["on"], false);
        assert_eq!(lamp["brightness"], 70);
        assert_eq!(lamp["properties"][0]["value"], 48);
        assert_eq!(ac["supportsOnOff"], true);
        assert_eq!(ac["hasOn"], false);
        assert_eq!(ac["tempMin"], 16.);
        assert_eq!(ac["tempMax"], 32.);
        assert_eq!(ac["targetTemp"], 22.5);
        assert_eq!(v["scenarios"], json!([{"id":"wake","name":"Утро"}]));
        if manage {
            assert_eq!(lamp["enabledForStation"], true);
            assert_eq!(devices[3]["enabledForStation"], false);
        } else {
            assert!(lamp.get("enabledForStation").is_none());
            assert!(!v.to_string().contains("hidden"));
        }
        for secret in ["Секрет", "Повреждённое", "sensitive", "private"] {
            assert!(!v.to_string().contains(secret));
        }
        let cache = Cache::new();
        cache.publish(1, &user, Some(d), Instant::now());
        for hidden in ["гирлянда", "секрет"] {
            assert_eq!(
                cache.lookup(&user, hidden, None, Instant::now()),
                Some(Match::Missing)
            );
        }
    }
}

#[test]
fn resolve_in_one_call_and_at_most_one_read_even_on_miss() {
    let cache = Cache::new();
    let user = user();
    let reads = Cell::new(0);
    let load = || {
        reads.set(reads.get() + 1);
        cache.publish(reads.get(), &user, Some(directory(&user)), Instant::now());
        true
    };
    let choose = |q: Value| select(&user, &cache, q.to_string().as_bytes(), load);
    let one = choose(json!({"device_name":"  ноЧНик ","room":"ДЕТСКАЯ","command":"on"})).unwrap();
    assert_eq!(one.id, "led.1");
    assert_eq!(one.action, 2);
    assert_eq!(reads.get(), 1);
    let duplicate = json!({"device_name":"Ночник","command":"off"});
    assert_eq!(choose(duplicate), Err(Error::Ambiguous));
    let other = choose(json!({"device_name":"свет  у окна","command":"off"})).unwrap();
    assert_eq!(other.id, "led.2");
    let dim = choose(json!({"device_name":"ежик","command":"brightness","value":48})).unwrap();
    assert_eq!(dim.id, "led.1");
    assert_eq!((dim.action, dim.value), (3, 48.));
    assert_eq!(reads.get(), 1);
    for (i, q) in [
        json!({"device_name":"свет","command":"on"}),
        json!({"device_name":"маячок","room":"Кухня","command":"off"}),
        json!({"device_name":"гирлянда","command":"on"}),
        json!({"device_name":"Секрет","command":"off"}),
    ]
    .into_iter()
    .enumerate()
    {
        assert_eq!(choose(q), Err(Error::NotFound));
        assert_eq!(reads.get(), i as u64 + 2);
    }
}

#[test]
fn direct_ids_are_compatible_and_bad_arguments_do_no_io() {
    let scope = user();
    let c = Cache::new();
    let route = |q| target(&scope, &c, q);
    assert_eq!(
        route(json!({"device_id":"ac-1","command":"temperature","value":22.5})).unwrap(),
        Target {
            id: "ac-1".into(),
            scenario: false,
            action: 4,
            value: 22.5
        }
    );
    assert!(route(json!({"scenario_id":"wake"})).unwrap().scenario);
    assert_eq!(
        route(json!({"device_id":"hidden","command":"on"})),
        Err(Error::Denied)
    );
    for q in [
        json!({"device_id":"ac-1","command":"on","device_name":"Кондиционер"}),
        json!({"device_id":"ac-1","command":"on","room":"Другая"}),
        json!({"device_id":"ac-1","scenario_id":"wake","command":"off"}),
        json!({"device_name":"Маячок","room":false,"command":"on"}),
        json!({"device_name":"Маячок","room":" ","command":"on"}),
        json!({"device_name":"Маячок","command":"brightness","value":97.5}),
        json!({"device_name":"Маячок","command":"toggle"}),
        json!({"device_name":"ночник\u{0000}спальня","command":"on"}),
        json!({"scenario_id":"../cmd"}),
        json!({"scenario_id":".."}),
        json!({}),
    ] {
        assert!(route(q).is_err());
    }
}

#[test]
fn stale_replies_and_account_switch_cannot_reuse_addresses() {
    let a = user();
    let b = Scope::new(b"misha", "hidden\n").unwrap();
    let c = Scope::new(b"katya", "hidden\nled.1\n").unwrap();
    let now = Instant::now();
    let cache = Cache::new();
    cache.publish(1, &a, Some(directory(&a)), now);
    assert!(cache.lookup(&a, "ежик", None, now).is_some());
    assert_eq!(cache.lookup(&b, "ежик", None, now), None);
    assert_eq!(cache.lookup(&c, "ежик", None, now), None);
    cache.publish(3, &c, Some(directory(&c)), now);
    cache.publish(2, &a, Some(directory(&a)), now);
    assert_eq!(cache.lookup(&a, "ежик", None, now), None);
    assert_eq!(cache.lookup(&c, "ежик", None, now), Some(Match::Missing));
    assert_eq!(
        cache.lookup(&c, "ночник", None, now + Duration::from_secs(60)),
        None
    );
    cache.publish(2, &a, Some(directory(&a)), now);
    assert_eq!(cache.lookup(&a, "ежик", None, now), None);
    cache.publish(4, &a, Some(directory(&a)), now);
    cache.publish(5, &a, None, now);
    let q = json!({"device_name":"Ночник","command":"on"}).to_string();
    assert_eq!(
        select(&a, &cache, q.as_bytes(), || false),
        Err(Error::Fetch)
    );
    assert_eq!(select(&a, &cache, q.as_bytes(), || true), Err(Error::Stale));
}

#[test]
fn malformed_and_incomplete_catalogues_must_not_select_a_device() {
    let u = user();
    for s in [
        "",
        "{}",
        r#"{"status":"error","devices":[]}"#,
        r#"{"devices":{}}"#,
    ] {
        assert!(decode(s.as_bytes(), &u, Projection::Devices).is_none());
    }
    let mut d = Directory::default();
    for i in 0..=4096 {
        d.add(
            &format!("{i}"),
            "",
            std::iter::once(if i == 0 { "лампа" } else { "датчик" }),
        );
    }
    let c = Cache::new();
    c.publish(1, &u, Some(d), Instant::now());
    assert_eq!(
        target(&u, &c, json!({"device_name":"лампа","command":"on"})),
        Err(Error::Stale)
    );
}

// Keep network, model latency and real user data out of this measurement.
// The counts and selected ID are invariants, the timings are informational.
#[test]
#[ignore = "explicit on-device timing, run in release with --nocapture"]
fn measure_home_routes() {
    fn measure(label: &str, n: usize, mut run: impl FnMut()) {
        let mut times = Vec::with_capacity(n);
        for _ in 0..n {
            let start = Instant::now();
            run();
            times.push(start.elapsed().as_nanos());
        }
        times.sort_unstable();
        let us = |p: usize| times[(n * p).div_ceil(100) - 1] as f64 / 1000.;
        println!(
            "home {label}: n={n} p50={:.2}us p95={:.2}us",
            us(50),
            us(95)
        );
    }

    let mut home = reply();
    let template = home["devices"][0].clone();
    let devices = home["devices"].as_array_mut().expect("test home");
    devices.clear();
    for i in 1..=64 {
        let mut light = template.clone();
        light["id"] = json!(format!("led.{i}"));
        light["name"] = json!(format!("Лампа {i}"));
        light["aliases"] = json!([format!("Ночник {i}")]);
        devices.push(light);
    }
    let raw = home.to_string();
    let by_name = r#"{"device_name":"Ночник 32","room":"Детская","command":"on"}"#;
    let by_id = r#"{"device_id":"led.32","command":"on"}"#;
    let cache = Cache::new();
    let reads = Cell::new(0);
    let run = |cache: &Cache, q: &str| {
        let scope = user();
        let out = select(&scope, cache, q.as_bytes(), || {
            reads.set(reads.get() + 1);
            let (response, dir) = decode(raw.as_bytes(), &scope, Projection::Addresses).unwrap();
            assert_eq!(response["ok"], true);
            cache.publish(reads.get(), &scope, Some(dir), Instant::now());
            true
        })
        .expect("resolved target");
        assert_eq!((out.id.as_str(), out.action), ("led.32", 2));
    };
    println!("home devices=64 bytes={}", raw.len());
    measure("cold-name", 40, || run(&Cache::new(), by_name));
    assert_eq!(reads.get(), 40);
    run(&cache, by_name);
    measure("warm-name", 1000, || run(&cache, by_name));
    measure("known-id", 1000, || run(&cache, by_id));
    assert_eq!(reads.get(), 41);
}
