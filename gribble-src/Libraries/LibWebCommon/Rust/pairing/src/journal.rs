// SPDX-License-Identifier: BSD-2-Clause
#![forbid(unsafe_code)]

use crate::{Result, wire};
use rusqlite::{Connection, OptionalExtension, TransactionBehavior, params};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

struct Grant {
    policy: i64,
    browser: bool,
    alarms: bool,
    revoked: bool,
}

fn grant(db: &Connection, binding: &str) -> Result<Grant> {
    db.query_row(
        "SELECT policy,browser,alarms,revoked FROM grants WHERE binding=?",
        [binding],
        |r| {
            Ok(Grant {
                policy: r.get(0)?,
                browser: r.get(1)?,
                alarms: r.get(2)?,
                revoked: r.get(3)?,
            })
        },
    )
    .optional()
    .map_err(|_| "failed")?
    .ok_or("denied")
}

fn command(db: &Connection, req: &Value, op: &str, binding: &str, grant: Grant, now: i64) -> Result<Value> {
    let c = &req["command"];
    if c["v"].as_u64() != Some(1) {
        return Err("unsupported");
    }
    if c.as_object().ok_or("failed")?.len() != 7
        || c["binding"] != binding
        || c["policy"].as_i64() != Some(grant.policy)
    {
        return Err("denied");
    }
    let id = wire::handle(&c["id"])?;
    let deadline = c["deadline"].as_i64().ok_or("failed")?;
    if deadline <= now {
        return Err("expired");
    }
    if deadline > now + 120000 {
        return Err("failed");
    }
    let method = c["method"].as_str().ok_or("failed")?;
    if !req["capabilities"]
        .as_array()
        .is_some_and(|methods| methods.iter().any(|m| m == method))
    {
        return Err("unsupported");
    }
    if !(if method.starts_with("alarms.") {
        grant.alarms
    } else {
        grant.browser
    }) {
        return Err("denied");
    }
    wire::validate_params(method, &c["params"])?;

    // Canonical field order is independent of the peer serializer. No input
    // text, page data, grant key material or result bodies go into the journal.
    let digest = Sha256::digest(c.to_string());
    let previous = db
        .query_row(
            "SELECT digest,state FROM journal WHERE binding=? AND id=?",
            params![binding, id],
            |r| Ok((r.get::<_, Option<Vec<u8>>>(0)?, r.get::<_, String>(1)?)),
        )
        .optional()
        .map_err(|_| "failed")?;
    let Some((recorded, state)) = previous else {
        if op != "begin" {
            return Err("denied");
        }
        db.execute(
            "INSERT INTO journal(binding,id,digest,state,deadline) VALUES(?,?,?,'running',?)",
            params![binding, id, &digest[..], deadline],
        )
        .map_err(|_| "failed")?;
        return Ok(json!({"ok":true,"state":"running"}));
    };
    if recorded.as_ref().is_some_and(|bytes| bytes.as_slice() != &digest[..]) {
        return Err("id_conflict");
    }
    if state == "cancelled" {
        return Err("cancelled");
    }
    if op == "begin" || state != "running" {
        // The relay must reconcile status. A new process cannot know whether
        // the prior effect completed or its response was delivered.
        return Ok(json!({"ok":false,"state":state,"error":"unknown_outcome"}));
    }
    if op == "check" {
        return Ok(json!({"ok":true,"state":"running"}));
    }
    let terminal = req["state"].as_str().ok_or("failed")?;
    if !matches!(terminal, "succeeded" | "failed" | "cancelled" | "unknown_outcome") {
        return Err("failed");
    }
    db.execute(
        "UPDATE journal SET state=? WHERE binding=? AND id=?",
        params![terminal, binding, id],
    )
    .map_err(|_| "failed")?;
    Ok(json!({"ok":true,"state":terminal}))
}

fn execute(db: &Connection, req: &Value, now: i64) -> Result<Value> {
    let binding = wire::handle(&req["binding"])?;
    let op = req["op"].as_str().ok_or("failed")?;
    if op == "enroll" {
        let inserted = db
            .execute(
                "INSERT OR IGNORE INTO grants(binding,policy,browser,alarms,revoked) VALUES(?,1,1,0,0)",
                [binding],
            )
            .map_err(|_| "failed")?;
        if inserted == 0 {
            return Err("denied");
        }
    }
    let g = grant(db, binding)?;
    if g.revoked && !matches!(op, "read" | "revoke") {
        return Err("denied");
    }
    match op {
        "read" | "enroll" => {}
        "revoke" => {
            db.execute(
                "UPDATE grants SET policy=policy+1,browser=0,alarms=0,revoked=1 WHERE binding=? AND revoked=0",
                [binding],
            )
            .map_err(|_| "failed")?;
        }
        "grants" => {
            let browser = req["browser"].as_bool().ok_or("failed")?;
            let alarms = req["alarms"].as_bool().ok_or("failed")?;
            if g.browser != browser || g.alarms != alarms || req["phoneChanged"] == true {
                db.execute(
                    "UPDATE grants SET policy=policy+1,browser=?,alarms=? WHERE binding=?",
                    params![browser, alarms, binding],
                )
                .map_err(|_| "failed")?;
            }
        }
        "cancel" => {
            let id = wire::handle(&req["id"])?;
            // A cancellation can arrive in the same pull as the first delivery.
            db.execute(
                "INSERT INTO journal(binding,id,state,deadline) VALUES(?,?,'cancelled',?)
                ON CONFLICT(binding,id) DO UPDATE SET state='cancelled' WHERE state='running'",
                params![binding, id, now + 120000],
            )
            .map_err(|_| "failed")?;
            return Ok(json!({"ok":true}));
        }
        "begin" | "check" | "finish" => return command(db, req, op, binding, g, now),
        _ => return Err("unsupported"),
    }
    let g = grant(db, binding)?;
    Ok(json!({"ok":true,"browser":g.browser,"alarms":g.alarms,"policy":g.policy,"revoked":g.revoked}))
}

pub fn call(path: &Path, bytes: &[u8]) -> Result<Value> {
    // The native envelope may contain an escaped 128 KiB wire response.
    let req = wire::parse(bytes, 3 * 131072)?;
    if req["op"] == "localTool" {
        wire::validate_params(req["method"].as_str().ok_or("failed")?, &req["params"])?;
        return Ok(json!({"ok":true}));
    }
    if req["op"] == "validate" {
        wire::parse(req["body"].as_str().ok_or("failed")?.as_bytes(), 131072)?;
        return Ok(json!({"ok":true}));
    }
    if !path.is_absolute() {
        return Err("failed");
    }
    let mut db = Connection::open(path).map_err(|_| "failed")?;
    db.execute_batch("PRAGMA synchronous=FULL; PRAGMA fullfsync=ON; PRAGMA trusted_schema=OFF;")
        .map_err(|_| "failed")?;
    let tx = db
        .transaction_with_behavior(TransactionBehavior::Immediate)
        .map_err(|_| "failed")?;
    tx.execute_batch("CREATE TABLE IF NOT EXISTS grants(
        binding TEXT PRIMARY KEY,policy INTEGER NOT NULL,browser INTEGER NOT NULL,alarms INTEGER NOT NULL,revoked INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS journal(binding TEXT NOT NULL,id TEXT NOT NULL,digest BLOB,state TEXT NOT NULL,deadline INTEGER NOT NULL,PRIMARY KEY(binding,id));
        CREATE INDEX IF NOT EXISTS expiry ON journal(deadline);").map_err(|_|"failed")?;
    // Read time after acquiring the writer lock, including when waking from sleep.
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_err(|_| "failed")?
        .as_millis() as i64;
    if req["op"] == "begin" || req["op"] == "cancel" {
        tx.execute("DELETE FROM journal WHERE deadline < ?", [now - 86400000])
            .map_err(|_| "failed")?;
    }
    let result = execute(&tx, &req, now)?;
    tx.commit().map_err(|_| "failed")?;
    Ok(result)
}
