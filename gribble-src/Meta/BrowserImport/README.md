# Gribble browser import helper

This standalone GPL-3.0-only program adapts [Elaris bookmark import](https://github.com/obliqueco/elaris/tree/8b4b1ee46b4e77d2a031d738c47864b6a62b9263/crates/elaris-bookmark-import) by the Elaris contributors. See LICENSE. Modified for Gribble on 2026-12-23. The reader retains the saved-profile and file parsers. It omits Elaris store merging, export and favicon extraction, uses local folder colors, and adds JSON output. It does not link into Gribble.

Build with `cargo build --release --locked`. Run `gribble-import --list` for detected browsers, `--read Firefox bookmarks tabs history` for selected categories, or `--file PATH` for a bookmark export or Dia Markdown. Output contains private browsing data. Keep it local.
