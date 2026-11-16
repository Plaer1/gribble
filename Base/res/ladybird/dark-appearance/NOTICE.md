# Compatibility data provenance

The six compatibility datasets in this directory are copied from Dark Reader
4.9.135, commit `b0934c83efd992e4fa75ae497bff20ac2da8cbe9`, under its MIT
license. They are data inputs to Ladybird's native policy and are not fetched
at runtime. The upstream license is included as `LICENSE`.

The parser and native policy integration are separate Ladybird code. Any
compatibility rules not representable by the native renderer must be reported
diagnostically rather than silently treated as active.
