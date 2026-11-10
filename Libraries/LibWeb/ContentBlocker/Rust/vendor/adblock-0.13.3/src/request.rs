//! Contains structures needed to describe network requests.

use thiserror::Error;

use crate::url_parser;
use crate::utils;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum RequestMethod {
    Connect,
    Delete,
    Get,
    Head,
    Options,
    Patch,
    Post,
    Put,
    Other,
}

impl std::str::FromStr for RequestMethod {
    type Err = ();

    fn from_str(raw_method: &str) -> Result<Self, Self::Err> {
        match raw_method.to_ascii_lowercase().as_str() {
            "" => Err(()),
            "connect" => Ok(RequestMethod::Connect),
            "delete" => Ok(RequestMethod::Delete),
            "get" => Ok(RequestMethod::Get),
            "head" => Ok(RequestMethod::Head),
            "options" => Ok(RequestMethod::Options),
            "patch" => Ok(RequestMethod::Patch),
            "post" => Ok(RequestMethod::Post),
            "put" => Ok(RequestMethod::Put),
            _ => Ok(RequestMethod::Other),
        }
    }
}

/// The type of resource requested from the URL endpoint.
#[derive(Clone, PartialEq, Debug)]
pub enum RequestType {
    Beacon,
    /// Internal pseudo-request used only for CNAME exception checks against
    /// the original document URL.
    Cname,
    Csp,
    Document,
    Dtd,
    Fetch,
    Font,
    Image,
    InlineFont,
    InlineScript,
    Media,
    Object,
    Other,
    Popup,
    Ping,
    Script,
    Stylesheet,
    Subdocument,
    Websocket,
    Xlst,
    Xmlhttprequest,
}

/// Possible failure reasons when creating a [`Request`].
#[derive(Debug, Error, PartialEq)]
pub enum RequestError {
    #[error("hostname parsing failed")]
    HostnameParseError,
    #[error("source hostname parsing failed")]
    SourceHostnameParseError,
    #[error("invalid Unicode provided")]
    UnicodeDecodingError,
}

impl From<idna::Errors> for RequestError {
    fn from(_err: idna::Errors) -> RequestError {
        RequestError::UnicodeDecodingError
    }
}

impl From<url::ParseError> for RequestError {
    fn from(_err: url::ParseError) -> RequestError {
        RequestError::HostnameParseError
    }
}

fn cpt_match_type(cpt: &str) -> RequestType {
    match cpt {
        "cname" => RequestType::Cname,
        "beacon" => RequestType::Ping,
        "csp_report" => RequestType::Csp,
        "document" | "main_frame" => RequestType::Document,
        "font" => RequestType::Font,
        "image" | "imageset" => RequestType::Image,
        "inline-font" => RequestType::InlineFont,
        "inline-script" => RequestType::InlineScript,
        "media" => RequestType::Media,
        "object" | "object_subrequest" => RequestType::Object,
        "popup" => RequestType::Popup,
        "ping" => RequestType::Ping,
        "script" => RequestType::Script,
        "stylesheet" => RequestType::Stylesheet,
        "sub_frame" | "subdocument" => RequestType::Subdocument,
        "websocket" => RequestType::Websocket,
        "xhr" | "xmlhttprequest" => RequestType::Xmlhttprequest,
        _ => RequestType::Other,
    }
}

/// A network [`Request`], used as an interface for network blocking in the [`crate::Engine`].
#[derive(Clone, Debug)]
pub struct Request {
    pub request_type: RequestType,
    pub method: Option<RequestMethod>,

    pub is_http: bool,
    pub is_https: bool,
    pub is_supported: bool,
    pub is_third_party: bool,
    /// True only when the canonical request and source hostnames are exactly equal.
    /// This is intentionally distinct from the PSL-based `is_third_party` flag.
    pub is_same_hostname: bool,
    pub url: String,
    pub hostname: String,
    pub source_hostname_hashes: Option<Vec<utils::Hash>>,
    pub source_entity_hashes: Option<Vec<utils::Hash>>,
    pub destination_entity_hashes: Option<Vec<utils::Hash>>,

    pub(crate) url_lower_cased: String,
    pub(crate) request_tokens: Vec<utils::Hash>,
    pub(crate) original_url: String,
}

impl Request {
    pub(crate) fn get_url(&self, case_sensitive: bool) -> &str {
        if case_sensitive {
            &self.url
        } else {
            &self.url_lower_cased
        }
    }

    pub(crate) fn get_source_hostname_hashes_for_match(
        &self,
    ) -> impl Iterator<Item = &utils::Hash> {
        self.source_hostname_hashes
            .as_ref()
            .into_iter()
            .flatten()
            .chain(self.source_entity_hashes.as_ref().into_iter().flatten())
    }

    pub fn get_tokens_for_match(&self) -> impl Iterator<Item = &utils::Hash> {
        self.get_tokens().iter()
    }

    pub fn get_tokens(&self) -> &Vec<utils::Hash> {
        &self.request_tokens
    }

    #[allow(clippy::too_many_arguments)]
    fn from_detailed_parameters(
        raw_type: &str,
        url: &str,
        schema: &str,
        hostname: &str,
        source_hostname: &str,
        third_party: bool,
        original_url: String,
        method: Option<RequestMethod>,
    ) -> Request {
        let is_http: bool;
        let is_https: bool;
        let is_supported: bool;
        let request_type: RequestType;

        if schema.is_empty() {
            // no ':' was found
            is_https = true;
            is_http = false;
            is_supported = true;
            request_type = cpt_match_type(raw_type);
        } else {
            is_http = schema == "http";
            is_https = !is_http && schema == "https";

            let is_websocket = !is_http && !is_https && (schema == "ws" || schema == "wss");
            is_supported = is_http || is_https || is_websocket;
            if is_websocket {
                request_type = RequestType::Websocket;
            } else {
                request_type = cpt_match_type(raw_type);
            }
        }

        let source_hostname_hashes = if !source_hostname.is_empty() {
            let mut hashes = Vec::with_capacity(4);
            hashes.push(utils::fast_hash(source_hostname));
            for (i, c) in source_hostname.char_indices() {
                if c == '.' && i + 1 < source_hostname.len() {
                    hashes.push(utils::fast_hash(&source_hostname[i + 1..]));
                }
            }
            Some(hashes)
        } else {
            None
        };

        let source_entity_hashes = hostname_entity_hashes(source_hostname);
        let destination_entity_hashes = hostname_entity_hashes(hostname);

        let url_lower_cased = url.to_ascii_lowercase();

        Request {
            request_type,
            method,
            url: url.to_owned(),
            url_lower_cased: url_lower_cased.to_owned(),
            hostname: hostname.to_owned(),
            request_tokens: calculate_tokens(&url_lower_cased),
            source_hostname_hashes,
            source_entity_hashes,
            destination_entity_hashes,
            is_third_party: third_party,
            is_same_hostname: hostname.eq_ignore_ascii_case(source_hostname),
            is_http,
            is_https,
            is_supported,
            original_url,
        }
    }

    /// Construct a new [`Request`].
    pub fn new(
        url: &str,
        source_url: &str,
        request_type: &str,
        method: &str,
    ) -> Result<Request, RequestError> {
        let parsed_url = url_parser::parse_url(url).ok_or(RequestError::HostnameParseError)?;
        let parsed_method = method.parse::<RequestMethod>().ok();

        let parsed_source = url_parser::parse_url(source_url);
        let (source_domain, third_party) = match &parsed_source {
            Some(parsed_source) => (
                parsed_source.hostname(),
                parsed_source.domain() != parsed_url.domain(),
            ),
            None => ("", true),
        };

        Ok(Request::from_detailed_parameters(
            request_type,
            &parsed_url.url,
            parsed_url.schema(),
            parsed_url.hostname(),
            source_domain,
            third_party,
            url.to_string(),
            parsed_method,
        ))
    }

    /// If you're building a [`Request`] in a context that already has access to parsed
    /// representations of the input URLs, you can use this constructor to avoid extra lookups from
    /// the public suffix list. Take care to pass data correctly.
    pub fn preparsed(
        url: &str,
        hostname: &str,
        source_hostname: &str,
        request_type: &str,
        third_party: bool,
        method: &str,
    ) -> Request {
        let splitter = memchr::memchr(b':', url.as_bytes()).unwrap_or(0);
        let schema: &str = &url[..splitter];

        Request::from_detailed_parameters(
            request_type,
            url,
            schema,
            hostname,
            source_hostname,
            third_party,
            url.to_string(),
            method.parse::<RequestMethod>().ok(),
        )
    }
}

fn hostname_entity(hostname: &str) -> Option<String> {
    // uBO removes terminal dots before deriving source entity data. Match that
    // behavior while using the same PSL resolver as this Request parser. The
    // helper is shared by source- and destination-host matching.
    let hostname = hostname.trim_end_matches('.');
    if hostname.is_empty() {
        return None;
    }
    let (domain_start, domain_end) = url_parser::get_host_domain(hostname);
    let domain = hostname.get(domain_start..domain_end)?;
    let first_dot = domain.find('.')?;
    let first_domain_label = &domain[..first_dot];
    if first_domain_label.is_empty() {
        return None;
    }

    Some(format!(
        "{}{}.*",
        hostname.get(..domain_start)?,
        first_domain_label
    ))
}

fn hostname_entity_hashes(hostname: &str) -> Option<Vec<utils::Hash>> {
    let entity = hostname_entity(hostname)?;
    let mut hashes = Vec::with_capacity(4);
    hashes.push(utils::fast_hash(&entity));
    for (index, character) in entity.char_indices() {
        if character == '.' && index + 1 < entity.len() {
            hashes.push(utils::fast_hash(&entity[index + 1..]));
        }
    }
    Some(hashes)
}

fn calculate_tokens(url_lower_cased: &str) -> Vec<utils::Hash> {
    let mut tokens = utils::TokensBuffer::default();
    utils::tokenize_pooled(url_lower_cased, &mut tokens);
    // Add zero token as a fallback to wildcard rule bucket
    tokens.push(0);
    tokens.into_iter().collect()
}

#[cfg(test)]
#[path = "../tests/unit/request.rs"]
mod unit_tests;
