# Contributors

[Plaer1](https://github.com/Plaer1) leads Gribble, with development assistance from Codex. Gribble builds on Ladybird and SerenityOS.

```mermaid
flowchart LR
    base["Ladybird and SerenityOS · 1,516 authors at fork"] --> fork["Gribble · October 2026"]
    fork --> release["Gribble Alpha 1.0.1"]
    sync["Ladybird · 9,253 later commits"] --> release
    work["Plaer1 and Codex · Gribble features"] --> release
    svg["Steren Giannini · SVG screenshots"] --> release
```

[Browse all 1,516 upstream author names and their commit totals](ContributorHistory.csv)

| Contribution | Credit | Scope |
| --- | --- | ---: |
| History at the fork | Ladybird and SerenityOS contributors | 90,802 commits |
| Later imports | Ladybird contributors | 9,253 commits |
| Gribble changes relative to Ladybird | Plaer1 and contributors, with Codex assistance | +246,898 / −6,125 lines |
| Original SVG screenshot series | [Steren Giannini](https://github.com/steren) | +4,915 / −87 lines in six commits |

## How we count

The CSV groups non-merge commits by author name using Ladybird’s name mappings. The first period ends at [61566138542](https://github.com/LadybirdBrowser/ladybird/commit/61566138542). The second covers the remaining history through [d22bdfb22b9](https://github.com/LadybirdBrowser/ladybird/commit/d22bdfb22b9).

The Gribble row compares that upstream tree with [the release source](https://github.com/Plaer1/gribble/tree/119372b7b7f78c2595ef928b3d049dffbef76426/gribble-src). It counts textual code, build files and tests under AK, Base, Libraries, Meta, Services, Tests, UI and Utilities plus the root CMakeLists.txt. It excludes vendor, ThirdParty and emoji-assets directories. These are project totals, not individual authorship estimates.

The [original SVG series](https://github.com/steren/ladybird/compare/be0a185a...41d5b632) overlaps the Gribble changes. Its totals are shown separately and should not be added to them. The port retains the [BSD 2-Clause license](../LICENSE).
