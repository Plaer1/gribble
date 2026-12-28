// SPDX-License-Identifier: GPL-3.0-only
//! Local, one-shot reader. Never open another profile for writing.
use gribble_import::{Import, Node, OpenTab, Source, TabKind, read_dia_export, read_file};
use serde_json::{Value, json};
use std::{
    env,
    io::{self, Write},
    path::Path,
};

fn folder(nodes: Vec<Node>, depth: usize) -> Vec<Value> {
    if depth >= 32 {
        return vec![];
    }
    nodes
        .into_iter()
        .map(|node| {
            json!({
                "title":node.title, "url":node.url, "children":folder(node.children, depth+1)
            })
        })
        .collect()
}

fn bookmarks(mut import: Import) -> Value {
    import.bar.extend(import.other);
    Value::Array(folder(import.bar, 0))
}

fn tabs(items: Vec<OpenTab>) -> Value {
    Value::Array(
        items
            .into_iter()
            .map(|tab| {
                json!({
                    "title":tab.custom_title.unwrap_or(tab.title),
                    "url":tab.url,
                    "pinned":tab.kind != TabKind::Regular,
                    "group":tab.folders.into_iter().map(|f| f.name).collect::<Vec<_>>().join(" / ")
                })
            })
            .collect(),
    )
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<_> = env::args_os().skip(1).collect();
    let mut data = json!({});
    let mut missing = vec![];
    match args.as_slice() {
        [op] if op == "--list" => {
            data["sources"] = json!(
                Source::ALL
                    .into_iter()
                    .filter(|s| s.is_available())
                    .map(Source::label)
                    .collect::<Vec<_>>()
            );
        }
        [op, file] if op == "--file" => {
            let path = Path::new(file);
            if path.extension().is_some_and(|ext| ext.eq_ignore_ascii_case("md")) {
                data["tabs"] = tabs(read_dia_export(path)?);
            } else {
                data["bookmarks"] = bookmarks(read_file(path)?);
            }
        }
        [op, name, fields @ ..] if op == "--read" && !fields.is_empty() => {
            let source = Source::ALL
                .into_iter()
                .find(|s| name == s.label())
                .ok_or("Unknown browser")?;
            for field in fields {
                let key = field.to_str().ok_or("Invalid field")?;
                let result = match key {
                    "bookmarks" => source.load().map(bookmarks),
                    "tabs" => source.load_tabs().map(tabs),
                    "history" => source.load_history().map(|entries| {
                        Value::Array(
                            entries
                                .into_iter()
                                .map(|v| json!({"url":v.url,"title":v.title,"time":v.last_visited/1_000_000}))
                                .collect(),
                        )
                    }),
                    _ => return Err("Unknown field".into()),
                };
                match result {
                    Ok(records) => data[key] = records,
                    Err(_) => missing.push(key),
                }
            }
        }
        _ => return Err("Use --list, --file PATH or --read BROWSER bookmarks tabs history".into()),
    }
    data["unavailable"] = json!(missing);
    let bytes = serde_json::to_vec(&data)?;
    if bytes.len() > 32 * 1024 * 1024 {
        return Err("Import exceeds 32 MiB. Try one category at a time.".into());
    }
    io::stdout().write_all(&bytes)?;
    Ok(())
}
