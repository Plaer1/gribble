//! Local fixture HTTP server for integration tests. std::net only — no live
//! network calls, no extra dev-dependencies.

// Each test binary compiles this module and uses a different subset.
#![allow(dead_code)]

use std::collections::{HashMap, VecDeque};
use std::io::{Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

#[derive(Debug, Clone)]
pub struct Recorded {
    pub method: String,
    /// Path without query string.
    pub path: String,
    /// Full request target (path + query).
    pub target: String,
    pub headers: Vec<(String, String)>,
    pub body: String,
}

#[derive(Debug, Clone)]
pub struct RouteResponse {
    pub status: u16,
    pub body: String,
    pub content_type: String,
    pub delay_ms: u64,
    pub extra_headers: Vec<(String, String)>,
}

impl RouteResponse {
    pub fn json(status: u16, body: &str) -> Self {
        Self {
            status,
            body: body.to_string(),
            content_type: "application/json".to_string(),
            delay_ms: 0,
            extra_headers: Vec::new(),
        }
    }

    pub fn text(status: u16, body: &str) -> Self {
        Self {
            status,
            body: body.to_string(),
            content_type: "text/plain".to_string(),
            delay_ms: 0,
            extra_headers: Vec::new(),
        }
    }

    pub fn with_delay(mut self, delay_ms: u64) -> Self {
        self.delay_ms = delay_ms;
        self
    }

    pub fn with_header(mut self, name: &str, value: &str) -> Self {
        self.extra_headers.push((name.to_string(), value.to_string()));
        self
    }
}

type RouteKey = (String, String);

pub struct FixtureServer {
    pub addr: SocketAddr,
    routes: Arc<Mutex<HashMap<RouteKey, VecDeque<RouteResponse>>>>,
    requests: Arc<Mutex<Vec<Recorded>>>,
    stop: Arc<AtomicBool>,
}

impl FixtureServer {
    pub fn start() -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind fixture listener");
        let addr = listener.local_addr().expect("fixture addr");
        listener.set_nonblocking(true).expect("fixture nonblocking listener");
        let routes: Arc<Mutex<HashMap<RouteKey, VecDeque<RouteResponse>>>> = Arc::new(Mutex::new(HashMap::new()));
        let requests: Arc<Mutex<Vec<Recorded>>> = Arc::new(Mutex::new(Vec::new()));
        let stop = Arc::new(AtomicBool::new(false));

        {
            let routes = routes.clone();
            let requests = requests.clone();
            let stop = stop.clone();
            thread::spawn(move || {
                while !stop.load(Ordering::Relaxed) {
                    match listener.accept() {
                        Ok((stream, _)) => {
                            let routes = routes.clone();
                            let requests = requests.clone();
                            thread::spawn(move || {
                                let _ = handle_conn(stream, routes, requests);
                            });
                        }
                        Err(ref e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                            thread::sleep(Duration::from_millis(5));
                        }
                        Err(_) => break,
                    }
                }
            });
        }

        Self {
            addr,
            routes,
            requests,
            stop,
        }
    }

    pub fn base_url(&self) -> String {
        format!("http://{}", self.addr)
    }

    /// Register/replace the single sticky response for (method, path).
    pub fn route(&self, method: &str, path: &str, response: RouteResponse) {
        let mut routes = self.routes.lock().unwrap();
        routes.insert((method.to_string(), path.to_string()), VecDeque::from([response]));
    }

    /// Register a sequence of responses consumed in order; the last one stays
    /// sticky once the earlier ones are consumed.
    pub fn route_seq(&self, method: &str, path: &str, responses: Vec<RouteResponse>) {
        let mut routes = self.routes.lock().unwrap();
        routes.insert((method.to_string(), path.to_string()), VecDeque::from(responses));
    }

    pub fn hit_count(&self, method: &str, path: &str) -> usize {
        self.requests
            .lock()
            .unwrap()
            .iter()
            .filter(|r| r.method == method && r.path == path)
            .count()
    }

    pub fn requests(&self) -> Vec<Recorded> {
        self.requests.lock().unwrap().clone()
    }
}

impl Drop for FixtureServer {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
    }
}

fn handle_conn(
    mut stream: TcpStream,
    routes: Arc<Mutex<HashMap<RouteKey, VecDeque<RouteResponse>>>>,
    requests: Arc<Mutex<Vec<Recorded>>>,
) -> std::io::Result<()> {
    stream.set_read_timeout(Some(Duration::from_secs(5)))?;
    stream.set_write_timeout(Some(Duration::from_secs(5)))?;
    let mut buf = Vec::new();
    let mut chunk = [0u8; 4096];
    let header_end = loop {
        if let Some(pos) = find_subslice(&buf, b"\r\n\r\n") {
            break pos;
        }
        let n = stream.read(&mut chunk)?;
        if n == 0 {
            return Ok(());
        }
        buf.extend_from_slice(&chunk[..n]);
    };
    let head = String::from_utf8_lossy(&buf[..header_end]).to_string();
    let mut lines = head.split("\r\n");
    let request_line = lines.next().unwrap_or_default();
    let mut parts = request_line.split_whitespace();
    let method = parts.next().unwrap_or_default().to_string();
    let target = parts.next().unwrap_or_default().to_string();
    let mut headers = Vec::new();
    let mut content_length = 0usize;
    for line in lines {
        if let Some((name, value)) = line.split_once(':') {
            let name = name.trim().to_string();
            if name.eq_ignore_ascii_case("content-length") {
                content_length = value.trim().parse().unwrap_or(0);
            }
            headers.push((name, value.trim().to_string()));
        }
    }
    let mut body = buf[header_end + 4..].to_vec();
    while body.len() < content_length {
        let n = stream.read(&mut chunk)?;
        if n == 0 {
            break;
        }
        body.extend_from_slice(&chunk[..n]);
    }
    let path = target.split('?').next().unwrap_or(target.as_str()).to_string();
    let body_str = String::from_utf8_lossy(&body).to_string();

    let recorded = Recorded {
        method: method.clone(),
        path: path.clone(),
        target: target.clone(),
        headers,
        body: body_str,
    };

    let response = {
        let mut routes = routes.lock().unwrap();
        requests.lock().unwrap().push(recorded);
        let key = (method.clone(), path.clone());
        match routes.get_mut(&key) {
            Some(queue) if queue.len() > 1 => queue.pop_front().unwrap(),
            Some(queue) => queue.front().cloned().unwrap(),
            None => RouteResponse::text(404, &format!("no fixture route for {method} {path}")),
        }
    };

    if response.delay_ms > 0 {
        thread::sleep(Duration::from_millis(response.delay_ms));
    }

    let mut out = format!(
        "HTTP/1.1 {} OK\r\nContent-Length: {}\r\nContent-Type: {}\r\nConnection: close\r\n",
        response.status,
        response.body.len(),
        response.content_type
    );
    for (name, value) in &response.extra_headers {
        out.push_str(&format!("{name}: {value}\r\n"));
    }
    out.push_str("\r\n");
    out.push_str(&response.body);
    stream.write_all(out.as_bytes())?;
    stream.flush()?;
    Ok(())
}

fn find_subslice(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || haystack.len() < needle.len() {
        return None;
    }
    (0..=haystack.len() - needle.len()).find(|&i| &haystack[i..i + needle.len()] == needle)
}
