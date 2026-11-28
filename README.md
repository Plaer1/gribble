# Gribble

![gribble — a power browser for the everyuser](gribble-src/Documentation/Images/gribble-banner.png)

Gribble is a fork of [Ladybird](https://ladybird.org) with tab stacks, a configurable new-tab page, and built-in tools for customizing sites.

**Alpha 1 is available. Alpha 1.01 is coming soon with quality-of-life refinements.**

[Tab stacks](#tab-stacks) · [Download](#download) · [Features](#features) · [Build from source](#build-from-source) · [Report an issue](https://github.com/Plaer1/gribble/issues)

## Tab stacks

Keep related tabs together in named, colored stacks. Give the active stack its own row, expand stacks inline, or open them from a compact list. Open a bookmark folder as a stack to pick up a set of related pages at once.

![Two named tab stacks in Gribble, with the active stack’s tabs in a second row](gribble-src/Documentation/Images/gribble-features/tab-stacks.webp)

## Download

Alpha 1 installers are available for Linux (x86-64), macOS (Apple silicon), and Windows 11 (x64). Choose the regular installer for the Emoji Drift artwork or the smaller `-without-emojis` edition to use system emoji. The artwork pack is also available separately. [Download Alpha 1](https://github.com/Plaer1/gribble/releases/tag/v0.1.0-dogfood-cf33688a6be)

## Features

### New tab and appearance

Arrange widgets for notes, the clock, weather, and browser resources. Use your own favorites or a bookmark folder. Change the theme, toolbar, and background, or turn on reduced motion.

![The new-tab dashboard with favorite sites, widgets, and the Emoji Drift background](gribble-src/Documentation/Images/gribble-features/start-page.webp)

### Tabs and windows

View pages side by side, put background tabs to sleep, or restore windows and tabs from the previous session. Choose where tabs align and how wide they can grow.

![Tabs and startup settings with tab layout controls and the Emoji Drift background](gribble-src/Documentation/Images/gribble-features/tab-settings.webp)

### Site controls and content blocking

Choose which filter lists to use, add your own rules, and update lists independently of the browser. Set permissions, autoplay, and forced dark mode per site.

![Content blocking settings showing filter list subscriptions and update controls](gribble-src/Documentation/Images/gribble-features/content-blocking.webp)

### User scripts and styles

Install, edit, and organize user scripts and CSS in the browser. Toggle them for individual sites from the address bar.

![The built-in manager showing an installed userscript and controls for creating and importing scripts and styles](gribble-src/Documentation/Images/gribble-features/customizations.webp)

### Magic Box and mouse gestures

Press `F2` to find browser commands, open tabs, bookmarks, and history. Draw a mouse gesture to run a saved command or edit its path in Mouse settings.

![Magic Box showing results for tab commands](gribble-src/Documentation/Images/gribble-features/magic-box.webp)

![Mouse settings showing the gesture list and path editor](gribble-src/Documentation/Images/gribble-features/mouse-gestures.webp)

### Radial menu

Work in progress. In Combined mouse mode, a right-click tap opens the regular menu, a stationary hold opens the radial menu, and a drag runs a gesture.

![The radial shortcut menu opened over a page](gribble-src/Documentation/Images/gribble-features/radial-menu.webp)

## Build from source

The source tree is in [`gribble-src/`](gribble-src/). [Build instructions](gribble-src/Documentation/BuildInstructionsLadybird.md) · [Contributing](gribble-src/CONTRIBUTING.md)

Gribble builds on the work of the Ladybird and SerenityOS contributors. [BSD 2-Clause license](gribble-src/LICENSE)
