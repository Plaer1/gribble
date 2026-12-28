// Keep one accent for the entire drag, including changes to selection handles.
(enabled => {
    const key = Symbol.for('gribble.selectionAccent');
    if (!enabled) {
        window[key]?.();
        return;
    }
    if (window[key]) return;
    const colors = ['#f6be48','#62c7e8','#a8de53','#ff776e','#ed6ab0'];
    const sheet = new CSSStyleSheet();
    let last = -1;
    let selecting = false;
    function update() {
        const field = document.activeElement;
        const active = field && typeof field.selectionStart === 'number'
            ? field.selectionStart !== field.selectionEnd
            : !document.getSelection()?.isCollapsed;
        if (!active) {
            selecting = false;
            return;
        }
        if (selecting) return;
        selecting = true;
        const n = colors.length;
        last = last < 0 ? Math.floor(Math.random() * n)
            : (last + 1 + Math.floor(Math.random() * (n - 1))) % n;
        sheet.replaceSync('::selection, *::selection { background-color: ' + colors[last] +
            ' !important; color: #16181d !important; text-shadow: none !important; }');
        if (!document.adoptedStyleSheets.includes(sheet))
            document.adoptedStyleSheets = [...document.adoptedStyleSheets, sheet];
    }
    document.addEventListener('selectionchange', update, true);
    document.addEventListener('select', update, true);
    window[key] = () => {
        document.removeEventListener('selectionchange', update, true);
        document.removeEventListener('select', update, true);
        document.adoptedStyleSheets = document.adoptedStyleSheets.filter(s => s !== sheet);
        delete window[key];
    };
    update();
})
