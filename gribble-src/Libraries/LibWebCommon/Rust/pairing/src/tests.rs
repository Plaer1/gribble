// SPDX-License-Identifier: BSD-2-Clause
use super::*;
use serde_json::Value;
use std::time::{SystemTime, UNIX_EPOCH};
use tempfile::TempDir;

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_millis() as u64
}
fn journal(dir: &TempDir, req: &Value) -> Result<Value> {
    super::journal::call(&dir.path().join("test.sqlite"), req.to_string().as_bytes())
}
fn request() -> Value {
    json!({"op":"begin","binding":"b","capabilities":["tabs.create"],"command":{
        "v":1,"binding":"b","id":"id","policy":1,"deadline":now()+90000,
        "method":"tabs.create","params":{"url":"https://example.org/secret-query"}}})
}

#[test]
fn durable_reservation_precedes_effect() {
    let d = TempDir::new().unwrap();
    let mut req = request();
    assert_eq!(journal(&d, &req), Err("denied"));
    assert_eq!(
        journal(&d, &json!({"op":"enroll","binding":"b"})).unwrap(),
        json!({"ok":true,"policy":1,"browser":true,"alarms":false,"revoked":false})
    );
    let winners = std::thread::scope(|s| {
        let attempts: Vec<_> = (0..4).map(|_| s.spawn(|| journal(&d, &req).unwrap())).collect();
        attempts
            .into_iter()
            .map(|h| h.join().unwrap())
            .filter(|r| r["ok"] == true)
            .count()
    });
    assert_eq!(winners, 1);
    assert_eq!(journal(&d, &req).unwrap()["error"], "unknown_outcome");
    let mut changed = req.clone();
    changed["command"]["params"]["url"] = json!("https://example.org/other");
    assert_eq!(journal(&d, &changed), Err("id_conflict"));
    req["op"] = json!("check");
    journal(&d, &req).unwrap();
    req["op"] = json!("finish");
    req["state"] = json!("succeeded");
    journal(&d, &req).unwrap();
    let duplicate = journal(&d, &req).unwrap();
    assert_eq!(duplicate["ok"], false);
    assert_eq!(duplicate["state"], "succeeded");
    let bytes = std::fs::read(d.path().join("test.sqlite")).unwrap();
    assert!(!String::from_utf8_lossy(&bytes).contains("secret-query"));
}

#[test]
fn policy_changes_invalidate_all_prior_effects() {
    let d = TempDir::new().unwrap();
    let mut req = request();
    let enroll = json!({"op":"enroll","binding":"b"});
    journal(&d, &enroll).unwrap();
    journal(&d, &req).unwrap();
    let grants = json!({"op":"grants","binding":"b","browser":false,"alarms":false});
    assert_eq!(journal(&d, &grants).unwrap()["policy"], 2);
    assert_eq!(journal(&d, &grants).unwrap()["policy"], 2);
    req["op"] = json!("check");
    assert_eq!(journal(&d, &req), Err("denied"));
    let enabled = json!({"op":"grants","binding":"b","browser":true,"alarms":false});
    assert_eq!(journal(&d, &enabled).unwrap()["policy"], 3);
    req["op"] = json!("finish");
    req["state"] = json!("succeeded");
    assert_eq!(journal(&d, &req), Err("denied"));
    req["command"]["policy"] = json!(3);
    req["command"]["id"] = json!("new");
    req["op"] = json!("begin");
    journal(&d, &req).unwrap();
    journal(&d, &json!({"op":"revoke","binding":"b"})).unwrap();
    req["op"] = json!("finish");
    assert_eq!(journal(&d, &req), Err("denied"));
    assert_eq!(journal(&d, &enroll), Err("denied"));
    assert_eq!(journal(&d, &enabled), Err("denied"));
}

#[test]
fn scope_cancel_expiry() {
    let d = TempDir::new().unwrap();
    journal(&d, &json!({"op":"enroll","binding":"b"})).unwrap();
    let mut req = request();
    req["command"]["deadline"] = json!(now() - 1);
    assert_eq!(journal(&d, &req), Err("expired"));
    req["command"]["deadline"] = json!(now() + 150000);
    assert_eq!(journal(&d, &req), Err("failed"));
    req = request();
    req["command"]["binding"] = json!("other");
    assert_eq!(journal(&d, &req), Err("denied"));
    req = request();
    req["capabilities"] = json!([]);
    assert_eq!(journal(&d, &req), Err("unsupported"));
    req = request();
    req["capabilities"] = json!(["alarms.list"]);
    req["command"]["method"] = json!("alarms.list");
    req["command"]["params"] = json!({});
    assert_eq!(journal(&d, &req), Err("denied"));
    req = request();
    journal(&d, &req).unwrap();
    for id in ["id", "early"] {
        journal(&d, &json!({"op":"cancel","binding":"b","id":id})).unwrap();
        req["command"]["id"] = json!(id);
        for op in ["begin", "check", "finish"] {
            req["op"] = json!(op);
            assert_eq!(journal(&d, &req), Err("cancelled"));
        }
    }
}

#[test]
fn malformed_and_unsafe_targets() {
    for raw in [
        r#"{"a":{"b":1,"\u0062":2}}"#,
        r#"{"a":0.1}"#,
        r#"{"a":1e2}"#,
        "[]",
        "{}{}",
    ] {
        assert!(wire::parse(raw.as_bytes(), 131072).is_err());
    }
    for u in [
        "file:///local",
        "javascript:alert(1)",
        "about:settings",
        "https://a@b",
        "https://@host",
        "http:///example",
        "https:example.org/path://host",
        "https://host:66000",
        "https://h\\a",
    ] {
        assert!(wire::validate_params("tabs.create", &json!({"url":u})).is_err());
    }
    for (method, params) in [
        ("page.inspect", json!({"tab":"1","document":"2","cursor":null})),
        ("page.scroll", json!({"tab":"1","document":"2","x":0,"y":100001})),
        ("downloads.cancel", json!({"download":"../a"})),
        ("tabs.list", json!({"script":"alert(1)"})),
        ("alarms.create", json!({"label":"","time":"24:00","days":[]})),
        ("alarms.create", json!({"label":"","time":"09:35","days":[1,1]})),
        ("page.script", json!({})),
    ] {
        assert!(wire::validate_params(method, &params).is_err())
    }
    wire::validate_params(
        "alarms.update",
        &json!({"alarm":"a","revision":2,"label":"Wake","time":"23:59","days":[1,7]}),
    )
    .unwrap();
}

#[test]
fn delivery_schema_boundaries() {
    let target = json!({"tab":"a","document":"d","element":"e","text":""});
    let mut params = target.clone();
    let budget = 65536 - target.to_string().len();
    let mut text = "é".repeat(budget / 2);
    if budget % 2 == 1 {
        text.push('x');
    }
    params["text"] = json!(text);
    wire::validate_params("page.type", &params).unwrap();
    text.push('x');
    params["text"] = json!(text);
    assert!(wire::validate_params("page.type", &params).is_err());
    for (method, params) in [
        (
            "page.inspect",
            json!({"tab":"a","document":"b","cursor":"A_0-".repeat(64)}),
        ),
        ("page.scroll", json!({"tab":"a","document":"b","x":-100000,"y":100000})),
        (
            "downloads.start",
            json!({"tab":"a","document":"b","url":"HTTPS://example.org/path://host"}),
        ),
        ("alarms.delete", json!({"alarm":"a","revision":9007199254740991_u64})),
    ] {
        wire::validate_params(method, &params).unwrap();
    }
    for (method, params) in [
        (
            "page.inspect",
            json!({"tab":"a","document":"b","cursor":"a".repeat(257)}),
        ),
        ("alarms.delete", json!({"alarm":"a","revision":9007199254740992_u64})),
        ("alarms.get", json!({"alarm":"a\n"})),
    ] {
        assert!(wire::validate_params(method, &params).is_err());
    }
}

#[test]
fn phone_tools_are_scoped_and_revoke_outstanding_commands() {
    let d = TempDir::new().unwrap();
    journal(&d, &json!({"op":"enroll","binding":"b"})).unwrap();
    let mut req = request();
    req["capabilities"] = json!(["files.write"]);
    req["command"]["method"] = json!("files.write");
    req["command"]["params"] = json!({"folder":"root","name":"test","offset":0,"data":"aGk=","final":true});
    journal(&d, &req).unwrap();
    let policy = journal(
        &d,
        &json!({"op":"grants","binding":"b","browser":true,"alarms":false,"phoneChanged":true}),
    )
    .unwrap();
    assert_eq!(policy["policy"], 2);
    assert_eq!(journal(&d, &req), Err("denied"));
    let mut params = req["command"]["params"].clone();
    params["name"] = json!("../test");
    assert!(wire::validate_params("files.write", &params).is_err());
    assert!(wire::validate_params("files.read", &json!({"file":"id","offset":-1})).is_err());
    assert!(wire::validate_params("settings.open", &json!({"panel":"wifi"})).is_ok());
    assert!(wire::validate_params("terminal.open", &json!({"command":"test"})).is_err());
}
