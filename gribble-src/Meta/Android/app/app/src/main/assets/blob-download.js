// Blob URLs can be revoked before WebView's DownloadListener runs. Retain
// just the selected Blob until the native prompt closes, even for a detached link.
(() => {
    if (self !== top || location.protocol !== "https:" || !window.gribbleBlobDownload) return;
    const bridge = window.gribbleBlobDownload;
    const blobs = new Map();
    const create = URL.createObjectURL;
    const revoke = URL.revokeObjectURL;
    URL.createObjectURL = function (value) {
        const url = create.call(this, value);
        if (value instanceof Blob) blobs.set(url, value);
        return url;
    };
    URL.revokeObjectURL = function (url) {
        blobs.delete(String(url));
        return revoke.call(this, url);
    };

    let pending;
    function release() {
        if (pending) {
            clearTimeout(pending.timer);
            pending.abort.abort();
        }
        pending = null;
    }
    addEventListener("pagehide", release);
    // The Open Clank Files route uses session cookies. Fetch only this exact
    // same-origin export, in the page profile, when Android requests bytes.
    function filesLink(link) {
        if (link.protocol !== "https:" || link.origin !== location.origin || link.username || link.password) return false;
        return /^\/api\/files-v1\/content\/[^/]+$/.test(link.pathname) &&
            new URLSearchParams(link.search).get("purpose") === "download";
    }

    async function readFile(current, count) {
        if (!current.reader) {
            const response = await fetch(current.url, {
                credentials: "same-origin", mode: "same-origin", redirect: "error",
                cache: "no-store", signal: current.abort.signal
            });
            if (response.status !== 200 || !/^attachment\b/i.test(response.headers.get("Content-Disposition")))
                throw new Error("No file attachment");
            current.reader = response.body.getReader();
        }
        const output = new Uint8Array(count);
        let position = 0;
        while (position < count) {
            if (!current.tail?.length) {
                const part = await current.reader.read();
                if (part.done) break;
                current.tail = part.value;
            }
            const take = Math.min(count - position, current.tail.length);
            output.set(current.tail.subarray(0, take), position);
            current.tail = current.tail.subarray(take);
            position += take;
        }
        return position === count ? output.buffer : output.buffer.slice(0, position);
    }

    function offer(event) {
        if (event.defaultPrevented || event.button !== 0 || !navigator.userActivation.isActive) return;
        const link = event.composedPath().find(el => el instanceof HTMLAnchorElement);
        if (!link?.hasAttribute("download")) return;
        const blob = blobs.get(link.href);
        if (pending || (!blob && !filesLink(link))) return;
        const id = crypto.randomUUID();
        const name = link.download || (blob instanceof File && blob.name) || "download";
        const timer = setTimeout(release, 120000);
        pending = { id, blob, timer, url: link.href, abort: new AbortController() };
        try {
            bridge.postMessage(JSON.stringify({ id, name: name.slice(0, 512), size: blob?.size ?? -1 }));
            event.preventDefault();
        } catch {
            release();
        }
    }
    document.addEventListener("click", offer, true);
    const click = HTMLAnchorElement.prototype.click;
    HTMLAnchorElement.prototype.click = function () {
        if (this.isConnected || (!blobs.has(this.href) && !filesLink(this))) return click.call(this);
        this.addEventListener("click", offer);
        try { return click.call(this); }
        finally { this.removeEventListener("click", offer); }
    };

    bridge.onmessage = async event => {
        const current = pending;
        if (!current) return;
        const { id, offset, count } = JSON.parse(event.data);
        if (id !== current.id) return;
        if (!count) return release();
        clearTimeout(current.timer);
        current.timer = setTimeout(release, 30000);
        try {
            const bytes = current.blob
                ? await current.blob.slice(offset, offset + count).arrayBuffer()
                : await readFile(current, count);
            if (pending === current) bridge.postMessage(bytes.byteLength ? bytes : JSON.stringify({ id, end: true }));
        } catch {
            if (pending === current) bridge.postMessage(JSON.stringify({ id, error: true }));
        }
    };
})();
