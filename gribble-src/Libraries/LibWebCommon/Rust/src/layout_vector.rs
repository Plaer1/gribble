/*
 * Layout geometry IR adapted from node-projects/layout2vector (MIT).
 * Copyright (c) 2026 node projects
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: MIT AND BSD-2-Clause
 */

//! DOM/SVG layout IR and writers. Pure Rust; C++ only through `layout_vector_ffi`.

use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Point {
    pub x: f64,
    pub y: f64,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Quad {
    pub top_left: Point,
    pub top_right: Point,
    pub bottom_right: Point,
    pub bottom_left: Point,
}

impl Quad {
    pub fn from_rect(x: f64, y: f64, w: f64, h: f64) -> Self {
        Self {
            top_left: Point { x, y },
            top_right: Point { x: x + w, y },
            bottom_right: Point { x: x + w, y: y + h },
            bottom_left: Point { x, y: y + h },
        }
    }

    pub fn min_x(&self) -> f64 {
        self.top_left.x.min(self.top_right.x).min(self.bottom_right.x).min(self.bottom_left.x)
    }

    pub fn min_y(&self) -> f64 {
        self.top_left.y.min(self.top_right.y).min(self.bottom_right.y).min(self.bottom_left.y)
    }

    pub fn max_x(&self) -> f64 {
        self.top_left.x.max(self.top_right.x).max(self.bottom_right.x).max(self.bottom_left.x)
    }

    pub fn max_y(&self) -> f64 {
        self.top_left.y.max(self.top_right.y).max(self.bottom_right.y).max(self.bottom_left.y)
    }

    pub fn width(&self) -> f64 {
        self.max_x() - self.min_x()
    }

    pub fn height(&self) -> f64 {
        self.max_y() - self.min_y()
    }

    pub fn is_axis_aligned_rect(&self) -> bool {
        const EPS: f64 = 0.05;
        let same = |a: f64, b: f64| (a - b).abs() < EPS;
        same(self.top_left.x, self.bottom_left.x)
            && same(self.top_right.x, self.bottom_right.x)
            && same(self.top_left.y, self.top_right.y)
            && same(self.bottom_left.y, self.bottom_right.y)
    }
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Style {
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub fill: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub stroke: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub stroke_width: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub color: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub font_size: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub font_family: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub font_weight: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub font_style: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub border_radius: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub opacity: Option<f64>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum NodeKind {
    #[default]
    Polygon,
    Polyline,
    Text,
    Image,
}

#[derive(Clone, Debug, PartialEq, Default, Serialize, Deserialize)]
pub struct Node {
    #[serde(rename = "type")]
    pub kind: NodeKind,
    pub quad: Quad,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub polyline_points: Vec<Point>,
    #[serde(default)]
    pub polyline_closed: bool,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub text: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub data_url: String,
    #[serde(default)]
    pub width: i32,
    #[serde(default)]
    pub height: i32,
    #[serde(default)]
    pub style: Style,
    #[serde(default)]
    pub z_index: f64,
}

fn parse_number(text: &str) -> Option<f64> {
    text.trim().parse::<f64>().ok()
}

fn svg_attr<'a>(tag: &'a str, name: &str) -> Option<&'a str> {
    let needle = format!(" {}=\"", name);
    let start = tag.find(&needle)? + needle.len();
    let end = tag[start..].find('"')? + start;
    Some(&tag[start..end])
}

fn style_from_svg_tag(tag: &str) -> Style {
    let mut style = Style::default();
    if let Some(v) = svg_attr(tag, "fill") {
        style.fill = v.to_string();
        if style.color.is_empty() {
            style.color = v.to_string();
        }
    }
    if let Some(v) = svg_attr(tag, "stroke") {
        style.stroke = v.to_string();
    }
    if let Some(v) = svg_attr(tag, "stroke-width") {
        style.stroke_width = v.to_string();
    }
    if let Some(v) = svg_attr(tag, "opacity").and_then(parse_number) {
        style.opacity = Some(v);
    }
    if let Some(v) = svg_attr(tag, "font-size") {
        style.font_size = v.to_string();
    }
    if let Some(v) = svg_attr(tag, "font-family") {
        style.font_family = v.to_string();
    }
    if let Some(v) = svg_attr(tag, "font-weight") {
        style.font_weight = v.to_string();
    }
    if let Some(v) = svg_attr(tag, "font-style") {
        style.font_style = v.to_string();
    }
    style
}

fn append_path_points(d: &str, points: &mut Vec<Point>) {
    let bytes = d.as_bytes();
    let mut i = 0usize;
    let mut x = 0.0f64;
    let mut y = 0.0f64;
    let mut have_point = false;
    let read_number = |i: &mut usize| -> Option<f64> {
        while *i < bytes.len() && (bytes[*i].is_ascii_whitespace() || bytes[*i] == b',') {
            *i += 1;
        }
        let start = *i;
        if *i < bytes.len() && (bytes[*i] == b'-' || bytes[*i] == b'+') {
            *i += 1;
        }
        while *i < bytes.len()
            && (bytes[*i].is_ascii_digit() || bytes[*i] == b'.' || bytes[*i] == b'e' || bytes[*i] == b'E')
        {
            *i += 1;
        }
        if start == *i {
            return None;
        }
        parse_number(&d[start..*i])
    };
    while i < bytes.len() {
        while i < bytes.len() && (bytes[i].is_ascii_whitespace() || bytes[i] == b',') {
            i += 1;
        }
        if i >= bytes.len() {
            break;
        }
        let command = bytes[i] as char;
        i += 1;
        if command == 'Z' || command == 'z' {
            if have_point {
                if let Some(first) = points.first().copied() {
                    points.push(first);
                }
            }
            continue;
        }
        let rel = matches!(command, 'm' | 'l' | 't' | 'h' | 'v');
        if matches!(command, 'M' | 'm' | 'L' | 'l' | 'T' | 't') {
            let (Some(nx), Some(ny)) = (read_number(&mut i), read_number(&mut i)) else {
                break;
            };
            let (mut nx, mut ny) = (nx, ny);
            if rel {
                nx += x;
                ny += y;
            }
            x = nx;
            y = ny;
            points.push(Point { x, y });
            have_point = true;
            continue;
        }
        if command == 'H' || command == 'h' {
            let Some(nx) = read_number(&mut i) else { break };
            x = if rel { x + nx } else { nx };
            points.push(Point { x, y });
            have_point = true;
            continue;
        }
        if command == 'V' || command == 'v' {
            let Some(ny) = read_number(&mut i) else { break };
            y = if rel { y + ny } else { ny };
            points.push(Point { x, y });
            have_point = true;
            continue;
        }
        // Skip one pair for unsupported commands so we stay in sync.
        if read_number(&mut i).is_none() || read_number(&mut i).is_none() {
            break;
        }
    }
}

fn update_quad_bounds(quad: &mut Quad, points: &[Point]) {
    if points.is_empty() {
        return;
    }
    let mut min_x = f64::INFINITY;
    let mut min_y = f64::INFINITY;
    let mut max_x = f64::NEG_INFINITY;
    let mut max_y = f64::NEG_INFINITY;
    for p in points {
        min_x = min_x.min(p.x);
        min_y = min_y.min(p.y);
        max_x = max_x.max(p.x);
        max_y = max_y.max(p.y);
    }
    *quad = Quad::from_rect(min_x, min_y, max_x - min_x, max_y - min_y);
}

/// Parse a Gribble vector screenshot (or simple SVG) into paint-ordered IR nodes.
pub fn extract_from_svg(svg: &str) -> Vec<Node> {
    let mut nodes = Vec::new();
    let mut cursor = 0usize;
    while let Some(open) = svg[cursor..].find('<').map(|i| i + cursor) {
        let Some(rel_close) = svg[open..].find('>') else {
            break;
        };
        let close = open + rel_close;
        let tag = &svg[open..=close];
        cursor = close + 1;
        let name_end = tag[1..]
            .find(|c: char| c.is_whitespace() || c == '/' || c == '>')
            .map(|i| i + 1)
            .unwrap_or(tag.len().saturating_sub(1));
        let name = &tag[1..name_end.min(tag.len() - 1)];
        if name == "rect" {
            let x = svg_attr(tag, "x").and_then(parse_number).unwrap_or(0.0);
            let y = svg_attr(tag, "y").and_then(parse_number).unwrap_or(0.0);
            let w = svg_attr(tag, "width").and_then(parse_number).unwrap_or(0.0);
            let h = svg_attr(tag, "height").and_then(parse_number).unwrap_or(0.0);
            if w <= 0.0 || h <= 0.0 {
                continue;
            }
            let mut style = style_from_svg_tag(tag);
            if let Some(rx) = svg_attr(tag, "rx").and_then(parse_number) {
                if rx > 0.0 {
                    style.border_radius = format!("{}", rx);
                }
            }
            nodes.push(Node {
                kind: NodeKind::Polygon,
                quad: Quad::from_rect(x, y, w, h),
                style,
                ..Node::default()
            });
            continue;
        }
        if name == "path" || name == "polygon" || name == "polyline" {
            let mut points = Vec::new();
            if let Some(d) = svg_attr(tag, "d") {
                append_path_points(d, &mut points);
            } else if let Some(pts) = svg_attr(tag, "points") {
                for part in pts.split_whitespace() {
                    let mut it = part.split(',');
                    if let (Some(a), Some(b)) = (it.next(), it.next()) {
                        if let (Some(x), Some(y)) = (parse_number(a), parse_number(b)) {
                            points.push(Point { x, y });
                        }
                    }
                }
            }
            if points.len() < 2 {
                continue;
            }
            let kind = if name == "path" || name == "polyline" {
                NodeKind::Polyline
            } else {
                NodeKind::Polygon
            };
            let mut quad = Quad::default();
            update_quad_bounds(&mut quad, &points);
            nodes.push(Node {
                kind,
                quad,
                polyline_points: points,
                polyline_closed: name != "polyline",
                style: style_from_svg_tag(tag),
                ..Node::default()
            });
            continue;
        }
        if name == "text" || name == "tspan" {
            let text_start = close + 1;
            let Some(rel) = svg[text_start..].find("</") else {
                continue;
            };
            let text_end = text_start + rel;
            let text = svg[text_start..text_end].trim();
            cursor = text_end;
            if text.is_empty() {
                continue;
            }
            let x = svg_attr(tag, "x").and_then(parse_number).unwrap_or(0.0);
            let y = svg_attr(tag, "y").and_then(parse_number).unwrap_or(0.0);
            let font_size = svg_attr(tag, "font-size").and_then(parse_number).unwrap_or(16.0);
            let w = (text.chars().count() as f64) * font_size * 0.55;
            nodes.push(Node {
                kind: NodeKind::Text,
                quad: Quad::from_rect(x, y - font_size, w.max(8.0), font_size * 1.25),
                text: text.to_string(),
                style: style_from_svg_tag(tag),
                ..Node::default()
            });
            continue;
        }
        if name == "image" {
            let href = svg_attr(tag, "href")
                .or_else(|| svg_attr(tag, "xlink:href"))
                .unwrap_or("");
            if href.is_empty() {
                continue;
            }
            let x = svg_attr(tag, "x").and_then(parse_number).unwrap_or(0.0);
            let y = svg_attr(tag, "y").and_then(parse_number).unwrap_or(0.0);
            let w = svg_attr(tag, "width").and_then(parse_number).unwrap_or(0.0);
            let h = svg_attr(tag, "height").and_then(parse_number).unwrap_or(0.0);
            nodes.push(Node {
                kind: NodeKind::Image,
                quad: Quad::from_rect(x, y, w, h),
                data_url: href.to_string(),
                width: w as i32,
                height: h as i32,
                style: style_from_svg_tag(tag),
                ..Node::default()
            });
        }
    }
    nodes
}

fn escape_html(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for ch in text.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            _ => out.push(ch),
        }
    }
    out
}

/// Standalone HTML with absolutely positioned boxes (layout2vector HTMLWriter model).
pub fn render_html(nodes: &[Node], width: i32, height: i32, title: &str) -> String {
    let mut html = String::new();
    html.push_str("<!doctype html>\n<meta charset=\"utf-8\">\n<title>");
    html.push_str(&escape_html(title));
    html.push_str("</title>\n<style>\nhtml,body{margin:0;padding:0;background:#fff}\n");
    html.push_str("#stage{position:relative;overflow:hidden;margin:0 auto;background:#fff}\n");
    html.push_str(".box{position:absolute;box-sizing:border-box}\n");
    html.push_str(".txt{position:absolute;white-space:pre;transform-origin:0 0}\n");
    html.push_str("img.vec{position:absolute;display:block}\n");
    html.push_str("svg.poly{position:absolute;overflow:visible}\n</style>\n");
    html.push_str(&format!(
        "<div id=\"stage\" style=\"width:{}px;height:{}px\">\n",
        width, height
    ));
    for node in nodes {
        let x = node.quad.min_x();
        let y = node.quad.min_y();
        let w = node.quad.width();
        let h = node.quad.height();
        match node.kind {
            NodeKind::Polygon => {
                if node.polyline_points.is_empty() && node.quad.is_axis_aligned_rect() {
                    html.push_str(&format!(
                        "<div class=\"box\" style=\"left:{}px;top:{}px;width:{}px;height:{}px;",
                        x,
                        y,
                        w.max(0.0),
                        h.max(0.0)
                    ));
                    if !node.style.fill.is_empty() {
                        html.push_str(&format!("background:{};", node.style.fill));
                    }
                    if !node.style.border_radius.is_empty() {
                        html.push_str(&format!("border-radius:{}px;", node.style.border_radius));
                    }
                    if !node.style.stroke.is_empty() && !node.style.stroke_width.is_empty() {
                        html.push_str(&format!(
                            "border:{}px solid {};",
                            node.style.stroke_width, node.style.stroke
                        ));
                    }
                    if let Some(opacity) = node.style.opacity {
                        html.push_str(&format!("opacity:{};", opacity));
                    }
                    html.push_str("\"></div>\n");
                } else {
                    let points = if node.polyline_points.is_empty() {
                        vec![
                            node.quad.top_left,
                            node.quad.top_right,
                            node.quad.bottom_right,
                            node.quad.bottom_left,
                        ]
                    } else {
                        node.polyline_points.clone()
                    };
                    html.push_str(&format!(
                        "<svg class=\"poly\" style=\"left:{}px;top:{}px;width:{}px;height:{}px\" viewBox=\"{} {} {} {}\"><polygon points=\"",
                        x,
                        y,
                        w.max(1.0),
                        h.max(1.0),
                        x,
                        y,
                        w.max(1.0),
                        h.max(1.0)
                    ));
                    for (i, p) in points.iter().enumerate() {
                        if i > 0 {
                            html.push(' ');
                        }
                        html.push_str(&format!("{},{}", p.x, p.y));
                    }
                    html.push_str(&format!(
                        "\" fill=\"{}\" stroke=\"{}\" stroke-width=\"{}\" /></svg>\n",
                        if node.style.fill.is_empty() { "none" } else { &node.style.fill },
                        if node.style.stroke.is_empty() {
                            "none"
                        } else {
                            &node.style.stroke
                        },
                        if node.style.stroke_width.is_empty() {
                            "0"
                        } else {
                            &node.style.stroke_width
                        }
                    ));
                }
            }
            NodeKind::Polyline => {
                html.push_str(&format!(
                    "<svg class=\"poly\" style=\"left:{}px;top:{}px;width:{}px;height:{}px\" viewBox=\"{} {} {} {}\"><polyline points=\"",
                    x,
                    y,
                    w.max(1.0),
                    h.max(1.0),
                    x,
                    y,
                    w.max(1.0),
                    h.max(1.0)
                ));
                for (i, p) in node.polyline_points.iter().enumerate() {
                    if i > 0 {
                        html.push(' ');
                    }
                    html.push_str(&format!("{},{}", p.x, p.y));
                }
                html.push_str(&format!(
                    "\" fill=\"none\" stroke=\"{}\" stroke-width=\"{}\" /></svg>\n",
                    if node.style.stroke.is_empty() {
                        "#000"
                    } else {
                        &node.style.stroke
                    },
                    if node.style.stroke_width.is_empty() {
                        "1"
                    } else {
                        &node.style.stroke_width
                    }
                ));
            }
            NodeKind::Text => {
                html.push_str(&format!(
                    "<div class=\"txt\" style=\"left:{}px;top:{}px;",
                    x, y
                ));
                if !node.style.color.is_empty() {
                    html.push_str(&format!("color:{};", node.style.color));
                }
                if !node.style.font_size.is_empty() {
                    html.push_str(&format!("font-size:{};", node.style.font_size));
                }
                if !node.style.font_family.is_empty() {
                    html.push_str(&format!("font-family:{};", node.style.font_family));
                }
                if !node.style.font_weight.is_empty() {
                    html.push_str(&format!("font-weight:{};", node.style.font_weight));
                }
                if !node.style.font_style.is_empty() {
                    html.push_str(&format!("font-style:{};", node.style.font_style));
                }
                if let Some(opacity) = node.style.opacity {
                    html.push_str(&format!("opacity:{};", opacity));
                }
                html.push_str("\">");
                html.push_str(&escape_html(&node.text));
                html.push_str("</div>\n");
            }
            NodeKind::Image => {
                html.push_str(&format!(
                    "<img class=\"vec\" style=\"left:{}px;top:{}px;width:{}px;height:{}px\" src=\"",
                    x,
                    y,
                    w.max(0.0),
                    h.max(0.0)
                ));
                html.push_str(&escape_html(&node.data_url));
                html.push_str("\" alt=\"\">\n");
            }
        }
    }
    html.push_str("</div>\n");
    html
}

/// Compact JSON IR (layout2vector node kinds).
pub fn render_ir_json(nodes: &[Node]) -> String {
    serde_json::to_string(nodes).unwrap_or_else(|_| "[]".into())
}

fn base64_encode(data: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(data.len().div_ceil(3) * 4);
    for chunk in data.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = *chunk.get(1).unwrap_or(&0) as u32;
        let b2 = *chunk.get(2).unwrap_or(&0) as u32;
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[(n >> 18) as usize & 63] as char);
        out.push(TABLE[(n >> 12) as usize & 63] as char);
        if chunk.len() > 1 {
            out.push(TABLE[(n >> 6) as usize & 63] as char);
        } else {
            out.push('=');
        }
        if chunk.len() > 2 {
            out.push(TABLE[n as usize & 63] as char);
        } else {
            out.push('=');
        }
    }
    out
}

fn append_mhtml_part(out: &mut String, boundary: &str, headers: &str, data: &[u8]) {
    out.push_str(&format!(
        "--{}\r\n{}Content-Transfer-Encoding: base64\r\n\r\n",
        boundary, headers
    ));
    let encoded = base64_encode(data);
    for chunk in encoded.as_bytes().chunks(76) {
        out.push_str(core::str::from_utf8(chunk).unwrap_or(""));
        out.push_str("\r\n");
    }
}

/// Package the live DOM and the compositor's preview into one file.
pub fn encode_layout_mhtml(
    preview: &[u8],
    document_html: &str,
    selection: bool,
    width: i32,
    height: i32,
) -> String {
    let boundary = "----=_Gribble_LayoutCapture";
    let mut archive = String::new();
    archive.push_str(&format!(
        "MIME-Version: 1.0\r\nContent-Type: multipart/related; type=\"text/html\"; boundary=\"{}\"\r\n\r\n",
        boundary,
    ));

    if selection {
        let selection_html = format!(
            "<!doctype html><meta charset=\"utf-8\"><title>Gribble selection</title><body style=\"margin:0\">\
            <img style=\"display:block\" alt=\"Selected page content\" src=\"preview.png\" width=\"{width}\" height=\"{height}\">\
            <details><summary>Selected document content</summary><iframe sandbox title=\"Selected document content\" src=\"page.html\" style=\"display:block;width:100%;height:75vh;border:0\"></iframe></details>"
        );
        append_mhtml_part(
            &mut archive,
            boundary,
            "Content-Type: text/html; charset=utf-8\r\nContent-Location: https://gribble.capture/selection.html\r\n",
            selection_html.as_bytes(),
        );
    }

    // This policy also protects the saved page when extracted and opened as ordinary HTML.
    let inert_document = format!(
        "<!doctype html><meta charset=\"utf-8\"><meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; style-src 'unsafe-inline' data:; img-src data:; font-src data:; media-src data:; form-action 'none'; base-uri 'none'\">{document_html}"
    );
    append_mhtml_part(
        &mut archive,
        boundary,
        "Content-Type: text/html; charset=utf-8\r\nContent-Location: https://gribble.capture/page.html\r\n",
        inert_document.as_bytes(),
    );
    if selection {
        append_mhtml_part(
            &mut archive,
            boundary,
            "Content-Type: image/png\r\nContent-Location: https://gribble.capture/preview.png\r\n",
            preview,
        );
    } else {
        let svg_text = String::from_utf8_lossy(preview);
        let nodes = extract_from_svg(&svg_text);
        let layout_html = render_html(&nodes, width, height, "Gribble capture");
        let ir_json = render_ir_json(&nodes);
        append_mhtml_part(
            &mut archive,
            boundary,
            "Content-Type: text/html; charset=utf-8\r\nContent-Location: https://gribble.capture/layout.html\r\n",
            layout_html.as_bytes(),
        );
        append_mhtml_part(
            &mut archive,
            boundary,
            "Content-Type: image/svg+xml\r\nContent-Location: https://gribble.capture/preview.svg\r\n",
            preview,
        );
        append_mhtml_part(
            &mut archive,
            boundary,
            "Content-Type: application/json\r\nContent-Location: https://gribble.capture/layout.ir.json\r\n",
            ir_json.as_bytes(),
        );
    }
    let credits = concat!(
        "Gribble layout capture\r\n",
        "page.html       Scoped live DOM snapshot with embedded assets\r\n",
        "selection.html  Region preview and selected document content, when present\r\n",
        "layout.html     Vector layout reconstructed from the IR\r\n",
        "preview.png     Cropped compositor pixels for a region capture\r\n",
        "preview.svg     Vector paint of the full document\r\n",
        "layout.ir.json  layout2vector-style intermediate representation\r\n\r\n",
        include_str!("../../../LibWebView/LICENSE.layout2vector"),
    );
    append_mhtml_part(
        &mut archive,
        boundary,
        "Content-Type: text/plain; charset=utf-8\r\nContent-Location: https://gribble.capture/README.txt\r\n",
        credits.as_bytes(),
    );
    archive.push_str(&format!("--{}--\r\n", boundary));
    archive
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn extract_rect_and_text() {
        let svg = "<svg width=\"100\" height=\"40\"><rect x=\"1\" y=\"2\" width=\"10\" height=\"8\" fill=\"#f3eedb\"/><text x=\"3\" y=\"12\" fill=\"#000\" font-size=\"12\">Hi</text></svg>";
        let nodes = extract_from_svg(svg);
        assert_eq!(nodes.len(), 2);
        assert_eq!(nodes[0].kind, NodeKind::Polygon);
        assert_eq!(nodes[1].kind, NodeKind::Text);
        assert_eq!(nodes[1].text, "Hi");
    }

    #[test]
    fn html_writer_escapes_and_positions() {
        let nodes = vec![Node {
            kind: NodeKind::Text,
            quad: Quad::from_rect(4.0, 6.0, 20.0, 12.0),
            text: "<b>".into(),
            ..Node::default()
        }];
        let html = render_html(&nodes, 40, 30, "t");
        assert!(html.contains("&lt;b&gt;")); // escaped
        assert!(html.contains("left:4px"));
    }

    #[test]
    fn mhtml_is_single_related_document() {
        let svg = b"<svg><rect width=\"8\" height=\"8\"/></svg>";
        let document = "<main><p>dom</p><img src=\"data:image/png;base64,AA==\"></main>";
        let mhtml = encode_layout_mhtml(svg, document, false, 8, 8);
        assert!(mhtml.contains("multipart/related"));
        assert!(mhtml.contains("layout.ir.json"));
        assert!(mhtml.trim_end().ends_with("--"));
        assert!(mhtml.find("page.html").unwrap() < mhtml.find("layout.html").unwrap());

        let png = b"\x89PNG\r\n\x1a\n";
        let selection = encode_layout_mhtml(png, document, true, 8, 8);
        assert!(selection.find("selection.html").unwrap() < selection.find("page.html").unwrap());
        assert!(selection.contains("preview.png"));
        assert!(!selection.contains("preview.svg"));
        assert!(!selection.contains("layout.ir.json"));
        assert!(selection.contains(base64_encode(png).as_str()));
    }
}
