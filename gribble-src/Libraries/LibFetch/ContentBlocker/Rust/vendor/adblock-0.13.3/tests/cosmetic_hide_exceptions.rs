use adblock::filters::network::NetworkFilterError;
use adblock::lists::{FilterParseError, ParseOptions, parse_filter};
use adblock::request::Request;
use adblock::resources::{MimeType, PermissionMask, Resource, ResourceType};
use adblock::{Engine, FilterSet};

fn engine(rules: &str) -> Engine {
    let mut filters = FilterSet::new(false);
    filters.add_filter_list(rules.to_string(), Default::default());
    Engine::new_with_filter_set(filters)
}

#[test]
fn generic_and_specific_exceptions_are_independent() {
    let baseline_engine = engine("##.generic\nexample.com##.site\n");
    let baseline = baseline_engine.url_cosmetic_resources("https://example.com/page");
    assert!(!baseline.generichide);
    assert!(!baseline.specifichide);
    assert!(baseline.hide_selectors.contains(".site"));
    assert!(
        baseline_engine
            .hidden_class_id_selectors(
                ["generic"],
                std::iter::empty::<&str>(),
                &baseline.exceptions
            )
            .contains(&".generic".to_string())
    );

    let generic_disabled_engine =
        engine("##.generic\nexample.com##.site\n@@||example.com^$generichide\n");
    let generic_disabled =
        generic_disabled_engine.url_cosmetic_resources("https://example.com/page");
    assert!(generic_disabled.generichide);
    assert!(!generic_disabled.specifichide);
    assert!(generic_disabled.hide_selectors.contains(".site"));
    let generic_selectors = if generic_disabled.generichide {
        vec![]
    } else {
        generic_disabled_engine.hidden_class_id_selectors(
            ["generic"],
            std::iter::empty::<&str>(),
            &generic_disabled.exceptions,
        )
    };
    assert!(generic_selectors.is_empty());

    let specific_disabled_engine =
        engine("##.generic\nexample.com##.site\n@@||example.com^$specifichide\n");
    let specific_disabled =
        specific_disabled_engine.url_cosmetic_resources("https://example.com/page");
    assert!(!specific_disabled.generichide);
    assert!(specific_disabled.specifichide);
    assert!(!specific_disabled.hide_selectors.contains(".site"));
    assert!(
        specific_disabled_engine
            .hidden_class_id_selectors(
                ["generic"],
                std::iter::empty::<&str>(),
                &specific_disabled.exceptions
            )
            .contains(&".generic".to_string())
    );

    let all_disabled_engine = engine("##.generic\nexample.com##.site\n@@||example.com^$elemhide\n");
    let all_disabled = all_disabled_engine.url_cosmetic_resources("https://example.com/page");
    assert!(all_disabled.generichide);
    assert!(all_disabled.specifichide);
    assert!(!all_disabled.hide_selectors.contains(".site"));
    let generic_selectors = if all_disabled.generichide {
        vec![]
    } else {
        all_disabled_engine.hidden_class_id_selectors(
            ["generic"],
            std::iter::empty::<&str>(),
            &all_disabled.exceptions,
        )
    };
    assert!(generic_selectors.is_empty());
}

#[test]
fn specific_hide_keeps_site_procedural_actions_suppressed() {
    let baseline_engine = engine("example.com##.site:remove()\n");
    let baseline = baseline_engine.url_cosmetic_resources("https://example.com/page");
    assert!(!baseline.procedural_actions.is_empty());

    let hidden_engine = engine("example.com##.site:remove()\n@@||example.com^$specifichide\n");
    let hidden = hidden_engine.url_cosmetic_resources("https://example.com/page");
    assert!(hidden.specifichide);
    assert!(hidden.procedural_actions.is_empty());
}

#[test]
fn hide_modifiers_reject_invalid_forms() {
    for modifier in [
        "~specifichide",
        "~shide",
        "~elemhide",
        "specifichide=1",
        "elemhide=1",
    ] {
        let resources = engine(&format!("@@||example.com^${modifier}\n"))
            .url_cosmetic_resources("https://example.com/page");
        assert!(
            !resources.specifichide,
            "unexpected acceptance of {modifier}"
        );
        assert!(
            !resources.generichide,
            "unexpected acceptance of {modifier}"
        );
    }

    // Hide modifiers are exceptions and may not be used on blocking rules.
    let resources = engine("||example.com^$specifichide\n||example.com^$elemhide\n")
        .url_cosmetic_resources("https://example.com/page");
    assert!(!resources.specifichide);
    assert!(!resources.generichide);
}

#[test]
fn aliases_and_badfilter_follow_the_expansion() {
    let aliases = engine("##.generic\nexample.com##.site\n@@||example.com^$ehide\n");
    let aliases = aliases.url_cosmetic_resources("https://example.com/page");
    assert!(aliases.generichide);
    assert!(aliases.specifichide);

    let specific_alias = engine("##.generic\nexample.com##.site\n@@||example.com^$shide\n");
    let specific_alias = specific_alias.url_cosmetic_resources("https://example.com/page");
    assert!(!specific_alias.generichide);
    assert!(specific_alias.specifichide);

    let badfiltered = engine(
        "##.generic\nexample.com##.site\n@@||example.com^$elemhide\n@@||example.com^$elemhide,badfilter\n",
    );
    let badfiltered = badfiltered.url_cosmetic_resources("https://example.com/page");
    assert!(!badfiltered.generichide);
    assert!(!badfiltered.specifichide);
    assert!(badfiltered.hide_selectors.contains(".site"));
}

#[test]
fn exception_shapes_are_document_eligible_without_changing_network_blocking() {
    for modifier in ["generichide", "specifichide", "elemhide"] {
        for pattern in ["example.com", "||example.com/", "https://example.com"] {
            let rules = format!("##.generic\nexample.com##.site\n@@{pattern}${modifier}\n");
            let engine = engine(&rules);
            let resources = engine.url_cosmetic_resources("https://example.com/page");
            match modifier {
                "generichide" => assert!(resources.generichide, "{pattern}${modifier}"),
                "specifichide" => assert!(resources.specifichide, "{pattern}${modifier}"),
                "elemhide" => {
                    assert!(resources.generichide, "{pattern}${modifier}");
                    assert!(resources.specifichide, "{pattern}${modifier}");
                }
                _ => unreachable!(),
            }
        }
    }

    // Hide exceptions are evaluated against a synthetic top-document request whose
    // source is the document URL. They do not turn the same filter into a network allow.
    let engine = engine("||example.com^\n@@||example.com^$generichide\n");
    let request = Request::new(
        "https://example.com/ads.js",
        "https://example.com/page",
        "script",
        "get",
    )
    .unwrap();
    assert!(engine.check_network_request(&request).should_block());
    assert!(
        engine
            .url_cosmetic_resources("https://example.com/page")
            .generichide
    );
}

#[test]
fn document_domain_options_use_the_document_as_source() {
    let same_domain = engine("@@||example.com^$generichide,domain=example.com\n")
        .url_cosmetic_resources("https://example.com/page");
    assert!(same_domain.generichide);

    let other_domain = engine("@@||example.com^$generichide,domain=other.test\n")
        .url_cosmetic_resources("https://example.com/page");
    assert!(!other_domain.generichide);

    let first_party = engine("@@||example.com^$generichide,1p\n")
        .url_cosmetic_resources("https://example.com/page");
    assert!(first_party.generichide);

    let third_party = engine("@@||example.com^$generichide,3p\n")
        .url_cosmetic_resources("https://example.com/page");
    assert!(!third_party.generichide);
}

#[test]
fn hide_modifiers_reject_method_qualifiers() {
    for modifier in ["generichide", "specifichide", "elemhide"] {
        let line = format!("@@||example.com^${modifier},method=get");
        assert!(matches!(
            parse_filter(&line, false, ParseOptions::default()),
            Err(FilterParseError::Network(
                NetworkFilterError::MethodWithGenerichide
            ))
        ));
    }
}

#[test]
fn unanchored_exception_patterns_only_match_contained_text() {
    let host_match =
        engine("@@example.com$generichide\n").url_cosmetic_resources("https://example.com/page");
    assert!(host_match.generichide);

    let no_host_match =
        engine("@@example.com$generichide\n").url_cosmetic_resources("https://other.test/page");
    assert!(!no_host_match.generichide);

    let allowed_path = engine("@@example.com/allowed$generichide\n")
        .url_cosmetic_resources("https://example.com/allowed");
    assert!(allowed_path.generichide);

    let different_path = engine("@@example.com/allowed$generichide\n")
        .url_cosmetic_resources("https://example.com/blocked");
    assert!(!different_path.generichide);
}

#[test]
fn specific_hide_does_not_suppress_scriptlet_resources() {
    let mut filters = FilterSet::new(false);
    filters.add_filter_list(
        "example.com##+js(test-resource)\n@@||example.com^$specifichide\n".to_string(),
        Default::default(),
    );
    let mut engine = Engine::new_with_filter_set(filters);
    engine.use_resources([Resource {
        name: "test-resource.js".to_string(),
        aliases: vec![],
        kind: ResourceType::Mime(MimeType::ApplicationJavascript),
        content: "dm9pZCAwOw==".to_string(), // `void 0;`
        dependencies: vec![],
        permission: PermissionMask::default(),
    }]);

    let result = engine.url_cosmetic_resources("https://example.com/page");
    assert!(result.specifichide);
    assert!(!result.injected_script.is_empty());
}
