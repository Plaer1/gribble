"""Stage Gribble's renderer in the Android Gradle source set layout."""
from pathlib import Path
import json
import re
from shutil import copyfile, rmtree
from sys import argv
from struct import pack
from zipfile import ZIP_DEFLATED, ZipFile

# Same GRBEMJ01 index as Meta/build-notomoji-assets.py and LibWebCommon.
# Sort filenames exactly like web/build.mjs so a seed selects the same WebP.
def local_kitchen_pack(folder):
    images = sorted(folder.glob("*.webp"))
    if not 1 <= len(images) <= 200_000:
        raise ValueError("Missing or oversized Emoji Kitchen set")
    index = bytearray(pack("<8sI", b"GRBEMJ01", len(images)))
    payload = bytearray()
    for file in images:
        if not 12 <= file.stat().st_size <= 256 * 1024:
            raise ValueError(f"Invalid Kitchen sprite size: {file}")
        data = file.read_bytes()
        if data[:4] != b"RIFF" or data[8:12] != b"WEBP":
            raise ValueError(f"Invalid Kitchen WebP: {file}")
        payload.extend(data)
        if len(payload) > 800 * 1024 * 1024:
            raise ValueError("Oversized Kitchen payload")
        index.extend(pack("<I", len(payload)))
    return index + payload


# Keep the desktop field's own commit closure (including active theme drafts).
# Fail on markup drift instead of packaging partially wired settings.
def android_theme_fields(source):
    start = b'} else if (type === "color") {'
    end = b'} else if (type === "patterns") {'
    if source.count(start) != 1 or source.count(end) != 1:
        raise ValueError("Cannot locate desktop Dark Reader color fields")
    first = source.index(start) + len(start)
    last = source.index(end, first)
    source = source[:first] + b"\n        input = androidColorField(definition, labelNode, fieldValue, commit);\n    " + source[last:]
    for container, group in (("presetsList", "presets"), ("profilesList", "customThemes")):
        marker = f"{container}.append(row);".encode()
        if source.count(marker) != 1:
            raise ValueError(f"Cannot locate desktop {group} rows")
        edit = "editTheme" if group == "presets" else "edit"
        source = source.replace(marker, f'androidPriority(row, "{group}", index, {edit}, cancel);\n        '.encode() + marker)
    # Desktop refreshes only the profile rows on entry. Refresh both groups
    # so preset actions cannot displace the open profile's theme draft.
    for marker, replacement in (
        (b"preset.name = updatedName;", b"row.phoneSubmitting = true;\n            preset.name = updatedName;"),
        (b"presetsList.replaceChildren();", b"const edits = pendingPresetDetails();\n    presetsList.replaceChildren();"),
        (b"presetsList.append(row);", b"restorePresetDetails(row, preset, edits);\n        presetsList.append(row);"),
    ):
        if source.count(marker) != 1:
            raise ValueError("Cannot locate desktop preset fields")
        source = source.replace(marker, replacement)
    begin = b"activeProfileIndex = index;"
    if source.count(begin) != 1:
        raise ValueError("Cannot locate site profile edit handler")
    return source.replace(begin, b"""if (!androidDetailsSaved()) return;
                activeProfileIndex = index;
                renderPresets();""")


runtime, output = map(Path, argv[1:3])
browser = argv[3:] == ["--browser"]
here = Path(__file__).parent
assets = output / "assets"
libs = output / "jniLibs" / "arm64-v8a"
for folder in (assets, libs):
    if folder.exists():
        rmtree(folder)
    folder.mkdir(parents=True)

for service in ("hub", "net", "image", "gpu", "probe", "render", "media", "audio", "video"):
    copyfile(runtime / "bin" / ("ladybird-" + service), libs / f"libladybird-{service}.so")

aliases = []
for lib in sorted((runtime / "lib").iterdir()):
    name = lib.name
    if not name.endswith(".so"):
        aliases.append(name)
        name += ".so"
    copyfile(lib, libs / name)

(assets / "aliases.txt").write_text("\n".join(aliases))
copyfile(here / "viewport.html", assets / "viewport.html")
browser_scripts = {
    f"share/Lagom/ladybird/about-pages/settings/{module}.js": f"android-{extension}.js"
    for module, extension in (("startup", "launch"), ("search", "search"), ("content", "hosts"), ("tabs", "memory"), ("blocking", "blocking"), ("permissions", "permissions"), ("privacy", "privacy"), ("languages", "languages"), ("feedback", "feedback"), ("advanced", "advanced"), ("network", "network"), ("force-dark", "force-dark"), ("appearance", "appearance"))
}
sheet = "share/Lagom/ladybird/about-pages/compact-layout.css"
with ZipFile(assets / "share.zip", "w", ZIP_DEFLATED, compresslevel=1) as resources:
    emoji = runtime / "share/Lagom/ladybird/about-pages/newtab/emoji-assets"
    artwork = emoji / "notomoji.pack"
    kitchen = emoji / "kitchen"
    fallback = browser and not artwork.is_file()
    if fallback:
        resources.writestr(artwork.relative_to(runtime).as_posix(), local_kitchen_pack(kitchen))
    # Always apply mobile adaptations to the checkout's current UI, even when
    # native services come from an older staged build. Leave binary assets alone.
    files = {file.relative_to(runtime).as_posix(): file for file in (runtime / "share").rglob("*")}
    if browser:
        browser_ui = here.resolve().parents[2] / "Base/res/ladybird"
        for source in (browser_ui / "about-pages").rglob("*"):
            if source.suffix in {".html", ".js", ".mjs", ".css"}:
                files["share/Lagom/ladybird/" + source.relative_to(browser_ui).as_posix()] = source
        for lang in ("hi", "zh-CN"):
            source = browser_ui / "locales" / f"{lang}.json"
            if source.is_file():
                files[f"share/Lagom/ladybird/locales/{source.name}"] = source
    for name, file in sorted(files.items()):
        if fallback and file.parent == kitchen and file.suffix == ".webp":
            continue
        if file.is_file():
            # Android promises local and subscribed lists cannot activate scriptlets.
            if browser and name == "share/Lagom/ladybird/content-blocking/scriptlet-resources.json":
                continue
            if browser and name == "share/Lagom/ladybird/about-pages/settings.html":
                # Keep the section ID for desktop links. The phone editor installs
                # its own action in place of the unconnected desktop mouse form.
                page = file.read_text()
                start = page.index('<div class="tab-panel" id="tab-mouse"')
                end = page.index('<div class="tab-panel" id="tab-search"', start)
                page = page[:start] + '<div class="tab-panel" id="tab-mouse" data-title="Touch"></div>\n' + page[end:]
                for script in ("mouse", "gestures"):
                    tag = f'<script src="resource://ladybird/about-pages/settings/{script}.js" type="module"></script>'
                    if page.count(tag) != 1:
                        raise ValueError(f"Cannot locate {script} loader")
                    page = page.replace(tag, "")
                page = page.replace('role="tab">Mouse</button>', 'role="tab">Touch</button>')
                page = page.replace("Gestures and radial menus", "Long press and context menu")
                page = page.replace("POST: use an HTTP(S) action URL.", "POST requires an HTTPS action URL.")
                resources.writestr(name, page)
                continue
            if browser and name == "share/Lagom/ladybird/about-pages/browser-background.js":
                # Reapply the theme base as well as the effect palette on a live
                # Android night-mode transition. Reconcile reuses the renderer.
                module = file.read_bytes()
                marker = b"if (renderer) renderer.updatePreferences(currentConfiguration());"
                if module.count(marker) != 1:
                    raise ValueError("Cannot locate the browser background theme listener")
                resources.writestr(name, module.replace(marker, b"if (!disposed) void reconcile();"))
                continue
            if browser and name in browser_scripts:
                module = file.read_bytes()
                if name.endswith("/privacy.js"):
                    module += b"\n" + (here / "android-controls.js").read_bytes()
                    module += b"\n" + (here / "android-startup.js").read_bytes()
                    module += b"\n" + (here / "android-dashboard.js").read_bytes()
                    module += b"\n" + (here / "android-engine.js").read_bytes()
                if name.endswith("/appearance.js"):
                    toggle = b'newTabBackgroundAdvancedControls.addEventListener("toggle", () => {'
                    if module.count(toggle) != 1:
                        raise ValueError("Cannot locate the pattern disclosure")
                    module = module.replace(toggle, toggle + b"""
    if (newTabBackgroundAdvancedControls.dataset.phoneReveal) {
        delete newTabBackgroundAdvancedControls.dataset.phoneReveal;
        if (newTabBackgroundAdvancedControls.open) return;
    }""")
                    marker = b"const families = settings.availableBrowserFontFamilies;"
                    if module.count(marker) != 1:
                        raise ValueError("Cannot locate the desktop interface font selector")
                    module = module.replace(marker, b"const families = typeof androidBrowserFontFamilies === 'undefined' ? settings.availableBrowserFontFamilies : androidBrowserFontFamilies;")
                    module += b"\n" + (here / "android-preview.js").read_bytes()
                if name.endswith("/force-dark.js"):
                    module = android_theme_fields(module)
                    # Change only the settings preview. Site list actions and export keep siteContext.
                    start = module.index(b"function renderSitePolicy(result)")
                    end = module.index(b"function downloadText(", start)
                    module = module[:start] + (here / "android-policy.js").read_bytes() + module[end:]
                    for old, new in (
                        (b"evaluation.hidden = true;", b"evaluation.hidden = false;"),
                        (b"data.requestId === lastSiteRequest && data.url === siteContext",
                         b"data.requestId === lastSiteRequest && data.url === policyURL"),
                    ):
                        if module.count(old) != 1:
                            raise ValueError("Cannot locate site preview in force-dark.js")
                        module = module.replace(old, new)
                    module = module.replace(b'All four engines use native rendering; none starts an addon or page script.',
                        b'The Gribble tab renders themes natively. Regular WebView tabs need JavaScript enabled for recoloring.')
                    module = module.replace(b'Use theme background on darkened websites', b'Use browser pattern on recolored websites')
                    module = module.replace(b'Replace the solid page color with your browser pattern. Choose and enable a pattern in Browser-page backgrounds.',
                        b'Use the selected pattern in Light and Dark modes. Enabled Emoji Drift appears on recolored sites even when this is off.')
                    module = module.replace(b'Website appearance settings saved.', b'Changes ready. Tap Apply to save.')
                    module = module.replace(b'Local compatibility rules saved.', b'Rules ready. Tap Apply to save.')
                    module = module.replace('const source = DATA_STATUS.source ? ` · ${DATA_STATUS.source}` : "";'.encode(),
                        'const source = DATA_STATUS.source === "cache" ? " · Installed fixes" : " · Bundled fixes";'.encode())
                    module = module.replace(b'const statusText = formatDataStatus(DATA_STATUS);',
                        b'const statusText = androidDataStatus(DATA_STATUS);')
                    module = module.replace(b'Available with Dynamic native painting.', b'Available with Dynamic mode.')
                    module = module.replace(b'This native paint option is used by the Dynamic engine.',
                        b'This option uses the Dynamic engine.')
                if name.endswith("/network.js"):
                    # Keep the Hub loader and writer, replace per-field autosave.
                    start = module.index(b'dnsUpstream.addEventListener("change"')
                    writer = module.index(b'function updateDnsSettings()',start)
                    end = module.index(b'dnsServer.addEventListener("change"',writer)
                    module = module[:start] + module[writer:end]
                if name.endswith("/startup.js"):
                    # Keep the desktop controls, loader and Hub writer. The Android
                    # toolbar commits the form as one unit instead of on every blur.
                    marker = b'startupMode.addEventListener("change"'
                    if module.count(marker) != 1 or b'function saveStartupSettings()' not in module:
                        raise ValueError("Cannot locate startup form")
                    module = module[:module.index(marker)]
                if name.endswith("/search.js"):
                    protocols = b'["http:", "https:"].includes(url.protocol)'
                    if module.count(protocols) != 1:
                        raise ValueError("Cannot locate search URL validation")
                    module = module.replace(protocols,b'raw.startsWith("https://") && url.protocol === "https:"')
                    module = module.replace(b'HTTP(S)',b'HTTPS')
                if name.endswith("/languages.js"):
                    module = module.replace(b'tab: "browsing"', b'tab: "languages"')
                module += (here / browser_scripts[name]).read_bytes()
                if name.endswith("/force-dark.js"):
                    settings = file.parent.parent / "settings.html"
                    ids = sorted(set(re.findall(r'<label for="([a-zA-Z0-9-]+)"', settings.read_text())))
                    if "browser-ui-font-size" not in ids:
                        raise ValueError("Cannot index desktop setting names")
                    module += f"\nconst phoneStaticControls = new Set({json.dumps(ids)});\n".encode()
                    module += (here / "android-apply.js").read_bytes()
                    module += (here / "android-profiles.js").read_bytes()
                    module += (here / "android-finder.js").read_bytes()
                    module += (here / "android-schedule.js").read_bytes()
                resources.writestr(name, module)
            elif browser and name == "share/Lagom/ladybird/about-pages/settings/services.js":
                resources.writestr(name, (here / "android-services.js").read_bytes())
            elif name == sheet:
                resources.writestr(name, file.read_bytes() + (here / "settings-touch.css").read_bytes())
            else:
                resources.write(file, name)
    if browser and "share/Lagom/ladybird/pdfjs/web/viewer.html" not in resources.namelist():
        raise ValueError("Missing Gribble PDF viewer. Restage the Android runtime.")
    if browser and not browser_scripts.keys() <= set(resources.namelist()):
        raise ValueError("Missing Android settings modules")
    if sheet not in resources.namelist():
        raise ValueError("Missing desktop settings resources")
