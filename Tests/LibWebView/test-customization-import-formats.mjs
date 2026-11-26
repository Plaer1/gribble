import assert from "node:assert/strict";
import { deflateRawSync } from "node:zlib";
import { crc32, parseCustomizationImport } from "../../Base/res/ladybird/about-pages/customization-import.js";

const encoder = new TextEncoder();
const text = value => encoder.encode(typeof value === "string" ? value : JSON.stringify(value));

function zip(entries, method = 8) {
    const localParts = [];
    const centralParts = [];
    let localOffset = 0;
    for (const [name, rawValue] of entries) {
        const nameBytes = text(name);
        const raw = rawValue instanceof Uint8Array ? rawValue : text(rawValue);
        const compressed = method === 8 ? new Uint8Array(deflateRawSync(raw)) : raw;
        const crc = crc32(raw);
        const local = new Uint8Array(30 + nameBytes.length + compressed.length);
        const localView = new DataView(local.buffer);
        localView.setUint32(0, 0x04034b50, true);
        localView.setUint16(4, 20, true);
        localView.setUint16(6, 0x0800, true);
        localView.setUint16(8, method, true);
        localView.setUint32(14, crc, true);
        localView.setUint32(18, compressed.length, true);
        localView.setUint32(22, raw.length, true);
        localView.setUint16(26, nameBytes.length, true);
        local.set(nameBytes, 30);
        local.set(compressed, 30 + nameBytes.length);
        localParts.push(local);

        const central = new Uint8Array(46 + nameBytes.length);
        const centralView = new DataView(central.buffer);
        centralView.setUint32(0, 0x02014b50, true);
        centralView.setUint16(4, 20, true);
        centralView.setUint16(6, 20, true);
        centralView.setUint16(8, 0x0800, true);
        centralView.setUint16(10, method, true);
        centralView.setUint32(16, crc, true);
        centralView.setUint32(20, compressed.length, true);
        centralView.setUint32(24, raw.length, true);
        centralView.setUint16(28, nameBytes.length, true);
        centralView.setUint32(42, localOffset, true);
        central.set(nameBytes, 46);
        centralParts.push(central);
        localOffset += local.length;
    }
    const directorySize = centralParts.reduce((sum, part) => sum + part.length, 0);
    const eocd = new Uint8Array(22);
    const endView = new DataView(eocd.buffer);
    endView.setUint32(0, 0x06054b50, true);
    endView.setUint16(8, entries.length, true);
    endView.setUint16(10, entries.length, true);
    endView.setUint32(12, directorySize, true);
    endView.setUint32(16, localOffset, true);
    const all = [...localParts, ...centralParts, eocd];
    const result = new Uint8Array(all.reduce((sum, part) => sum + part.length, 0));
    let offset = 0;
    for (const part of all) { result.set(part, offset); offset += part.length; }
    return result;
}

function source(name, namespace = "fixture") {
    return `// ==UserScript==\n// @name ${name}\n// @namespace ${namespace}\n// @version 1.2\n// @match https://example.test/*\n// ==/UserScript==\nvoid 0;\n`;
}

const stylus = await parseCustomizationImport("stylus-export.json", text([
    { order: 17, settings: { editor: "dark" } },
    {
        name: "Scoped Stylus style",
        version: "2.1",
        enabled: false,
        order: 4,
        sections: [{ code: "body { color: #123456; }", domains: ["example.test"], urls: [], urlPrefixes: [], regexps: [] }],
        usercssData: { vars: {
            accent: { value: "#123456" },
            scale: { value: 2.3 },
            opacity: { value: 0.65 },
            checkbox: { value: "1" },
            useDefault: { value: null },
        } },
    },
]));
assert.equal(stylus.format, "Stylus");
assert.equal(stylus.records[0].kind, "style");
assert.equal(stylus.records[0].enabled, false);
assert.equal(stylus.records[0].order, 4);
assert.match(stylus.records[0].source, /@-moz-document domain\("example\.test"\)/);
assert.deepEqual(JSON.parse(stylus.records[0].variables), { accent: "#123456", scale: "2.3", opacity: "0.65", checkbox: "1" });
assert.ok(stylus.warnings.some(value => value.includes("global")));
const singleStylus = await parseCustomizationImport("one-style.json", text([
    { name: "Single style", sourceCode: "body { color: red; }", sections: [{ code: "body { color: red; }" }] },
]));
assert.equal(singleStylus.records.length, 1);
assert.match(singleStylus.records[0].source, /body \{ color: red; \}/);
const noSettingsStylus = await parseCustomizationImport("two-styles.json", text([
    { name: "First style", sections: [{ code: "body { color: blue; }" }] },
    { name: "Second style", sections: [{ code: "body { color: green; }" }] },
]));
assert.deepEqual(noSettingsStylus.records.map(record => record.source.includes("First style") || record.source.includes("body { color: blue; }") ? "first" : "second"), ["first", "second"]);
const unsupportedStylusScope = await parseCustomizationImport("unsupported-scope.json", text([
    { name: "Unmapped scope", enabled: true, sections: [{ code: "body { color: black; }", excludeMatches: ["https://blocked.example/*"] }] },
]));
assert.equal(unsupportedStylusScope.records[0].enabled, false);
assert.ok(unsupportedStylusScope.records[0].importWarnings.some(value => value.includes("disabled to avoid widening")));

const vmSource = source("VM preserved", "vm.fixture");
const vmUri = "vm.fixture-0aVM-20preserved-0a";
const vmArchive = zip([
    ["VM preserved.user.js", vmSource],
    ["violentmonkey", {
        scripts: {
            "VM preserved": { config: { enabled: 1 }, position: 9, custom: {} },
            "VM narrowed": { config: { enabled: 1 }, position: 2, custom: { match: ["https://narrow.example/*"] } },
            "VM disabled original": { config: { enabled: 1 }, position: 3, custom: { origMatch: false } },
            "VM no custom": { config: { enabled: 1 }, position: 4 },
        },
        values: { [vmUri]: { count: "n7", enabled: "btrue", settings: 'o{"mode":"compact"}' } },
        settings: { exportValues: true, someGlobalSetting: true },
    }],
    ["VM narrowed.user.js", source("VM narrowed", "vm.fixture")],
    ["VM disabled original.user.js", source("VM disabled original", "vm.fixture")],
    ["VM no custom.user.js", source("VM no custom", "vm.fixture")],
    ["VM no metadata.user.js", source("VM no metadata", "vm.fixture")],
    ["icons/icon.png", new Uint8Array([1, 2, 3])],
]);
const vmResult = await parseCustomizationImport("violentmonkey.zip", vmArchive, { inflateRaw: async bytes => new Uint8Array((await import("node:zlib")).inflateRawSync(bytes)) });
assert.equal(vmResult.format, "Violentmonkey");
assert.equal(vmResult.records.length, 5);
const vmPreserved = vmResult.records.find(record => record.source.includes("VM preserved"));
assert.equal(vmPreserved.enabled, true);
assert.equal(vmPreserved.order, 9);
assert.deepEqual(Object.fromEntries(Object.entries(vmPreserved.values).map(([key, value]) => [key, JSON.parse(value)])), { count: 7, enabled: true, settings: { mode: "compact" } });
const vmNarrowed = vmResult.records.find(record => record.source.includes("VM narrowed"));
assert.equal(vmNarrowed.enabled, false);
assert.ok(vmNarrowed.importWarnings.some(value => value.includes("match overrides")));
const vmOriginalScopeChanged = vmResult.records.find(record => record.source.includes("VM disabled original"));
assert.equal(vmOriginalScopeChanged.enabled, false);
assert.ok(vmOriginalScopeChanged.importWarnings.some(value => value.includes("match overrides")));
assert.equal(vmResult.records.find(record => record.source.includes("VM no custom")).enabled, true);
assert.equal(vmResult.records.find(record => record.source.includes("VM no metadata")).enabled, true);
assert.ok(vmResult.warnings.some(value => value.includes("global settings")));
assert.ok(vmResult.warnings.some(value => value.includes("Supplemental archive files")));

const blockVMSource = `/* ==UserScript==
 * @name Block header
 * @namespace vm.fixture
 * @require https://example.test/dependency.js
 * ==/UserScript==
 */
void 0;
`;
const blockVM = await parseCustomizationImport("violentmonkey.zip", zip([
    ["Block header.user.js", blockVMSource],
    ["violentmonkey", {
        scripts: { "Block header": { config: { enabled: 1 }, custom: {} } },
        values: { "vm.fixture-0aBlock-20header-0a": { count: "n7" } },
    }],
]));
assert.equal(blockVM.records[0].enabled, false);
assert.ok(blockVM.records[0].importWarnings.some(value => value.includes("External @require")));
assert.equal(JSON.parse(blockVM.records[0].values.count), 7);

const tmResult = await parseCustomizationImport("tm.zip", zip([
    ["TM demo.user.js", source("TM demo", "tm.fixture")],
    ["TM demo.options.json", { meta: { file_url: "https://example.test/tm.user.js" }, settings: { enabled: false, position: 12 }, options: { override: {} } }],
    ["TM demo.storage.json", { ts: 7, data: { color: "sblue", count: "n3" } }],
    ["TM gated.user.js", source("TM gated", "tm.fixture")],
    ["TM gated.options.json", { meta: {}, settings: { enabled: true }, options: { override: { matches: true, use_matches: [] } } }],
    ["TM merged.user.js", source("TM merged", "tm.fixture")],
    ["TM merged.options.json", { meta: {}, settings: { enabled: true }, options: { override: { merge_includes: false } } }],
]));
assert.equal(tmResult.format, "Tampermonkey");
assert.equal(tmResult.records[0].enabled, false);
assert.equal(tmResult.records[0].order, 12);
assert.deepEqual(Object.fromEntries(Object.entries(tmResult.records[0].values).map(([key, value]) => [key, JSON.parse(value)])), { color: "blue", count: 3 });
assert.equal(tmResult.records.find(record => record.source.includes("TM gated")).enabled, false);
assert.equal(tmResult.records.find(record => record.source.includes("TM merged")).enabled, false);

const gmResult = await parseCustomizationImport("gm.zip", zip([
    ["GM demo/GM demo.user.js", source("GM demo", "gm.fixture")],
    ["GM demo/.gm.json", { enabled: true, downloadUrl: "https://example.test/", userIncludes: [], userExcludes: [], userMatches: [] }],
    ["GM demo/.stored.json", { color: "violet", count: 5 }],
    ["GM demo/library.js", "not extracted"],
    ["GM exclusive/GM exclusive.user.js", source("GM exclusive", "gm.fixture")],
    ["GM exclusive/.gm.json", { enabled: true, userMatchesExclusive: true, userMatches: [] }],
]));
assert.equal(gmResult.format, "Greasemonkey");
assert.equal(gmResult.records.length, 2);
assert.equal(gmResult.records[0].enabled, true);
assert.deepEqual(Object.fromEntries(Object.entries(gmResult.records[0].values).map(([key, value]) => [key, JSON.parse(value)])), { color: "violet", count: 5 });
assert.ok(gmResult.records[0].importWarnings.some(value => value.includes("update metadata")));
assert.equal(gmResult.records.find(record => record.source.includes("GM exclusive")).enabled, false);
assert.ok(gmResult.warnings.some(value => value.includes("Supplemental archive files")));

const storedZip = await parseCustomizationImport("stored.zip", zip([["one.user.js", source("Stored")]], 0));
assert.equal(storedZip.records.length, 1);
await assert.rejects(() => parseCustomizationImport("bad.zip", zip([["../escape.user.js", source("Bad")]], 0)), /unsafe or ambiguous/);
const duplicateMembers = zip([["duplicate.user.js", source("one")], ["duplicate.user.js", source("two")]], 0);
await assert.rejects(() => parseCustomizationImport("duplicate.zip", duplicateMembers), /duplicate member names/);
const corrupt = zip([["corrupt.user.js", source("CRC")]], 0);
corrupt[30 + new DataView(corrupt.buffer).getUint16(26, true)] ^= 0xff;
await assert.rejects(() => parseCustomizationImport("corrupt.zip", corrupt), /length or CRC/);
assert.equal(await parseCustomizationImport("not-stylus.json", text({ version: 1, unsupported: true })), null);
console.log("PASS: Stylus JSON sections/variables; deflated VM/TM/GM ZIP adapters; stored ZIP; metadata, typed values, scope-warning disablement, path/duplicate/CRC rejection");
