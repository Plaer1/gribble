# Gribble adblock 0.14.0 integration

Based on adblock 0.14.0, registry SHA-256
`1422320b57de88fa31bc1ffcecc2ef36cc10ed0b999d233ba9e300dd6ac32b47`.
The shared owner API accepts aligned immutable rules from LibFetch. All
deserializations verify the FlatBuffer. Gribble's extended network masks,
domain IDs, matcher, parser, cosmetic policy and schema use DAT version 21.
Rebuild old rule caches from the source lists. This is a fork, not a
drop-in reader for unmodified upstream DAT files.

## Historical baseline and retained customizations


This directory is an exact source copy of the `adblock` 0.13.3 crate resolved by
Ladybird's existing Cargo.lock before this fork was added. The registry archive
checksum in that lockfile is
`f44b96a666a23c12acad7c688bfe8638a7094e7eabe765b09a6864ab991c676d`.
The source was copied from Cargo's local registry cache; no `.clanker` files or
reference checkout are runtime inputs.

The upstream crate is licensed under MPL-2.0; its `LICENSE` and source notices
are retained. This fork adds separate `$specifichide` and `$elemhide` cosmetic
exception handling to the network matcher and cosmetic result. Ladybird should
The Ladybird Rust blocker now uses this directory as a path dependency. Flatpak
Cargo sources were regenerated so the vendored fork is supplied by the repository
source tree rather than a second registry archive.

This patch only provides the matching result bits and independent cosmetic
resource suppression. It does not establish full uBlock Origin compatibility.

## Implemented behavior

- `$generichide` / `$ghide` match the generic-hide exception list.
- `$specifichide` / `$shide` match a separate specific-hide exception list.
- `$elemhide` / `$ehide` are stored in both lists; a matching rule suppresses
  both classes of cosmetic filtering. The same filter identity is retained in
  both lists so `$badfilter` cancels both copies.
- All three modifiers reject negation and values, and remain exception-only;
  method restrictions are rejected. Network-rule matches use the engine's
  existing document `Request` matching (including domain options and anchors).
- `UrlSpecificResources.generichide` continues to gate dynamic generic class/id
  lookup at the caller. `specifichide` suppresses hostname-specific selectors
  and procedural actions while leaving generic selectors and scriptlet
  resources alone.
- The content-blocking-syntax converter explicitly rejects cosmetic-hide
  exception modifiers it cannot represent.

## Verification

The focused `tests/cosmetic_hide_exceptions.rs` integration target passed 9/9
with the `content-blocking` feature. It checks unanchored, trailing-slash,
scheme-qualified and hostname-anchored exception forms, confirms hide exceptions
do not allow an ordinary network request, and exercises document-source domain
and party options. Since this API sets document URL and source URL to the same
URL, it validates first-party top-document matching only; it does not model a
child-frame ancestry or cross-site top-level source. Method-qualified hide
modifiers and unanchored host/path near-misses are also covered. Command used an isolated copy
of this source under `.clanker/artifacts/ladybird-mozart/adblock-0133-fork-test-src-2`
and target directory `.clanker/artifacts/ladybird-mozart/adblock-0133-fork-target`,
`CARGO_BUILD_JOBS=2`, `RUSTUP_TOOLCHAIN=stable`, and `--offline`. Cargo requires
the isolated copy because the in-repository path is nested under Ladybird's
workspace; no app workspace/Cargo manifests were changed. Rustfmt used the
configured 1.98.0 formatter with `--config skip_children=true` because the
published crate omits its upstream `tests/unit` files.

Tests cover independent generic/specific behavior, `$elemhide` and aliases,
`$badfilter` expansion, procedural-action suppression, scriptlet preservation,
and rejection of negated/valued/non-exception forms. They do not cover full production C++/FFI
integration, every uBO exception interaction, cross-list matching precedence,
or scriptlet suppression semantics. Rust integration now gates the separate
Ladybird-local `matches-media` procedural data on `specifichide`; the pinned
engine fork separately gates its own procedural actions. Scriptlets remain
independent of both hide flags. The Rust FFI/C++ page-resource result currently
exposes `generichide`; C++ tests cover local procedural suppression, but the
full linked native/browser suite has not yet been rerun for this integration.

## Cargo workspace packaging

The vendored normalized `Cargo.toml` keeps the upstream runtime dependencies,
features, library metadata and workspace lint inheritance. Its test, benchmark,
and development-dependency entries are omitted in the Ladybird path-dependency
manifest: those targets are not part of the browser build, and Cargo otherwise
resolves their benchmarking/network-only dependency graph into the application
lockfile. The original upstream manifest is retained as `Cargo.toml.orig` and
source test/benchmark files remain in the vendor tree. `autotests`, `autobenches`
and `autoexamples` remain disabled. The root workspace excludes the vendor path;
Cargo still reports this path dependency as a workspace member, but removing its
non-runtime targets keeps those extra dependencies out of `Cargo.lock`.


## Runtime public-suffix authority

The production `libweb_content_blocker_rust` dependency disables adblock's
`embedded-domain-resolver` default feature and retains `full-regex-handling`
and `single-thread`. Before any production engine is created,
`Web::ContentBlocker` installs adblock's supported `ResolvesDomain` callback.
The callback delegates host parsing and registrable-domain lookup to
`URL::Parser::parse_host` / `URL::Host::registrable_domain`; it returns a
bounded suffix range into the input, or the documented whole-host fallback for
IP addresses and hosts without a registrable domain. Existing adblock matching
continues to own entity, denyallow, and third-party decisions.

This intentionally changes production PSL data authority from the vendored
Mozilla snapshot to Ladybird's existing `libpsl` built-in data. In the reviewed
release build this is libpsl 0.21.5 with libidn2 2.3.7, built-in PSL SHA-1
`07d1cf9ff42e87e0239458be97a2b904ba613e98`, from
`Build/vcpkg-release/downloads/libpsl-public_suffix_list-0ed17e.dat`. This is
not a byte-for-byte version-parity claim with the vendored October 22 snapshot.
The vendored resolver source and table are fork-local additions retained as a
frozen historical test fixture, not upstream adblock code and not production
authority. Adblock's resolver registration API is available with either feature
selection. When a callback is installed it takes precedence; otherwise the
embedded implementation is available only when `embedded-domain-resolver` is
enabled, and the original panic contract remains when neither resolver is
available. Production Rust registers the native callback before creating an
engine. Rust-only tests leave it unset and use adblock's embedded fallback via
the dev-dependency feature, so no C++ symbol is needed in those test binaries.
The actual C++ content-blocker tests exercise the production callback. The
historical fork-local test data is not independently updated and does not track
production libpsl.

## Matcher backports from adblock 0.13.6

Infix hostname anchors check the label boundary at the end of the actual match. Percent signs delimit tokens in filters and requests. Fork DAT version 19 rejects indexes created with the previous tokenizer. The fork retains its entity-aware destination matching and verified deserialization.

## Hash index growth from adblock 0.13.7

The hash index builder tracks a newly inserted key across a capacity increase. Its caller can update that key's value through the returned slot after rehashing. The implementation and its regression test match upstream v0.13.7. Fork DAT version 20 rebuilds stored indexes that could contain values written to the wrong slot.
