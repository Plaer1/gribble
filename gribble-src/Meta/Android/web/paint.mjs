import * as reader from 'darkreader';
let elements = [];
let adopted = [];
let applied;
let observer, checkTimer;
function disconnectObserver() {
    observer?.disconnect();
    observer = undefined;
    clearTimeout(checkTimer);
    checkTimer = undefined;
}
function stopWatching() {
    disconnectObserver();
    globalThis.gribblePaint.retryHint = null;
}
function cleanup() {
    applied = undefined;
    stopWatching();
    globalThis.gribblePaint.detectedDark = false;
    for (const element of elements) element.remove();
    elements = [];
    if (adopted.length) {
        document.adoptedStyleSheets = document.adoptedStyleSheets.filter(sheet => !adopted.includes(sheet));
        adopted = [];
    }
    if (reader.isEnabled()) reader.disable();
    delete document.documentElement.dataset.gribbleEngine;
}
function style(text, ignore = false) {
    const element = document.createElement('style');
    if (ignore) element.className = 'darkreader';
    element.textContent = text;
    (document.head || document.documentElement).append(element);
    elements.push(element);
    // A site may reject inline style nodes. Own only the sheets we add.
    if (!element.sheet && typeof CSSStyleSheet.prototype.replaceSync === 'function') {
        const sheet = new CSSStyleSheet();
        sheet.replaceSync(text);
        document.adoptedStyleSheets = [...document.adoptedStyleSheets, sheet];
        adopted.push(sheet);
    }
}
// Match LibWeb's detect_native_dark_theme. An unresolved site selector
// takes precedence over the generic page heuristics while the page settles.
function detectorHint(policy) {
    let pending = false;
    for (const hint of policy.detectorHints.slice(0,128)) {
        if (hint.noDarkTheme) return false;
        if (hint.systemTheme && policy.systemDark) return true;
        if (!hint.target || hint.target.length > 4096 || !hint.match?.length) continue;
        pending = true;
        let target;
        try { target = document.querySelector(hint.target); } catch { continue; }
        if (target) for (const selector of hint.match.slice(0,128)) {
            try { if (selector.length <= 4096 && target.matches(selector)) return true; } catch {}
        }
    }
    return pending ? null : undefined;
}

function nativeDark() {
    const scheme = document.querySelector('meta[name="color-scheme"]')?.content.trim().toLowerCase();
    if (scheme === 'dark' || scheme === 'only dark') return true;
    if (scheme === 'light' || scheme === 'only light') return false;
    if (document.documentElement.matches('.dark,[data-theme="dark" i]') || document.body?.classList.contains('dark')) return true;

    let sample;
    const parse = color => {
        if (/^rgba?\(/.test(color)) return color.match(/[\d.]+/g).map(Number);
        // color(), lab() and oklch() do not serialize in byte-valued RGB.
        // Ask this WebView for the sRGB result, including authored alpha.
        if (!sample) {
            const canvas = document.createElement("canvas");
            canvas.width = canvas.height = 1;
            sample = canvas.getContext("2d", {willReadFrequently: true});
        }
        if (!sample) return [0,0,0,0];
        sample.clearRect(0,0,1,1);
        sample.fillStyle = color;
        sample.fillRect(0,0,1,1);
        const [r,g,b,a] = sample.getImageData(0,0,1,1).data;
        return [r,g,b,a/255];
    };
    const light = rgb => (.2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2])/255;
    const over = (rgb,base) => base + (rgb[3] ?? 1)*(light(rgb)-base);
    const root = getComputedStyle(document.documentElement);
    const first = parse(root.backgroundColor);
    const second = document.body ? parse(getComputedStyle(document.body).backgroundColor) : [0,0,0,0];
    if (first[3] === 0 && second[3] === 0) return light(parse(root.color)) > .5;
    return over(second,over(first,1)) < .5;
}
globalThis.gribblePaint = (policy, background) => {
    // Commit, finish and same-document navigation may land on identical rules.
    // Leave the reader, its observers and the running animation intact in that case.
    const key = policy.enabled ? JSON.stringify([policy, background]) : undefined;
    if (key && key === applied && document.documentElement.dataset.gribbleEngine === policy.engine &&
        elements.every(element => element.isConnected) &&
        adopted.every(sheet => document.adoptedStyleSheets.includes(sheet)) &&
        (policy.engine !== 'dynamicTheme' || reader.isEnabled())) return background;
    cleanup();
    if (!policy.enabled) return;
    if (policy.shouldDetectDarkTheme) {
        const hint = detectorHint(policy);
        if (hint === true || (hint === undefined && nativeDark())) {
            globalThis.gribblePaint.detectedDark = true;
            return;
        }
        if (hint === null) {
            // Start after the initial paint. A quiet page must not spend its
            // detector budget while waiting for the site's own theme switch.
            globalThis.gribblePaint.retryHint = signal => {
                disconnectObserver();
                const address = location.href;
                let remaining = 31;
                function check() {
                    checkTimer = undefined;
                    if (location.href !== address) {
                        stopWatching();
                    } else if (detectorHint(policy) === true) {
                        cleanup();
                        globalThis.gribblePaint.detectedDark = true;
                    } else if (--remaining === 0) {
                        stopWatching();
                    } else return;
                    console.debug(signal);
                }
                observer = new MutationObserver(() => {
                    if (checkTimer === undefined) checkTimer = setTimeout(check, 150);
                });
                observer.observe(document, {subtree:true, childList:true, attributes:true});
                // Cover changes between the initial paint and observer registration.
                if (detectorHint(policy) === true) check();
                return true;
            };
        }
    }
    const theme = policy.theme;
    if (policy.engine === 'dynamicTheme') {
        reader.enable(theme, {invert:policy.invert,ignoreInlineStyle:policy.ignoreInlineStyle,
            ignoreImageAnalysis:policy.ignoreImageAnalysis,ignoreCSSUrl:policy.ignoreCSSURL});
    }
    if (policy.svgFilters?.length) {
        const svg = name => document.createElementNS('http://www.w3.org/2000/svg',name);
        const root = svg('svg');
        root.style.cssText = 'position:fixed;width:0;height:0;pointer-events:none';
        for (const descriptor of policy.svgFilters) {
            const filter = svg('filter');
            filter.id = descriptor.id;
            filter.setAttribute('color-interpolation-filters','sRGB');
            const matrix = svg('feColorMatrix');
            matrix.setAttribute('type','matrix');
            matrix.setAttribute('values',descriptor.matrix.join(' '));
            filter.append(matrix);
            root.append(filter);
        }
        document.documentElement.append(root);
        elements.push(root);
    }
    if (policy.stylesheet) style(policy.stylesheet);
    // The browser paints artwork underneath this WebView. Keep it outside
    // the page's filter, stacking contexts, scripts and scrollable content.
    if (background) {
        // WebView's dynamic engine has already mapped the palette. Filter
        // engines instead need white as input to their whole-page transform.
        const base = ['cssFilter','svgFilter'].includes(policy.engine) ? '#ffffff' :
            (theme.mode === 1 ? theme.darkSchemeBackgroundColor : theme.lightSchemeBackgroundColor);
        const color = /^#[0-9a-f]{6}$/i.test(base) ? base : (theme.mode === 1 ? '#191a1e' : '#f3eedb');
        // SPA roots can cover the entire transparent document. Only clear
        // the shell fill, leaving images, dialogs and reading panels alone.
        const shell = ':is(#root, #app, #__next, #__nuxt, #react-root, #application, app-root, .app-shell, .app-root, [data-reactroot])';
        style(`@layer darkreader {
            @media screen { html:root, html:root > body,
                html:root > body > ${shell}:not([role]),
                html:root > body > ${shell} > ${shell}:not([role]),
                html:root > body > div:only-of-type:not([role]):has(> main, > [role="main"]) {
                    background-color:transparent!important
                }
                html:root { --gribble-appearance-background:${color}!important } }
            ${policy.panelCSS || ''}
        }`,true);
    }
    document.documentElement.dataset.gribbleEngine = policy.engine;
    applied = key;
    return background;
};
