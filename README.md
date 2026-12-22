# Gribble

![gribble — alpha 0.1.1.1](gribble-src/Documentation/Images/gribble-keycaps-alpha-0.1.1.1.jpg)

Gribble is a [Ladybird](https://ladybird.org/) fork with tab stacks, tiled pages, mouse gestures, and built-in tools for customizing websites.

**[Download Gribble 0.1.1.1](https://github.com/Plaer1/gribble/releases/tag/v0.1.1.1)** for Windows x64, Linux x86-64, macOS (Apple silicon or Intel), or Android 15+ (ARM64).

Regular builds include Emoji Drift artwork. Choose `-without-emojis` for a smaller download that uses system emoji. The release also includes the standalone pack and SHA-256 checksums.

On [Android](gribble-src/Meta/Android/README.md), tabs sit above the bottom address bar by default. Hold text to select it, then hold the selection for more actions. The Android release uses System WebView.

[Tabs](#tab-stacks) · [Appearance](#new-tab-and-appearance) · [Site tools](#site-tools) · [Screenshots](#screenshots) · [Downloads](#downloads) · [Mouse controls](#mouse-controls) · [Build](#build-from-source)

## Tab stacks

Keep related tabs in a named, colored stack. Show its tabs in a second row, expand them inline, or open a compact list. A bookmark folder can open as a stack.

![A colored stack with its own second row of tabs above the Emoji Drift dashboard](gribble-src/Documentation/Images/gribble-features/tab-stacks.webp)

### Tiled tabs

Right-click a tab and choose **Tile to the Right** or **Tile to the Bottom**. With three or more tabs selected, choose **Tile All Tabs**. Drag a divider to resize the panes. For drag-to-tile, enable **Settings → Tabs and startup → Drag and Drop Tiling**.

![Three pages sharing one browser window with draggable dividers](gribble-src/Documentation/Images/gribble-features/tiled-tabs.webp)

<details>
<summary>Tab width, alignment, sleeping tabs and session restore</summary>

Choose how wide tabs grow, where they align, and when inactive tabs sleep. Restore the previous session on startup and load background tabs when selected.

![Tabs and startup settings on the Emoji Drift background](gribble-src/Documentation/Images/gribble-features/tab-settings.webp)

</details>

## New tab and appearance

Set up a new tab with favorites, notes, a clock, or a content-blocking summary. The dashboard and browser-owned pages can share the Emoji Drift theme.

![Emoji Drift dashboard with favorite shortcuts, a clock, notes and a blocking summary](gribble-src/Documentation/Images/gribble-features/start-page.webp)

Settings opens on an icon grid. Use the top tabs to switch categories, or search across sections, including controls inside expandable panels.

![Settings overview with eleven categories arranged in four columns](gribble-src/Documentation/Images/gribble-features/settings-overview.webp)

**Websites keep their own backgrounds by default.** To use the browser pattern on eligible darkened sites, enable website dark appearance and **Use theme background on darkened websites** under **Settings → Appearance**.

![Emoji Drift enabled for browser pages, with the separate darkened-website background switch off](gribble-src/Documentation/Images/gribble-features/website-appearance.webp)

The screenshots below show the same Wikipedia page with each setting.

| Website colors (default) | Emoji Drift (opt-in) |
| --- | --- |
| ![Wikipedia with its own white background](gribble-src/Documentation/Images/gribble-features/website-background-default.webp) | ![The same Wikipedia page with dark appearance and the Emoji Drift background enabled](gribble-src/Documentation/Images/gribble-features/website-background-opt-in.webp) |

## Site tools

### Content blocking

Choose filter lists, add subscriptions or custom rules, and update lists between browser releases. Site controls also cover permissions, autoplay and appearance.

![Filter subscriptions and update controls in Content blocking settings](gribble-src/Documentation/Images/gribble-features/content-blocking.webp)

### User scripts and styles

Manage JavaScript and CSS in one library. Set where each runs and use the address-bar menu to toggle it for the current site.

![Scripts and styles library showing site scope, execution order and enable controls](gribble-src/Documentation/Images/gribble-features/customizations.webp)

## Screenshots

Choose **Take Screenshot** from the page menu. Capture the viewport, full page, a rectangle, one element, or several selected elements. Save as PNG, JPG, SVG, or a self-contained MHTML snapshot.

![Screenshot Buddy and selection controls over Example Domain](gribble-src/Documentation/Images/gribble-features/screenshot-selection.webp)

## Downloads

The toolbar shows the four most recent downloads. Expand it for up to 33, or open the full downloads page.

![Downloads popup showing three completed files and the link to all downloads](gribble-src/Documentation/Images/gribble-features/downloads.webp)

## Mouse controls

Draw a saved gesture over a page to run its command. Each stroke gets an Open Clank accent and disappears on release.

![A cyan gesture trail over Example Domain with the site's own background](gribble-src/Documentation/Images/gribble-features/mouse-gesture-example.webp)

<details>
<summary>Gesture mappings and command search</summary>

Choose a gesture and edit its path in Mouse settings. Magic Box searches commands, open tabs, bookmarks, and history.

![Gesture mappings with the Reload path selected in the editor](gribble-src/Documentation/Images/gribble-features/mouse-gestures.webp)

</details>

### Radial menu

**Work in progress.** In Combined mode, tap the right button for the usual context menu, drag for a gesture, or hold still for the radial menu. The amber bar above the pointer shows how close the menu is to opening.

![A right-button hold on Example Domain, from the amber charge bar to the open radial menu](gribble-src/Documentation/Images/gribble-features/radial-menu-example.webp)

## Build from source

The source tree is in [gribble-src](gribble-src/). [Build instructions](gribble-src/Documentation/BuildInstructionsLadybird.md) · [Contributing](gribble-src/CONTRIBUTING.md) · [Report an issue](https://github.com/Plaer1/gribble/issues)

## Acknowledgments

Gribble is led by [Plaer1](https://github.com/Plaer1) and builds on work by the Ladybird and SerenityOS contributors. SVG screenshots build on [Steren Giannini’s Ladybird fork](https://github.com/steren/ladybird/compare/be0a185a...41d5b632). [Contributor graph and counts](gribble-src/Documentation/Contributors.md) · [BSD 2-Clause license](gribble-src/LICENSE)

The selection archive implementation drew on [RFC 2557](https://www.rfc-editor.org/rfc/rfc2557), [Chromium’s MHTML implementation](https://chromium.googlesource.com/chromium/src/+/refs/heads/main/third_party/blink/renderer/platform/mhtml/mhtml_archive.cc) and [SingleFile’s selection workflow](https://github.com/gildas-lormeau/SingleFile).
