# Gribble

![Gribble](gribble-src/Documentation/Images/gribble-keycaps-banner.jpg)

Gribble is a [Ladybird](https://ladybird.org/) fork for desktop. [Gribble for Android](gribble-src/Meta/Android/README.md) uses Android System WebView.

**[Download alpha 0.1.1.2](https://github.com/Plaer1/gribble/releases/tag/v0.1.1.2)** · Windows x64 and ARM64 · Linux x86-64 · macOS Intel and Apple silicon · Android 15+ ARM64

Regular builds include the Emoji Drift artwork. Choose `-without-emojis` for system emoji. The release also includes the artwork separately and SHA-256 checksums.

On Android, tap the tab count to search your tabs or switch between previews. Hold text to select it, then hold the selection for more actions.

## Tab stacks

Name, color and pin a stack. Open it inline, in a list or in a second tab strip.

In **Settings → Tabs**, try **Album Cover** for the tab cycler. Load background tabs immediately, when selected, or on selection once you reach a limit.

![A colored tab stack expanded into a second row above the dashboard](gribble-src/Documentation/Images/gribble-features/tab-stacks.webp)

### Tiled tabs

Right-click a tab for **Tile to the Right** or **Tile to the Bottom**. Select three or more tabs for **Tile All Tabs**. Drag the dividers to resize.

![A dashboard next to a route description and packing checklist in three resizable panes](gribble-src/Documentation/Images/gribble-features/tiled-tabs.webp)

## New tab

Pick your shortcuts and widgets. **Magic Box** searches commands, open tabs, bookmarks and history.

![Emoji Drift behind shortcuts, a clock, notes and content blocking stats](gribble-src/Documentation/Images/gribble-features/start-page.webp)

<details>
<summary>Magic Box and settings</summary>

![Magic Box matching a command above the dashboard](gribble-src/Documentation/Images/gribble-features/magic-box.webp)

![Settings search, category tabs and shortcuts to each section](gribble-src/Documentation/Images/gribble-features/settings-overview.webp)

</details>

## Website appearance

Websites keep their own backgrounds by default. To bring Emoji Drift onto pages, turn on **Use theme background on darkened websites** in **Settings → Appearance**.

| Website default | Dark mode with Emoji Drift |
| --- | --- |
| ![Wikipedia with its usual white background](gribble-src/Documentation/Images/gribble-features/website-background-default.webp) | ![Wikipedia with dark text panels over Emoji Drift](gribble-src/Documentation/Images/gribble-features/website-background-opt-in.webp) |

## Scripts and styles

Test a URL against your rules in `about:customization`. Toggle matching scripts and styles from the address bar.

![Scripts and styles library with Comic Clankify Everything, GitHub Repository File List and YouTube Windowed Fullscreen](gribble-src/Documentation/Images/gribble-features/customizations.webp)

## Content blocking

Update filter lists between browser releases. Check blocked requests, add your own rules or make an exception for one site.

![Content blocking overview with site exceptions, filter lists, dynamic rules and request log tabs](gribble-src/Documentation/Images/gribble-features/content-blocking.webp)

## Downloads

Open `about:downloads` to search the queue, pause transfers or retry failed downloads. Torrents and magnet links share the same queue. Choose save locations and transfer limits in **Settings → Downloads**.

![Downloads manager showing six sample files, their sizes, destinations and source URLs](gribble-src/Documentation/Images/gribble-features/downloads.webp)

## Screenshots

Choose **Take Screenshot** for the viewport, a full page, a rectangle or selected elements. Save as PNG, JPG, SVG or a self-contained MHTML snapshot.

![Screenshot Buddy and the selection toolbar over Example Domain](gribble-src/Documentation/Images/gribble-features/screenshot-selection.webp)

## Mouse controls

In **Combined** mode, right-click for the context menu, drag for a gesture or hold still for the radial menu.

![A mouse gesture drawn across Example Domain](gribble-src/Documentation/Images/gribble-features/mouse-gesture-example.webp)

### Radial menus · work in progress

Choose Web, Hex radial, True radial or Full true radial in **Settings → Mouse**.

| Web | Hex radial |
| --- | --- |
| ![Web menu with labeled commands branching from Buddy](gribble-src/Documentation/Images/gribble-features/radial-web.webp) | ![Hex radial menu with commands arranged in a honeycomb around Buddy](gribble-src/Documentation/Images/gribble-features/radial-hex.webp) |

## Build from source

Start in [gribble-src](gribble-src/). [Desktop build](gribble-src/Documentation/BuildInstructionsLadybird.md) · [Android build](gribble-src/Meta/Android/README.md) · [Contributing](gribble-src/CONTRIBUTING.md) · [Report an issue](https://github.com/Plaer1/gribble/issues)

## Acknowledgments

Gribble is led by [Plaer1](https://github.com/Plaer1) and builds on work by the Ladybird and SerenityOS contributors. SVG screenshots build on [Steren Giannini’s Ladybird fork](https://github.com/steren/ladybird/compare/be0a185a...41d5b632). [Contributor graph and counts](gribble-src/Documentation/Contributors.md) · [BSD 2-Clause license](gribble-src/LICENSE)

The selection archive implementation drew on [RFC 2557](https://www.rfc-editor.org/rfc/rfc2557), [Chromium’s MHTML implementation](https://chromium.googlesource.com/chromium/src/+/refs/heads/main/third_party/blink/renderer/platform/mhtml/mhtml_archive.cc) and [SingleFile’s selection workflow](https://github.com/gildas-lormeau/SingleFile).
