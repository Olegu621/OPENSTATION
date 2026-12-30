use super::{age, render, render_query};
use serde_json::json;

#[test]
fn metrics_count_installations_and_sessions_separately() {
    let active = json!({"id": "a".repeat(64), "state": "approved", "online": true, "active": 3});
    let page = render(&json!({
        "now": 86462, "accepted": 91, "rejected": 17, "online_ttl": 420,
        "stations": [
            active, active,
            {"id": "b".repeat(64), "state": "approved", "online": false},
            {"id": "c".repeat(64), "state": "pending", "online": true},
            {"id": "d".repeat(64), "state": "revoked", "online": true}
        ]
    }));
    assert_eq!(page.matches("<details ").count(), 4);
    assert!(page.contains(r#"style="--online:50%">2</strong>"#));
    assert!(page.contains("В сети</dt><dd>1"));
    assert!(page.contains("Не в сети</dt><dd>1"));
    assert!(page.contains("больше 7 мин"));
    assert!(page.contains("Клиентов</dt><dd>1"));
    assert!(page.contains("Сеансов</dt><dd>3"));
    assert!(page.contains("Принято</dt><dd>91"));
    assert!(page.contains("Отклонено</dt><dd>17"));
    assert!(page.contains("00:01:02 UTC"));
    assert!(page.find("cccccccccccc").unwrap() < page.find("aaaaaaaaaaaa").unwrap());
}

#[test]
fn automatic_keys_have_access_without_increasing_manual_confirmations() {
    let active = json!({
        "id": "a".repeat(64), "state": "automatic", "active": 3,
        "confirmed": false, "model": "midi", "connections": 10
    });
    let snapshot = json!({
        "csrf": "1".repeat(64),
        "auto_enroll": true,
        "stations": [
            active, active,
            {"id": "b".repeat(64), "state": "automatic", "online": false},
            {"id": "c".repeat(64), "state": "approved", "online": true, "active": 2},
            {"id": "d".repeat(64), "state": "revoked", "online": true, "confirmed": true},
            {"id": "e".repeat(64), "state": "revoked", "online": true, "confirmed": false},
            {"id": "f".repeat(64), "state": "pending", "online": true}
        ]
    });
    let page = render_query(&snapshot, "state=automatic").unwrap();
    assert!(page.contains("автоматически получают доступ только к Gemini"));
    assert!(render(&json!({"auto_enroll": false})).contains("после проверки ключа"));
    assert_eq!(page.matches(r#"<details class="automatic""#).count(), 2);
    assert_eq!(page.matches("<details ").count(), 2);
    assert!(page.contains(r#"style="--online:66%">3</strong>"#));
    assert!(page.contains("В сети</dt><dd>2"));
    assert!(page.contains("Не в сети</dt><dd>1"));
    assert!(page.contains("Клиентов</dt><dd>2"));
    assert!(page.contains("Сеансов</dt><dd>5"));
    assert!(page.contains("Уникальных ключей</dt><dd>6"));
    assert!(page.contains("Сверено вручную</dt><dd>2"));
    assert!(page.contains("Подтвердить ключ"));
    assert!(page.contains("Все 64 символа"));
    assert!(page.contains(r#"class="automatic" aria-current="true""#));
    assert!(page.contains(r#"href="/?state=automatic&amp;page=1""#));
    assert!(page.contains("Отозваны <span>2</span>"));
    assert!(page.contains("число прошивок"));
    assert!(page.contains("Модель и версию указывает клиент"));
    let revoked = render_query(&snapshot, "state=revoked").unwrap();
    assert_eq!(revoked.matches("<details ").count(), 2);
    assert!(!revoked.contains(r#"data-online="true""#));
    assert!(revoked.contains("Вернуть доступ"));
    assert!(revoked.contains("Ключ сверяли вручную <b>Да</b>"));
    assert!(revoked.contains("Ключ сверяли вручную <b>Нет</b>"));
}

#[test]
fn management_controls_match_access_state() {
    for (state, grant, revoke) in [
        ("automatic", true, true),
        ("pending", true, true),
        ("approved", false, true),
        ("revoked", true, false),
    ] {
        let page = render(&json!({
            "csrf": "c".repeat(64),
            "stations": [{"id": "a".repeat(64), "state": state}]
        }));
        let forms = usize::from(grant) + usize::from(revoke);
        assert_eq!(page.matches("<form ").count(), forms);
        assert_eq!(page.matches(r#"name="id" value="aaa"#).count(), forms);
        assert_eq!(page.matches(r#"name="csrf" value="ccc"#).count(), forms);
        assert_eq!(page.contains(r#"method="post" action="/approve""#), grant);
        assert_eq!(page.contains(r#"method="post" action="/revoke""#), revoke);
        assert_eq!(page.contains(r#"type="checkbox" required"#), grant);
    }
}

#[test]
fn snapshot_data_cannot_inject_markup_or_forge_controls() {
    let attack = r#"<script>'"&</script>"#;
    let page = render(&json!({
        "csrf": attack,
        "stations": [
            {"id": "a".repeat(64), "state": "pending", "model": attack, "version": attack},
            {"id": "а".repeat(32), "state": "pending"},
            {"id": "b".repeat(64), "state": attack}
        ]
    }));
    assert_eq!(page.matches("<details ").count(), 1);
    assert!(page.contains("&lt;script&gt;&#39;&quot;&amp;&lt;/script&gt;"));
    assert!(!page.contains("<script"));
    assert!(!page.contains("<form "));
    assert!(!render(&json!({})).contains("<details "));
    assert_eq!(age(100, 0), "—");
    assert_eq!(age(100, 101), "—");
    assert_eq!(age(100, 40), "1 мин назад");
}

#[test]
fn filtering_precedes_pagination_and_keeps_totals() {
    let rows: Vec<_> = (0..105)
        .map(|i| {
            json!({
                "id": format!("{i:064x}"),
                "state": if i < 4 { "pending" } else { "approved" },
                "last": i, "online": true
            })
        })
        .collect();
    let snapshot = json!({"stations": rows});
    let home = render(&snapshot);
    assert_eq!(home.matches("<details ").count(), 50);
    assert!(home.contains(r#"href="/?state=all&amp;page=2""#));
    let last = render_query(&snapshot, "state=approved&page=3").unwrap();
    assert_eq!(last.matches("<details ").count(), 1);
    assert!(last.contains(&format!("{:064x}", 4)));
    assert!(last.contains("В сети</dt><dd>101"));
    assert!(last.contains(r#"href="/?state=approved&amp;page=2""#));
    assert_eq!(
        last,
        render_query(&snapshot, "page=999&state=approved").unwrap()
    );
    let empty = render_query(&snapshot, "state=revoked").unwrap();
    assert!(!empty.contains("<details "));
    assert!(empty.contains("В этой группе нет станций"));
    for bad in [
        "page=0",
        "page=+1",
        "page=2&page=3",
        "state=pending&state=approved",
        "state=automatic&state=automatic",
        "state=<bad>",
        "next=evil",
        "page=",
    ] {
        assert!(render_query(&snapshot, bad).is_none());
    }
}
