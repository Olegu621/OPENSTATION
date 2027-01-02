use super::schema::*;
use serde_json::{Value, json};

const TOKEN: &str = "test-credential";
fn tool(name: &str) -> Value {
    json!({"name":name,"description":format!("Лампа {TOKEN}"),
    "inputSchema":{"type":"object","properties":{
        "area":{"type":"string","description":format!("{TOKEN} комната")},
        "name":{"$ref":"#/$defs/label"},
        "domain":{"type":"array","items":{"type":"string","enum":["light","switch"]}},
        "brightness":{"anyOf":[{"type":"null"},{"type":"integer"}]},
        "enabled":{"type":["boolean","null"]}},
        "required":["name"],"$defs":{"label":{"type":"string"}}
    }})
}

#[test]
fn maps_uppercase_types_without_losing_required_targets() {
    let t = tool("HassTurnOn");
    let schema = convert(&t["inputSchema"], TOKEN).unwrap();
    assert_eq!(schema["properties"]["domain"]["items"]["type"], "STRING");
    assert_eq!(schema["required"], json!(["name"]));
    assert!(accepts(
        &schema,
        &json!({"name":"Люстра","brightness":12,"domain":["light"],"enabled":true})
    ));
    for args in [
        json!({"area":"спальня"}),
        json!({"name":"Лампа","domain":["all"]}),
        json!({"name":"Лампа","brightness":1.1}),
        json!({"name":"Лампа","fake":true}),
        json!({"name":"Лампа","enabled":"true"}),
        json!({"name":[]}),
        Value::Null,
    ] {
        assert!(!accepts(&schema, &args));
    }
}

#[test]
fn stable_names_and_bounded_discovery_do_not_include_credentials() {
    let names = [
        "HassTurnOn",
        "Hass.turn.on",
        "Hass-turn-on",
        "Hass_turn_on",
        "Чайник",
        "Таймер",
        TOKEN,
    ];
    let mut list: Vec<_> = names.into_iter().map(tool).collect();
    list.push(tool(&"a".repeat(155)));
    list.push(tool("Чайник"));
    let first = Catalog::from_rows(list.clone(), TOKEN, 1, "ha_mcp_");
    let other_login = Catalog::from_rows(list.clone(), TOKEN, 2, "ha_mcp_");
    assert!(
        other_login
            .0
            .keys()
            .all(|alias| !first.0.contains_key(alias))
    );
    list.reverse();
    let second = Catalog::from_rows(list, TOKEN, 1, "ha_mcp_");
    assert_eq!(first.0.len(), 7);
    assert_eq!(first.0, second.0);
    for (name, (_, entry)) in first.0 {
        assert!(name.starts_with("ha_mcp_") && name.len() <= 64);
        assert!(name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_'));
        assert!(!entry.to_string().contains(TOKEN));
    }
}

#[test]
fn skip_a_broken_tool_without_damaging_its_neighbors() {
    let bad = json!({"name":"cycle","inputSchema":{"type":"object","properties":{
        "lamp":{"$ref":"#/$defs/C"}},"$defs":{"C":{"$ref":"#/$defs/C"}}}});
    let mut many = json!({"name":"bomb","inputSchema":{"type":"object","properties":{},
        "$defs":{"leaf":{"type":"string","enum":["x".repeat(2048)]}}}});
    for i in 0..50 {
        many["inputSchema"]["properties"][format!("p{i}")] = json!({"$ref":"#/$defs/leaf"});
    }
    let hidden = json!({"name":"hidden","inputSchema":{"type":"object","properties":{
        TOKEN:{"type":"integer"}}}});
    let unknown = json!({"name":"mismatch","inputSchema":{"type":"object","required":["target"]}});
    let catalog = Catalog::from_rows(
        vec![bad, many, hidden, unknown, tool("Allowed")],
        TOKEN,
        1,
        "ha_mcp_",
    );
    assert_eq!(catalog.0.len(), 1);
    assert_eq!(catalog.0.values().next().unwrap().0, "Allowed");
}
