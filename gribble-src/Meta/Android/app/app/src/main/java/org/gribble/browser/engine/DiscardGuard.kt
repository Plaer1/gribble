package org.gribble.browser.engine

// Read only a boolean. Fail closed on unreadable frames, active editors,
// pending input or media. WebView cannot report all Web Audio or JS-only state.
internal const val CAN_UNLOAD = """(function safe(doc) {
    if (!doc || doc.readyState !== 'complete' || doc.designMode === 'on') return false;
    for (const element of doc.querySelectorAll('input,textarea,select,[contenteditable],audio,video,iframe,frame,object,embed')) {
        if (element.isContentEditable) return false;
        switch (element.tagName) {
            case 'INPUT':
                if (element.type === 'file' && element.files.length) return false;
                if (element.checked !== element.defaultChecked || element.indeterminate) return false;
                if (element.value !== element.defaultValue) return false;
                break;
            case 'TEXTAREA':
                if (element.value !== element.defaultValue) return false;
                break;
            case 'SELECT':
                if ([...element.options].some(o => o.selected !== o.defaultSelected)) return false;
                break;
            case 'AUDIO':
            case 'VIDEO':
                if (!element.paused && !element.ended) return false;
                break;
            case 'IFRAME':
            case 'FRAME':
                if (!safe(element.contentDocument)) return false;
                break;
            case 'OBJECT':
            case 'EMBED':
                return false;
        }
    }
    return true;
})(document)"""
