use super::*;
fn state() -> Value {
    json!({"revision":"0111223344556677","enabled":true,"armed":["back"],
        "compiled":true,"error":null,"rules":rules::defaults()})
}
#[test]
fn readiness_from_an_old_graph_never_replaces_an_edit() {
    let v = state();
    let mut pending = v.clone();
    pending["compiled"] = Value::Bool(false);
    pending["armed"] = json!([]);
    let mut before = Book::read(&pending).unwrap();
    let after = Book::read(&v).unwrap();
    assert!(before.waiting());
    for attr in ["enabled", "rules", "revision", "error", "compiled"] {
        let mut other = v.clone();
        match attr {
            "revision" => other[attr] = json!("d234567890abcdef"),
            "rules" => other[attr][1]["phrase"] = json!("выбери песню"),
            "error" => other[attr] = json!("invalid"),
            _ => other[attr] = json!(false),
        }
        assert!(!before.adopt_ready(Book::read(&other).unwrap()), "{attr}");
        assert_eq!(before, Book::read(&pending).unwrap());
    }
    assert!(before.adopt_ready(after.clone()));
    assert_eq!(before, after);
    assert!(!before.waiting());
    assert!(!before.adopt_ready(after));
}

fn full_reply(data: &Value) -> Value {
    json!({"ok":true,"id":ID,"enabled":data["enabled"],"plugin":{
        "id":ID,"enabled":data["enabled"],"settings":{"rules":data["rules"]},"runtime":data}})
}
#[test]
fn edits_keep_stable_ids_and_are_verified_before_becoming_visible() {
    let v = state();
    let original = Book::read(&v).unwrap();
    let first = original.rules[0].clone();
    let mut fields = first.json();
    fields["phrase"] = Value::from("ПРОДОЛЖИ  ПЕСНЮ");
    fields["id"] = Value::from("attacker");
    let edit = original.edit(Some(&first.id), fields).unwrap();
    let (path, request) = edit.request(&original);
    assert_eq!(path, "/api/plugins/settings");
    assert_eq!(request["settings"]["baseRevision"], v["revision"]);
    assert_eq!(request["settings"]["rules"][0]["id"], first.id);
    assert_eq!(request["settings"]["rules"][0]["phrase"], "продолжи песню");
    assert_eq!(edit.confirm(&full_reply(&v)), Err(CONFLICT));
    let mut confirmed = v.clone();
    confirmed["revision"] = Value::from("12f67341b133c21f");
    confirmed["rules"] = request["settings"]["rules"].clone();
    let reply = full_reply(&confirmed);
    assert_eq!(Some(edit.confirm(&reply).unwrap()), Book::read(&confirmed));
    for path in ["id", "ok", "plugin"] {
        let mut bad = reply.clone();
        bad[path] = Value::Null;
        assert_eq!(edit.confirm(&bad), Err(UNCONFIRMED));
    }
    let mut bad = reply.clone();
    bad["plugin"]["settings"] = Value::Null;
    assert_eq!(edit.confirm(&bad), Err(CONFLICT));
}

#[test]
fn partial_or_incoherent_snapshots_never_allow_implicit_writes() {
    for field in ["rules", "revision", "enabled", "compiled", "armed"] {
        let mut v = state();
        v[field] = Value::Null;
        assert_eq!(Book::read(&v), None);
    }
    let mut v = state();
    let original = Book::read(&v).unwrap();
    assert_eq!(original.count(), original.rules.len());
    assert!(original.blocked(original.by_id("skip").unwrap()));
    assert!(!original.blocked(original.by_id("back").unwrap()));
    let enable = Change::Enable(false);
    assert_eq!(
        enable.request(&original),
        ("/api/plugins/toggle", json!({"id":ID,"enabled":false}))
    );
    assert_eq!(enable.confirm(&full_reply(&v)), Err(CONFLICT));
    v["enabled"] = Value::Bool(false);
    let muted = enable.confirm(&full_reply(&v)).unwrap();
    assert!(!muted.blocked(muted.by_id("skip").unwrap()));
    assert_eq!(muted.rules, original.rules);
}

#[test]
fn additions_keep_disabled_rules_and_show_the_other_side_of_a_conflict() {
    let mut v = state();
    let mut original = Book::read(&v).unwrap();
    let first = original.rules[0].clone();
    let mut fields = first.json();
    fields["phrase"] = Value::from("главный экран");
    let err = original.edit(Some(&first.id), fields.clone()).unwrap_err();
    assert!(err.contains("«главный экран»"));
    let disabled = original.toggle("home").unwrap();
    v["rules"] = disabled.request(&original).1["settings"]["rules"].clone();
    original = Book::read(&v).unwrap();
    assert_eq!(original.toggle("lost"), Err(CONFLICT.to_owned()));
    let change = original.edit(None, fields).unwrap();
    let Change::Replace(updated) = change else {
        panic!()
    };
    assert_eq!(updated.last().unwrap().id, "user_1");
    assert_eq!(&updated[..original.rules.len()], &original.rules);
    original.rules = updated;
    assert!(original.toggle("home").is_err());
    let Change::Replace(removed) = original.remove("user_1").unwrap() else {
        panic!()
    };
    assert_eq!(removed.len(), rules::defaults().as_array().unwrap().len());
    assert_eq!(original.remove("lost"), Err(CONFLICT.to_owned()));
}
#[test]
fn broken_settings_require_explicit_recovery_and_ids_do_not_wrap() {
    let mut v = state();
    v["rules"] = json!([]);
    v["revision"] = Value::from("");
    assert!(Book::read(&v).is_none());
    v["error"] = Value::from("broken");
    let mut book = Book::read(&v).unwrap();
    assert!(book.problem);
    assert_eq!(
        Change::restore().unwrap().request(&book).1["settings"]["rules"],
        rules::defaults()
    );
    let mut draft = rules::defaults()[0].clone();
    draft["enabled"] = Value::Bool(false);
    for _ in 0..LIMIT {
        let Change::Replace(r) = book.edit(None, draft.clone()).unwrap() else {
            panic!()
        };
        book.rules = r;
    }
    assert!(book.next_id().is_none());
    assert!(book.edit(None, draft).is_err());
    book.rules.remove(9);
    assert_eq!(book.next_id().unwrap(), "user_10");
    assert_eq!(
        [0, 1, 3, 11, 14, 21, 32, 40].map(noun),
        [
            "фраз",
            "фраза",
            "фразы",
            "фраз",
            "фраз",
            "фраза",
            "фразы",
            "фраз"
        ]
    );
}
