# Compatibility data and generator provenance

The six compatibility datasets in this directory are copied from Dark Reader
4.9.137, commit `ab711aa8dda6c5adf810d0afc9c6cd5d56d9d0d1`, under its MIT
license. They are data inputs to Ladybird's native policy and may be refreshed
by the bounded data-only updater. Ladybird does not fetch or execute the
upstream add-on runtime. The upstream license is included as `LICENSE`.

Selected pure generator behavior in `page_appearance.rs` is adapted from Dark Reader
4.9.135 (commit `b0934c83efd992e4fa75ae497bff20ac2da8cbe9`) under MIT: color-matrix coefficients, static palette
values/mixes, text exclusions, and CSS/SVG filter stylesheet structure. The
policy parser, indexes, native API, settings transport and lifecycle are
Ladybird code.

Compatibility rules not representable by the native renderer must be reported
diagnostically rather than silently treated as active.
