use adblock::lists::{FilterParseError, ParseOptions, parse_filter};
use adblock::request::Request;
use adblock::{Engine, FilterSet};

fn engine(rules: &str) -> Engine {
    let mut filters = FilterSet::new(false);
    filters.add_filter_list(rules.to_string(), Default::default());
    Engine::new_with_filter_set(filters)
}

fn blocked(engine: &Engine, destination: &str, source: &str) -> bool {
    let request = Request::new(destination, source, "xmlhttprequest", "GET").unwrap();
    engine.check_network_request(&request).should_block()
}

#[test]
fn source_entity_uses_psl_entity_and_suffix_matching() {
    let entity = engine("ad.js$domain=example.*\n");
    assert!(blocked(
        &entity,
        "https://ads.test/ad.js",
        "https://example.com/page"
    ));
    assert!(blocked(
        &entity,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
    assert!(!blocked(
        &entity,
        "https://ads.test/ad.js",
        "https://notexample.com/page"
    ));
    assert!(!blocked(
        &entity,
        "https://ads.test/ad.js",
        "https://other.test/page"
    ));

    let specific_entity = engine("ad.js$domain=www.example.*\n");
    assert!(!blocked(
        &specific_entity,
        "https://ads.test/ad.js",
        "https://example.com/page"
    ));
    assert!(blocked(
        &specific_entity,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
    assert!(blocked(
        &specific_entity,
        "https://ads.test/ad.js",
        "https://a.www.example.com/page"
    ));
    assert!(!blocked(
        &specific_entity,
        "https://ads.test/ad.js",
        "https://cdn.example.com/page"
    ));

    let co_uk_entity = engine("ad.js$domain=b.*\n");
    assert!(blocked(
        &co_uk_entity,
        "https://ads.test/ad.js",
        "https://a.b.co.uk/page"
    ));
    assert!(!blocked(
        &co_uk_entity,
        "https://ads.test/ad.js",
        "https://a.co.uk/page"
    ));
}

#[test]
fn source_entity_mixed_terms_and_empty_source_follow_hit_and_miss_semantics() {
    let mixed = engine(
        "ad.js$domain=publisher.test|example.*|~blocked.publisher.test|~www.excluded.example.*\n",
    );
    assert!(blocked(
        &mixed,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &mixed,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
    assert!(!blocked(
        &mixed,
        "https://ads.test/ad.js",
        "https://sub.blocked.publisher.test/page"
    ));
    assert!(!blocked(
        &mixed,
        "https://ads.test/ad.js",
        "https://a.www.excluded.example.com/page"
    ));
    assert!(!blocked(
        &mixed,
        "https://ads.test/ad.js",
        "https://other.test/page"
    ));

    let negative = engine("ad.js$domain=~example.*\n");
    assert!(blocked(&negative, "https://ads.test/ad.js", "about:blank"));
    assert!(!blocked(
        &negative,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
}

#[test]
fn source_entity_ipv4_and_opaque_cases_match_pinned_formula() {
    let ipv4_entity = engine("ad.js$domain=127.*\n");
    assert!(blocked(
        &ipv4_entity,
        "https://ads.test/ad.js",
        "https://127.0.0.1/page"
    ));
    assert!(!blocked(
        &ipv4_entity,
        "https://ads.test/ad.js",
        "https://192.0.2.1/page"
    ));

    let positive = engine("ad.js$domain=2001.*\n");
    assert!(!blocked(
        &positive,
        "https://ads.test/ad.js",
        "https://[2001:db8::1]/page"
    ));
    let negative = engine("ad.js$domain=~2001.*\n");
    assert!(blocked(
        &negative,
        "https://ads.test/ad.js",
        "https://[2001:db8::1]/page"
    ));
    assert!(blocked(
        &negative,
        "https://ads.test/ad.js",
        "data:text/plain,hi"
    ));
}

#[test]
fn source_entity_preserves_exception_and_important_precedence() {
    let exception = engine("ad.js$domain=example.*\n@@ad.js$domain=www.example.*");
    assert!(!blocked(
        &exception,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
    assert!(blocked(
        &exception,
        "https://ads.test/ad.js",
        "https://example.com/page"
    ));

    let important = engine("ad.js$domain=example.*,important\n@@ad.js$domain=www.example.*");
    assert!(blocked(
        &important,
        "https://ads.test/ad.js",
        "https://www.example.com/page"
    ));
}

#[test]
fn source_entity_rejects_unproven_or_malformed_shapes() {
    for rule in [
        "ad.js$domain=.*",
        "ad.js$domain=~.*",
        "ad.js$domain=example.*.test",
        "ad.js$domain=example**.*",
        "ad.js$domain=example.*.*",
        "ad.js$domain=example..*",
        "ad.js$domain=/example/",
    ] {
        assert!(
            parse_filter(rule, false, ParseOptions::default()).is_err(),
            "{rule}"
        );
    }
}

#[test]
fn denyallow_uses_source_domain_for_domain_and_destination_for_denyallow() {
    assert!(blocked(
        &engine("ad.js\n"),
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &engine("ad.js$domain=publisher.test\n"),
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    let rule = "ad.js$domain=publisher.test,denyallow=trusted.test|cdn.publisher.test";
    let parsed = parse_filter(rule, false, ParseOptions::default());
    assert!(
        parsed.is_ok(),
        "failed to parse denyallow rule: {}",
        parsed
            .err()
            .map(|error| error.to_string())
            .unwrap_or_default()
    );
    let engine = engine(&format!("{rule}\n"));

    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://sub.publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://other.test/page"
    ));

    assert!(!blocked(
        &engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://sub.trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://cdn.publisher.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://x.cdn.publisher.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &engine,
        "https://nottrusted.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn denyallow_preserves_exception_and_important_precedence() {
    let precedence_engine = engine(
        "ad.js$domain=publisher.test,denyallow=trusted.test,important\n@@ad.js\nad.js$domain=publisher.test,denyallow=trusted.test,important",
    );
    assert!(blocked(
        &precedence_engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &precedence_engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn denyallow_and_to_are_conjunctive_and_keep_source_scope_separate() {
    let engine = engine(
        "ad.js$domain=publisher.test,to=ads.test|trusted.test|blocked.test,denyallow=trusted.test|blocked.test",
    );
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://sub.blocked.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://else.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://other.test/page"
    ));
}

#[test]
fn from_alias_scopes_combined_destination_modifiers() {
    let engine =
        engine("ad.js$from=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test");
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://elsewhere.test/page"
    ));
}

#[test]
fn denyallow_matches_canonical_idn_and_ip_destinations() {
    let engine =
        engine("ad.js$domain=publisher.test,denyallow=bücher.test|192.0.2.1|[2001:db8::1]");
    for destination in [
        "https://bücher.test/ad.js",
        "https://192.0.2.1/ad.js",
        "https://[2001:db8::1]/ad.js",
    ] {
        assert!(
            !blocked(&engine, destination, "https://publisher.test/page"),
            "{destination}"
        );
    }
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn combined_badfilter_identity_keeps_both_host_sets() {
    let engine = engine(
        "ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test\n\
         ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=blocked.test\n\
         ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test,badfilter",
    );
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://blocked.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn entity_badfilter_identity_is_distinct_from_literal_source_domains() {
    let engine = engine(
        "ad.js$domain=example.*\n\
         ad.js$domain=publisher.test\n\
         ad.js$domain=example.*,badfilter\n",
    );
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://example.com/page"
    ));
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn combined_cache_round_trip_and_previous_format_rejection() {
    let mut parsed_engine =
        engine("ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test");
    let serialized = parsed_engine.serialize();
    assert!(serialized.len() > 5);
    assert_eq!(serialized[4], 19);

    let mut round_trip = engine("");
    round_trip.deserialize(&serialized).unwrap();
    assert!(blocked(
        &round_trip,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &round_trip,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));

    let mut previous_format = serialized;
    previous_format[4] = 8;
    assert!(parsed_engine.deserialize(&previous_format).is_err());
}

#[test]
fn badfilter_identity_includes_denyallow_values() {
    let engine = engine(
        "ad.js$domain=publisher.test,denyallow=trusted.test\n\
         ad.js$domain=publisher.test,denyallow=cdn.test\n\
         ad.js$domain=publisher.test,denyallow=trusted.test,badfilter\n",
    );
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(blocked(
        &engine,
        "https://trusted.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://cdn.test/ad.js",
        "https://publisher.test/page"
    ));
}

#[test]
fn denyallow_validates_modifier_grammar() {
    for (rule, expected) in [
        ("ad.js$denyallow=trusted.test", "denyallow requires"),
        ("ad.js$domain=site.test,denyallow=", "empty denyallow"),
        (
            "ad.js$domain=site.test,denyallow=~trusted.test",
            "invalid denyallow",
        ),
        (
            "ad.js$domain=site.test,denyallow=.trusted.test",
            "invalid denyallow",
        ),
        (
            "ad.js$domain=site.test,denyallow=trusted.test.",
            "invalid denyallow",
        ),
        (
            "ad.js$domain=site.test,denyallow=*.trusted.test",
            "invalid denyallow",
        ),
        (
            "ad.js$domain=site.test,~denyallow=trusted.test",
            "negated denyallow",
        ),
        (
            "ad.js$domain=site.test,denyallow=trusted.test,denyallow=blocked.test",
            "invalid denyallow",
        ),
    ] {
        let result = parse_filter(rule, false, ParseOptions::default());
        let Err(error) = result else {
            panic!("unexpectedly accepted {rule}");
        };
        let FilterParseError::Network(network_error) = error else {
            panic!("unexpected error class for {rule}: {error:?}");
        };
        assert!(
            network_error.to_string().starts_with(expected),
            "{rule}: {network_error}"
        );
    }

    assert!(
        parse_filter(
            "ad.js$domain=site.test,denyallow=例え.テスト",
            false,
            ParseOptions::default()
        )
        .is_ok()
    );
    assert!(
        parse_filter(
            "ad.js$domain=site.test,denyallow=192.0.2.1",
            false,
            ParseOptions::default()
        )
        .is_ok()
    );
    assert!(
        parse_filter(
            "ad.js$domain=site.test,denyallow=[2001:db8::1]",
            false,
            ParseOptions::default()
        )
        .is_ok()
    );
}

#[test]
fn source_domain_terms_fail_closed_when_unsupported_negation_is_ignored() {
    for rule in [
        "ad.js$from=publisher.test|~/^ads\\.example$/",
        "ad.js$domain=publisher.test|~",
        "ad.js$domain=publisher.test||other.test",
        "ad.js$domain=publisher.test|~bad..test",
        "ad.js$domain=publisher.test|~bad**.*",
    ] {
        assert!(
            parse_filter(rule, false, ParseOptions::default()).is_err(),
            "accepted unsafe source-domain list: {rule}"
        );
    }

    // The all-positive regex case already fails with no supported host entries; it must not
    // turn into an unscoped network rule.
    assert!(parse_filter("ad.js$domain=/ads/", false, ParseOptions::default()).is_err());
}

#[test]
fn supported_literal_scope_survives_positive_unsupported_terms() {
    let engine = engine("ad.js$domain=publisher.test|/ads/");
    assert!(blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://publisher.test/page"
    ));
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://sub.gmx.example/page"
    ));
    assert!(!blocked(
        &engine,
        "https://ads.test/ad.js",
        "https://ads.example/page"
    ));
}
