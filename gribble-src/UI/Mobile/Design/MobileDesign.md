# Gribble mobile UI design contract

Applies to **iOS (phone + tablet)** and **Android (phone + tablet)**.
Desktop Qt UI (`UI/Qt`) is a separate surface and is not the source of truth here.

Quiet, no missing info: every rule below is binding for mobile UI work. If a
screen cannot honor a rule yet, it names the exception in a comment and in
`Meta/iOS` / `Meta/Android` notes — it does not silently skip it.

---

## 1. Platforms and form factors

| | Phone (compact) | Tablet (regular) |
| --- | --- | --- |
| iOS | iPhone, portrait-first, landscape supported | iPad, all orientations |
| Android | phone, all orientations | 7"+ tablet / unfolded foldable |

Adaptive rule: **never** ship two unrelated apps. One codebase, layout switches
on horizontal size class (iOS) / `WindowSizeClass` (Android).

## 2. Information architecture (both platforms)

Primary surfaces:

1. **Browser** — page viewport + chrome (address bar, nav, tabs entry)
2. **Tabs** — open tabs, close, reorder, new tab
3. **Overflow / menu** — desktop Gribble features that survive on mobile:
   - Content blocking on/off (site)
   - Find in page
   - Share / open in
   - Settings (subset: search engine, privacy, appearance, about)
4. **New tab** — bookmarks / shortcuts + clock (mobile-stripped dashboard)

Desktop-only and **not** in v1 mobile chrome: mouse gestures, radial menu,
tiled multi-pane tabs, MHTML screenshot wizard, user-script library editor.
(Those stay desktop; deep links may come later.)

**Tab stacks are in mobile** (desktop parity, mobile presentation): named
stacks with Open Clank stack colors, collapse, assign/ungroup. Presentation is
list/rail **sections** (phone tabs sheet, tablet tab rail) — not desktop
second-row / accordion / tiling chrome.

## 3. Chrome layout

### Phone

```
┌─────────────────────────┐
│  (status / safe area)   │
│  [ ←  →  ⋮   title    ] │  ← top toolbar, 56pt
│  [  address / search   ] │  ← 44pt field, one line
├─────────────────────────┤
│                         │
│      page viewport      │
│                         │
├─────────────────────────┤
│  [Aa] [←] [→] [⌂] [tabs]│  ← bottom bar, 56pt + safe area
└─────────────────────────┘
```

- Bottom bar is the **primary** nav (thumb reach).
- Tabs button shows count badge.
- Address bar is a single line; tap → full-width editor + keyboard.
- Long-press back → history menu (if history exists).

### Tablet

```
┌─────────────┬──────────────────────────┐
│  tabs rail  │  [ ←  →   address    ⋮ ] │
│  (240–320)  │                          │
│             │       page viewport      │
│             │                          │
│             │  (optional split later)  │
└─────────────┴──────────────────────────┘
```

- Leading tab rail (list of tabs) when width ≥ 834pt (iOS) / expanded width (Android).
- Toolbar stays top; no bottom bar required on tablet.
- Portrait tablet may collapse rail to phone-style tabs sheet under 834pt.

## 4. Metrics (logical pixels / points)

| Token | Value |
| --- | --- |
| `space.xs` | 4 |
| `space.sm` | 8 |
| `space.md` | 12 |
| `space.lg` | 16 |
| `space.xl` | 24 |
| `toolbar.height` | 56 |
| `addressBar.height` | 44 |
| `hit.min` | 44 (Apple HIG / Material) |
| `corner.md` | 12 |
| `divider` | 1 hairline |
| `tabRail.width.min` | 240 |
| `tabRail.width.max` | 320 |

Respect **Dynamic Type / font scale** to at least accessibility Large. Chrome
text must not clip. Icons stay 22–24pt with 44pt hit targets.

## 5. Color and theme

**Default theme is Open Clank** — the desktop color theme
(`UI/Qt/Theme.cpp` `open_clank_*`, `UI/Qt/OpenClankAccents.h`,
`WebView::ColorTheme::OpenClank` is the desktop default). Mobile chrome must
look like the same browser on a small screen, not a generic platform kit.

- Follow system light/dark **within** the Open Clank palette (cream chrome /
  charcoal chrome). No hard-coded pure black page chrome in light mode.
- Accent (Open Clank gold, same in light and dark): `#f6be48`.
  Focus rings, selection, load progress, selected tabs use this.
- Chrome surfaces (from desktop):
  - Light: strip/sidebar `#f3eedb`, toolbar/field `#fff9e7`, text `#17202a`,
    muted `#555a62`, divider `#d6d1c2`, page `#f3eedb`
  - Dark: strip/sidebar `#191a1e` / `#202227`, toolbar `#25272c`, field `#2b2e34`,
    text `#fff4d6`, muted `#c4c0b4`, divider `#555a62`, page `#191a1e`
- Open Clank brand band: 4pt stripe under the address field (phone) or under
  the top toolbar (tablet). Segments left→right: gold `#f6be48` 82%,
  cyan `#62c7e8` 6%, green `#a8de53` 6%, coral `#ff776e` 6%, pink `#ed6ab0` 4%
  (same as desktop `OpenClankBrandBand`).
- Tab / stack colors (`open_clank_accents`, 1-based stack id):
  `#f6be48`, `#62c7e8`, `#a8de53`, `#ff776e`, `#ed6ab0`.
- Selected tab: gold edge (`#f6be48`) on toolbar fill (desktop `active_tab_edge`).
- Page content colors are the website’s. Chrome does **not** use iOS `Material`
  or Material3 surfaces — it uses the Open Clank tokens above.
- The old cyan pair `#00B4D8` / `#48CAE4` is retired as the mobile default.

## 6. Motion

- Tab open/close: 200ms ease-out. No bounce on Android (Material spec).
- Page load progress: thin 2pt bar under the address field, indeterminate
  until first paint, then progress.
- Sheets: standard platform detents (iOS `medium/large`; Android bottom sheet).

## 7. Engine protocol (binding)

UI never talks to LibWebView types directly from Swift/Kotlin. It talks to
`GribbleEngine` (C API) — see `UI/Mobile/Shared/GribbleEngine.h`.

Required callbacks into UI:

- `on_title_changed`
- `on_url_changed`
- `on_load_progress`
- `on_load_finished` / `on_load_failed`
- `on_favicon`
- `on_history_changed` (can_back / can_forward)
- `on_tabs_changed` (list snapshot)
- `on_page_message` (JS alert / console for v1 diagnostics)

Required UI → engine commands:

- `load(url)`, `reload`, `stop`, `back`, `forward`
- `new_tab`, `close_tab`, `select_tab`, `tab_count`
- `find_in_page(query)` / `find_next`
- `set_desktop_mode(bool)`
- `set_content_blocking(bool)`

v1 engine may be a **stub** that paints a placeholder page. The UI must build
and run against the stub with zero layout regressions; swapping in the real
LibWebView-backed engine must not require UI rewrites.

## 8. Accessibility (non-negotiable)

- Every control: accessible label + hint where the icon is ambiguous.
- VoiceOver / TalkBack order: toolbar → address → page → bottom/rail.
- Focus rings on external keyboard.
- No color-only state (loading, error, selected tab).

## 9. What “done” means for a UI slice

- Phone **and** tablet layouts implemented (not a stretched phone UI).
- Light **and** dark.
- Portrait **and** landscape on phone; all orientations on tablet.
- Dynamic Type / font scale.
- Safe areas (notch, home indicator, taskbar).
- Engine protocol wired (stub acceptable).
- No TODO comments that hide missing behavior; list gaps in the index notes.

## 10. Out of scope for v1

- Sync / accounts
- Extensions / user scripts
- Desktop tiling / multi-pane page split
- Desktop tab-stack strip presentations (second-row TwoLevel, accordion, compact popup) — mobile uses section lists instead
- Mouse gestures / radial menu
- Translation
- Picture-in-picture
- Full settings parity with desktop

Comic Clank chrome type and tab stacks **are** in v1 (desktop parity).
