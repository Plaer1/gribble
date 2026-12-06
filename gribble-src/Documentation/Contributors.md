# Contributors

[Plaer1](https://github.com/Plaer1) started Gribble and leads work on the browser. The fork’s feature work was developed with Codex assistance. We thank the Ladybird and SerenityOS contributors whose code and history Gribble carries.

```mermaid
flowchart LR
    Upstream["Ladybird and SerenityOS<br/>1,516 authors at the fork point"] --> Fork["Gribble fork<br/>October 28, 2026"]
    Later["Later Ladybird syncs<br/>4,917 commits"] --> Gribble
    Fork --> Gribble["Gribble · led by Plaer1<br/>229,948 source and test lines added"]
    Steren["Steren Giannini<br/>SVG capture · 4,915 lines added"] --> Gribble
```

| Work | Credit | Measured change |
| --- | --- | ---: |
| History at the fork point | [Ladybird and SerenityOS authors](ContributorHistory.csv) | 90,802 commits |
| Later upstream history in the fork | [Ladybird authors](ContributorHistory.csv) | 4,917 commits |
| Gribble fork | [Plaer1](https://github.com/Plaer1), project lead, with Codex assistance | +229,948 / −6,236 lines |
| SVG screenshot series | [Steren Giannini](https://github.com/steren) | +4,915 / −87 lines across six commits |

[Browse all 1,516 upstream authors and their commit totals](ContributorHistory.csv).

## How the counts were made

- The upstream cutoff is [`61566138542`](https://github.com/LadybirdBrowser/ladybird/commit/6156613854248f4edefdba8330597ac541ac204e), the parent of the first fork-only commit. The later count is official history reachable from [`2a8cf49a152`](https://github.com/LadybirdBrowser/ladybird/commit/2a8cf49a15247e87b28ca7b1455350513549aad3) beyond that cutoff. Both buckets count non-merge commits and use Ladybird’s name mappings at the cutoff.
- The Gribble numbers compare that later official tree with the `gribble-src` tree at [`279d0892a1c`](https://github.com/Plaer1/gribble/commit/279d0892a1cdd001a47ca3c3dd8884a805eac288) using Git’s rename detection. They include textual implementation, build and test files in the app source directories, and exclude vendored dependencies and emoji assets. The directory move is outside the comparison. These are project-level line counts. Git preserves individual commit authorship.
- Steren’s numbers measure the original six-commit [SVG screenshot series](https://github.com/steren/ladybird/compare/be0a185a...41d5b632) against its fork point. The Gribble import includes integration changes for the existing screenshot pipeline.

The source port retains the [BSD 2-Clause license](../LICENSE).
