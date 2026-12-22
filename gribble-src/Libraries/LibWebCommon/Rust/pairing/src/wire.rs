// SPDX-License-Identifier: BSD-2-Clause
#![forbid(unsafe_code)]

use crate::Result;
use serde::de::{Deserialize, Deserializer, Error, MapAccess, SeqAccess, Visitor};
use serde_json::{Map, Value};
use std::fmt;
use url::Url;

// Reject ambiguous input before a native JSON parser can silently keep the last
// value. serde_json's default depth guard remains enabled. Floats have no visitor.
struct Strict(Value);
impl<'de> Deserialize<'de> for Strict {
    fn deserialize<D: Deserializer<'de>>(d: D) -> std::result::Result<Self, D::Error> {
        d.deserialize_any(StrictVisitor)
    }
}

struct StrictVisitor;
impl<'de> Visitor<'de> for StrictVisitor {
    type Value = Strict;
    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("v1 JSON")
    }
    fn visit_unit<E: Error>(self) -> std::result::Result<Strict, E> {
        Ok(Strict(Value::Null))
    }
    fn visit_bool<E: Error>(self, v: bool) -> std::result::Result<Strict, E> {
        Ok(Strict(v.into()))
    }
    fn visit_i64<E: Error>(self, v: i64) -> std::result::Result<Strict, E> {
        Ok(Strict(v.into()))
    }
    fn visit_u64<E: Error>(self, v: u64) -> std::result::Result<Strict, E> {
        Ok(Strict(v.into()))
    }
    fn visit_str<E: Error>(self, v: &str) -> std::result::Result<Strict, E> {
        Ok(Strict(v.into()))
    }
    fn visit_seq<A: SeqAccess<'de>>(self, mut seq: A) -> std::result::Result<Strict, A::Error> {
        let mut values = Vec::new();
        while let Some(Strict(value)) = seq.next_element()? {
            values.push(value);
        }
        Ok(Strict(Value::Array(values)))
    }
    fn visit_map<A: MapAccess<'de>>(self, mut map: A) -> std::result::Result<Strict, A::Error> {
        let mut values = Map::new();
        while let Some((key, Strict(value))) = map.next_entry()? {
            if values.insert(key, value).is_some() {
                return Err(Error::custom("duplicate key"));
            }
        }
        Ok(Strict(Value::Object(values)))
    }
}

pub fn parse(bytes: &[u8], limit: usize) -> Result<Value> {
    if bytes.len() > limit {
        return Err("failed");
    }
    let Strict(v) = serde_json::from_slice(bytes).map_err(|_| "failed")?;
    if !v.is_object() {
        return Err("failed");
    }
    Ok(v)
}

pub fn handle(v: &Value) -> Result<&str> {
    v.as_str()
        .filter(|s| {
            (1..=256).contains(&s.len()) && s.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')
        })
        .ok_or("failed")
}

fn valid_url(raw: &str) -> bool {
    let Some((scheme, tail)) = raw.split_once("://") else {
        return false;
    };
    let authority = tail.split(['/', '?', '#']).next().unwrap_or_default();
    (scheme.eq_ignore_ascii_case("http") || scheme.eq_ignore_ascii_case("https"))
        && !authority.is_empty()
        && !authority.contains('@')
        && !raw.contains(|c: char| c.is_whitespace() || c.is_control() || c == '\\')
        && raw.chars().count() <= 8192
        && Url::parse(raw).is_ok_and(|url| {
            matches!(url.scheme(), "http" | "https")
                && url.has_host()
                && url.username().is_empty()
                && url.password().is_none()
        })
}

fn valid_time(s: &str) -> bool {
    matches!(
        s.as_bytes(),
        [b'0' | b'1', b'0'..=b'9', b':', b'0'..=b'5', b'0'..=b'9']
            | [b'2', b'0'..=b'3', b':', b'0'..=b'5', b'0'..=b'9']
    )
}

fn valid_days(days: &[Value]) -> bool {
    days.len() <= 7
        && days
            .iter()
            .enumerate()
            .all(|(i, day)| matches!(day.as_u64(), Some(1..=7)) && !days[..i].contains(day))
}

pub fn validate_params(method: &str, params: &Value) -> Result<()> {
    let keys: &[&str] = match method {
        "tabs.list" | "alarms.list" => &[],
        "tabs.create" => &["url"],
        "tabs.activate" | "tabs.close" => &["tab"],
        "page.navigate" => &["tab", "url"],
        "page.inspect" if params.get("cursor").is_some() => &["tab", "document", "cursor"],
        "page.inspect" => &["tab", "document"],
        "page.click" => &["tab", "document", "element"],
        "page.type" => &["tab", "document", "element", "text"],
        "page.scroll" => &["tab", "document", "x", "y"],
        "downloads.start" => &["tab", "document", "url"],
        "downloads.status" | "downloads.cancel" => &["download"],
        "files.list" if params.get("cursor").is_some() => &["folder", "cursor"],
        "files.list" => &["folder"],
        "files.read" => &["file", "offset"],
        "files.write" => &["folder", "name", "offset", "data", "final"],
        "settings.open" => &["panel"],
        "terminal.open" => &[],
        "alarms.get" => &["alarm"],
        "alarms.create" => &["label", "time", "days"],
        "alarms.update" => &["alarm", "revision", "label", "time", "days"],
        "alarms.enable" | "alarms.disable" | "alarms.delete" => &["alarm", "revision"],
        _ => return Err("unsupported"),
    };
    if params.as_object().ok_or("failed")?.len() != keys.len() || params.to_string().len() > 65536 {
        return Err("failed");
    }
    for &key in keys {
        let v = &params[key];
        let valid = match key {
            "url" => v.as_str().is_some_and(valid_url),
            "offset" => matches!(v.as_u64(), Some(0..=9007199254740991)),
            "final" => v.is_boolean(),
            "panel" => matches!(
                v.as_str(),
                Some("wifi" | "bluetooth" | "display" | "sound" | "battery" | "apps" | "accessibility")
            ),
            "name" => v.as_str().is_some_and(|s| {
                !s.trim().is_empty()
                    && !matches!(s, "." | "..")
                    && s.encode_utf16().count() <= 255
                    && !s.contains(['/', '\\'])
                    && !s.chars().any(char::is_control)
            }),
            "data" => v.as_str().is_some_and(|s| {
                let body = s.trim_end_matches('=');
                s.len() <= 32768
                    && s.len() % 4 == 0
                    && s.len() - body.len() <= 2
                    && body
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'+' | b'/'))
                    && (!s.is_empty() || params["final"] == true)
            }),
            "text" => v.as_str().is_some_and(|s| s.chars().count() <= 32768),
            "label" => v.as_str().is_some_and(|s| s.chars().count() <= 256),
            "time" => v.as_str().is_some_and(valid_time),
            "days" => v.as_array().is_some_and(|days| valid_days(days)),
            "x" | "y" => matches!(v.as_i64(), Some(-100000..=100000)),
            "revision" => matches!(v.as_u64(), Some(1..=9007199254740991)),
            _ => handle(v).is_ok(),
        };
        if !valid {
            return Err("failed");
        }
    }
    Ok(())
}
