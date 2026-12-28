// Run in the top document only. Keep the keys here until the browser requests them.
(signal, generic) => {
    globalThis.gribbleCosmetics?.stop();
    const classes = new Set(), ids = new Set();
    let timer, observer;
    const full = () => classes.size >= 2000 && ids.size >= 1500;
    function collect(el) {
        if (el.id && el.id.length < 128 && ids.size < 1500) ids.add(el.id);
        for (const c of el.classList) {
            if (classes.size >= 2000) break;
            if (c.length < 128) classes.add(c);
        }
    }
    function changed(records) {
        const before = classes.size + ids.size;
        let budget = 6000;
        for (const record of records) {
            if (--budget < 0 || full()) break;
            if (record.type === 'attributes') {
                collect(record.target);
                continue;
            }
            for (const node of record.addedNodes) {
                if (--budget < 0 || full()) break;
                if (node.nodeType !== Node.ELEMENT_NODE) continue;
                collect(node);
                const children = node.getElementsByTagName('*');
                for (let i = 0; i < children.length && --budget >= 0 && !full(); ++i)
                    collect(children[i]);
            }
        }
        if (full()) observer.disconnect();
        if (before !== classes.size + ids.size && !timer)
            timer = setTimeout(() => { timer = null; console.debug(signal); }, 220);
    }
    if (generic) {
        const all = document.getElementsByTagName('*');
        for (let i = 0; i < Math.min(6000, all.length) && !full(); ++i) collect(all[i]);
        observer = new MutationObserver(changed);
        if (!full()) observer.observe(document, {subtree:true, childList:true, attributes:true, attributeFilter:['class','id']});
    }
    globalThis.gribbleCosmetics = {
        signal,
        keys: () => [[...classes].join('\n'), [...ids].join('\n')],
        stop() {
            this.stopProcedural?.();
            observer?.disconnect();
            clearTimeout(timer);
            delete globalThis.gribbleCosmetics;
        }
    };
    return globalThis.gribbleCosmetics.keys();
}
