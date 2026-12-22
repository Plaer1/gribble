{
    const note = document.createElement("p");
    note.className = "description";
    note.textContent = uiText("New lookups in regular and no-history Gribble tabs use this setting. WebView and Android services keep their own settings.");
    dnsUpstream.closest(".card-group").before(note);
    dnsPort.inputMode = "numeric";
    let dirty = false;
    let revision = 0;
    let pending;

    function validHost(host) {
        if (!host || host.length > 254) return false;
        if (host.includes(":")) {
            if (!/^[0-9a-f:.]+$/i.test(host)) return false;
            try { new URL("https://[" + host + "]/"); return true; }
            catch { return false; }
        }
        if (/^[0-9.]+$/.test(host)) {
            const parts = host.split(".");
            return parts.length === 4 && parts.every(n => /^(0|[1-9][0-9]{0,2})$/.test(n) && Number(n) <= 255);
        }
        const name = host.replace(/\.$/, "");
        return name.length <= 253 && /[a-z]/i.test(name) &&
            name.split(".").every(label => /^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$/i.test(label));
    }

    function edited(event) {
        dirty = true;
        revision++;
        customDnsSettings.classList.toggle("hidden", dnsUpstream.value !== "custom");
        if (event.target === dnsType && dnsPort.value === (dnsType.value === "tls" ? "53" : "853"))
            dnsPort.value = dnsType.value === "tls" ? "853" : "53";
        const notice = document.getElementById("phone-draft-review");
        if (notice?.phoneTarget === customDnsSettings) notice.remove();
    }
    for (const field of [dnsUpstream, dnsType, dnsPort, dnsServer, dnssecToggle]) {
        field.addEventListener("input", edited);
        field.addEventListener("change", edited);
    }

    // Unrelated settings also broadcast the whole profile.
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name !== "loadSettings") return;
        const saved = event.detail.data.dnsSettings;
        if (!saved) return;
        if (!dirty) loadSettings(event.detail.data);
        else {
            DNS_SETTINGS = saved;
            pending?.(saved);
        }
    });

    dnsUpstream.phoneCommit = async review => {
        if (!dirty) return "ready";
        const discard = () => { dirty = false; loadDnsSettings(); };
        const mode = dnsUpstream.value;
        const server = dnsServer.value.trim();
        const port = Number(dnsPort.value);
        const type = dnsType.value;
        const dnssec = DNS_SETTINGS.proxy?.resolvesAllHostnames ? !!DNS_SETTINGS.dnssec : dnssecToggle.checked;
        if (mode === "custom") {
            if (!validHost(server))
                return review(customDnsSettings, uiText("Enter a DNS hostname or IP address. Use the separate field for the port."), discard, "advanced");
            if (!/^[0-9]{1,5}$/.test(dnsPort.value) || port < 1 || port > 65535)
                return review(customDnsSettings, uiText("Enter a DNS port from 1 to 65535."), discard, "advanced");
            dnsServer.value = server;
        }
        const matches = saved => saved.mode === mode && (mode === "system" ||
            (saved.server === server && saved.type === type && saved.port === port && saved.dnssec === dnssec));
        if (matches(DNS_SETTINGS)) {
            dirty = false;
            return "ready";
        }
        const submitted = revision;
        return new Promise(resolve => {
            const timer = setTimeout(() => { pending = null; resolve("busy"); }, 2200);
            pending = saved => {
                if (!matches(saved)) return;
                clearTimeout(timer);
                pending = null;
                dirty = revision !== submitted;
                resolve(dirty ? "busy" : "ready");
            };
            if (mode === "system") ladybird.sendMessage("setDNSSettings", { mode });
            else updateDnsSettings();
        });
    };
}
