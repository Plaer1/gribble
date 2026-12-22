/* SPDX-License-Identifier: BSD-2-Clause */

// This parser also runs outside the browser in the standalone import tests.
const uiText = globalThis.uiText ?? ((text, ...values) => typeof text === "string" ? text : String.raw({ raw: text }, ...values));

const MAX_FILE_BYTES = 13 * 1024 * 1024;
const MAX_TOTAL_UNCOMPRESSED_BYTES = 13 * 1024 * 1024;
const MAX_ENTRY_BYTES = 8 * 1024 * 1024;
const MAX_ZIP_ENTRIES = 200;
const MAX_IMPORT_RECORDS = 50;
const decoder = new TextDecoder("utf-8", { fatal: true });

function fail(message) {
    throw new Error(message);
}

function asBytes(input) {
    if (input instanceof Uint8Array)
        return input;
    if (input instanceof ArrayBuffer)
        return new Uint8Array(input);
    fail(uiText("Import data must be a byte buffer."));
}

function readText(bytes, description) {
    try {
        return decoder.decode(bytes).replace(/^\uFEFF/, "");
    } catch {
        fail(uiText`${description} is not valid UTF-8.`);
    }
}

function parseJSON(bytes, description) {
    try {
        return JSON.parse(readText(bytes, description));
    } catch (error) {
        if (error instanceof SyntaxError)
            fail(uiText`${description} is not valid JSON.`);
        throw error;
    }
}

function safeOrder(value) {
    return Number.isSafeInteger(value) && value >= 0 && value <= 1_000_000 ? value : 0;
}

function serializedValues(value, label) {
    if (value == null)
        return undefined;
    if (typeof value !== "object" || Array.isArray(value))
        fail(uiText`${label} must be a JSON object.`);
    const entries = Object.entries(value);
    if (entries.length > 10_000)
        fail(uiText`${label} contains too many values.`);
    const result = Object.create(null);
    for (const [key, item] of entries) {
        if (!key || new TextEncoder().encode(key).byteLength > 1024)
            fail(uiText`${label} contains an invalid value key.`);
        let serialized;
        try {
            serialized = JSON.stringify(item);
        } catch {
            fail(uiText`${label} contains a value that cannot be represented as JSON.`);
        }
        if (typeof serialized !== "string" || new TextEncoder().encode(serialized).byteLength > 1024 * 1024)
            fail(uiText`${label} contains an oversized value.`);
        result[key] = serialized;
    }
    return result;
}

function userscriptHeader(source) {
    const line = source.match(/^[\t ]*\/\/[\t ]*==UserScript==([\s\S]*?)^[\t ]*\/\/[\t ]*==\/UserScript==/m);
    const open = /^[\t ]*\/\*!?[\s*]*==UserScript==[\t ]*\r?$/m.exec(source);
    if (open && (!line || open.index < line.index)) {
        const start = open.index + open[0].length;
        const close = source.indexOf("*/", start);
        if (close !== -1) {
            const body = source.slice(start, close);
            const end = /(?:^|\n)[\t ]*\*?[\t ]*==\/UserScript==\s*$/.exec(body);
            if (end)
                return body.slice(0, end.index).replace(/^[\t ]*\*?[\t ]*/gm, "");
        }
    }
    return line?.[1]?.replace(/^[\t ]*\/\/[\t ]*/gm, "") || "";
}

function vmNameUri(source) {
    const header = userscriptHeader(source);
    const readDirective = name => header.match(new RegExp(`^@${name}[\\t ]+(.+?)\\s*$`, "mi"))?.[1]?.trim() || "";
    const raw = `${readDirective("namespace")}\n${readDirective("name")}\n`;
    return raw.replace(/[-\\/:*?"<>|%\s]/g, character => `-${character.charCodeAt(0).toString(16).padStart(2, "0")}`);
}

function sourceWarnings(source) {
    const warnings = [];
    if (/^@(require|resource)[\t ]+/mi.test(userscriptHeader(source))
        || /^[\t ]*\/\/\s*@(require|resource)\s+/mi.test(source))
        warnings.push(uiText("External @require/@resource files are not imported; the script is disabled until you review this dependency warning."));
    return warnings;
}

function hasActiveOverride(value) {
    if (Array.isArray(value))
        return value.some(item => typeof item === "string" && item.trim() !== "");
    return typeof value === "string" && value.trim() !== "";
}

function hasDisabledOriginalScope(custom, keys) {
    return keys.some(key => custom[key] === false);
}

function hasTampermonkeyScopeOverrides(overrides) {
    if (!overrides || typeof overrides !== "object" || Array.isArray(overrides))
        return false;
    return ["includes", "matches", "excludes", "use_includes", "use_matches", "use_excludes"]
        .some(key => overrides[key] === true || hasActiveOverride(overrides[key]))
        || ["merge_includes", "merge_matches", "merge_excludes"].some(key => overrides[key] === false);
}

function normalizeScript({ source, enabled = true, order = 0, values, warnings = [], matchOverrides = false }) {
    if (typeof source !== "string" || !source.trim())
        fail(uiText("An imported userscript has no source code."));
    if (new TextEncoder().encode(source).byteLength > 8 * 1024 * 1024)
        fail(uiText("An imported source exceeds the 8 MiB per-item limit."));
    const dependencyWarnings = sourceWarnings(source);
    const allWarnings = [...warnings, ...dependencyWarnings];
    const record = {
        kind: "script",
        source,
        order: safeOrder(order),
        enabled: enabled !== false && !matchOverrides && dependencyWarnings.length === 0,
    };
    const safeValues = serializedValues(values, uiText("Userscript stored values"));
    if (safeValues)
        record.values = safeValues;
    if (matchOverrides) {
        allWarnings.push(uiText("External site-match overrides are not mapped exactly; this script is imported disabled to prevent a broader match."));
    }
    if (allWarnings.length)
        record.importWarnings = [...new Set(allWarnings)];
    return record;
}

function stylusStyleRecord(style, index) {
    if (!style || typeof style !== "object" || Array.isArray(style))
        fail(uiText`Stylus style ${index + 1} is not an object.`);
    let source = typeof style.sourceCode === "string" ? style.sourceCode : "";
    if (!source && Array.isArray(style.sections)) {
        if (style.sections.length > 256)
            fail(uiText`Stylus style ${index + 1} has too many sections.`);
        const rendered = [];
        for (const section of style.sections) {
            if (!section || typeof section !== "object" || typeof section.code !== "string")
                fail(uiText`Stylus style ${index + 1} has an invalid section.`);
            const conditions = [];
            for (const [key, functionName] of [["domains", "domain"], ["urls", "url"], ["urlPrefixes", "url-prefix"], ["regexps", "regexp"]]) {
                const values = section[key] ?? [];
                if (!Array.isArray(values) || values.length > 128 || values.some(value => typeof value !== "string" || value.length > 2048 || /[\u0000-\u001f]/.test(value)))
                    fail(uiText`Stylus section ${key} values are invalid or oversized.`);
                for (const value of values)
                    conditions.push(`${functionName}(${JSON.stringify(value)})`);
            }
            rendered.push(conditions.length
                ? `@-moz-document ${conditions.join(", ")} {\n${section.code}\n}`
                : section.code);
        }
        const name = typeof style.name === "string" && style.name.trim() ? style.name.trim().slice(0, 512) : `Imported Stylus style ${index + 1}`;
        const version = typeof style.version === "string" && style.version.trim() ? style.version.trim().slice(0, 128) : "1.0";
        source = `/* ==UserStyle==\n@name ${name.replace(/[\r\n]/g, " ").replaceAll("*/", "* /")}\n@namespace gribble-import\n@version ${version.replace(/[\r\n]/g, " ").replaceAll("*/", "* /")}\n==/UserStyle== */\n${rendered.join("\n\n")}\n`;
    }
    if (!source)
        fail(uiText`Stylus style ${index + 1} contains neither sourceCode nor usable sections.`);
    const unsupportedSectionScope = Array.isArray(style.sections) && style.sections.some(section =>
        section && typeof section === "object" && Object.keys(section).some(key => !["code", "domains", "urls", "urlPrefixes", "regexps"].includes(key)));
    const record = {
        kind: "style",
        source,
        order: safeOrder(style.order),
        enabled: style.enabled !== false && !unsupportedSectionScope,
    };
    const variables = style.usercssData?.vars;
    const variableWarnings = [];
    if (variables && typeof variables === "object" && !Array.isArray(variables)) {
        const overrides = Object.create(null);
        for (const [key, definition] of Object.entries(variables)) {
            const value = definition && typeof definition === "object" && Object.hasOwn(definition, "value") ? definition.value : undefined;
            if (value === null)
                continue;
            if (typeof value === "string")
                overrides[key] = value;
            else if (typeof value === "number" && Number.isFinite(value))
                overrides[key] = String(value);
            else if (value !== undefined)
                variableWarnings.push(uiText`Stylus variable ${key} has a value type that was not imported.`);
        }
        if (Object.keys(overrides).length)
            record.variables = JSON.stringify(overrides);
    }
    const known = new Set(["id", "name", "enabled", "order", "sourceCode", "sections", "usercssData", "version", "url", "updateUrl", "originalMd5"]);
    const extra = Object.keys(style).filter(key => !known.has(key));
    const ignoredSectionFields = Array.isArray(style.sections)
        ? [...new Set(style.sections.flatMap(section => section && typeof section === "object" ? Object.keys(section).filter(key => !["code", "domains", "urls", "urlPrefixes", "regexps"].includes(key)) : []))]
        : [];
    const warnings = [];
    if (extra.length)
        warnings.push(uiText`Stylus fields not represented by this manager were not imported: ${extra.slice(0, 8).join(", ")}.`);
    if (ignoredSectionFields.length)
        warnings.push(uiText`Stylus section options not represented by this manager were not imported; this style is disabled to avoid widening its site scope: ${ignoredSectionFields.slice(0, 8).join(", ")}.`);
    warnings.push(...variableWarnings);
    if (warnings.length)
        record.importWarnings = warnings;
    return record;
}

function normalizeStylusJSON(data) {
    if (!Array.isArray(data))
        return null;
    const isStyle = item => item && typeof item === "object" && !Array.isArray(item)
        && (Array.isArray(item.sections) || typeof item.sourceCode === "string");
    const styles = data.filter(isStyle);
    if (!styles.length)
        return null;
    if (styles.length > MAX_IMPORT_RECORDS)
        fail(uiText("A customization import is limited to 50 items."));
    const settingsRecord = data.find(item => item && typeof item === "object" && !Array.isArray(item)
        && !isStyle(item) && !item.id && item.settings && typeof item.settings === "object");
    const records = styles.map(stylusStyleRecord);
    const warnings = [];
    if (settingsRecord)
        warnings.push(uiText("Stylus global extension settings are not imported."));
    if (data.length - styles.length - (settingsRecord ? 1 : 0) > 0)
        warnings.push(uiText("Some entries in the Stylus export were not style records and were skipped."));
    if (settingsRecord) {
        const keys = Object.keys(settingsRecord).filter(key => !["settings", "order", "version", "prefs"].includes(key));
        if (keys.length || Object.keys(settingsRecord.settings).length)
            warnings.push(uiText("Stylus global preferences are not imported."));
    }
    return { records, warnings, format: "Stylus" };
}

async function inflateRawBounded(compressed, maximumBytes) {
    if (typeof DecompressionStream !== "function")
        fail(uiText("This browser does not support safe deflate decoding for ZIP imports. Use raw source or JSON instead."));
    let stream;
    try {
        stream = new Blob([compressed]).stream().pipeThrough(new DecompressionStream("deflate-raw"));
    } catch {
        fail(uiText("This browser cannot decode deflated ZIP entries."));
    }
    const reader = stream.getReader();
    const chunks = [];
    let total = 0;
    try {
        while (true) {
            const { done, value } = await reader.read();
            if (done)
                break;
            total += value.byteLength;
            if (total > maximumBytes) {
                await reader.cancel();
                fail(uiText("A ZIP entry expands beyond the safe import limit."));
            }
            chunks.push(value);
        }
    } finally {
        reader.releaseLock();
    }
    const output = new Uint8Array(total);
    let offset = 0;
    for (const chunk of chunks) {
        output.set(chunk, offset);
        offset += chunk.byteLength;
    }
    return output;
}

const crcTable = (() => {
    const table = new Uint32Array(256);
    for (let index = 0; index < 256; ++index) {
        let value = index;
        for (let bit = 0; bit < 8; ++bit)
            value = value & 1 ? 0xedb88320 ^ (value >>> 1) : value >>> 1;
        table[index] = value >>> 0;
    }
    return table;
})();

export function crc32(bytes) {
    let value = 0xffffffff;
    for (const byte of bytes)
        value = crcTable[(value ^ byte) & 0xff] ^ (value >>> 8);
    return (value ^ 0xffffffff) >>> 0;
}

async function parseZip(input, inflateRaw = inflateRawBounded) {
    const bytes = asBytes(input);
    if (bytes.byteLength > MAX_FILE_BYTES)
        fail(uiText("Selected ZIP exceeds the 13 MiB limit."));
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const minimum = Math.max(0, bytes.length - 65_557);
    let endOffset = -1;
    for (let offset = bytes.length - 22; offset >= minimum; --offset) {
        if (view.getUint32(offset, true) === 0x06054b50) {
            endOffset = offset;
            break;
        }
    }
    if (endOffset < 0)
        fail(uiText("ZIP end directory was not found."));
    const disk = view.getUint16(endOffset + 4, true);
    const centralDisk = view.getUint16(endOffset + 6, true);
    const diskEntries = view.getUint16(endOffset + 8, true);
    const entryCount = view.getUint16(endOffset + 10, true);
    const directorySize = view.getUint32(endOffset + 12, true);
    const directoryOffset = view.getUint32(endOffset + 16, true);
    const commentLength = view.getUint16(endOffset + 20, true);
    if (disk !== 0 || centralDisk !== 0 || diskEntries !== entryCount)
        fail(uiText("Multi-disk ZIP archives are not supported."));
    if (entryCount === 0xffff || directorySize === 0xffffffff || directoryOffset === 0xffffffff)
        fail(uiText("ZIP64 archives are not supported."));
    if (entryCount > MAX_ZIP_ENTRIES || endOffset + 22 + commentLength !== bytes.length || directoryOffset + directorySize !== endOffset)
        fail(uiText("ZIP directory bounds or entry count are invalid."));

    const entries = new Map();
    const localRanges = [];
    let cursor = directoryOffset;
    let totalExpanded = 0;
    for (let index = 0; index < entryCount; ++index) {
        if (cursor + 46 > endOffset || view.getUint32(cursor, true) !== 0x02014b50)
            fail(uiText("ZIP central directory entry is invalid."));
        const flags = view.getUint16(cursor + 8, true);
        const method = view.getUint16(cursor + 10, true);
        const expectedCrc = view.getUint32(cursor + 16, true);
        const compressedSize = view.getUint32(cursor + 20, true);
        const uncompressedSize = view.getUint32(cursor + 24, true);
        const nameLength = view.getUint16(cursor + 28, true);
        const extraLength = view.getUint16(cursor + 30, true);
        const memberCommentLength = view.getUint16(cursor + 32, true);
        const startDisk = view.getUint16(cursor + 34, true);
        const localOffset = view.getUint32(cursor + 42, true);
        const entryEnd = cursor + 46 + nameLength + extraLength + memberCommentLength;
        if (entryEnd > endOffset || startDisk !== 0 || compressedSize === 0xffffffff || uncompressedSize === 0xffffffff || localOffset === 0xffffffff)
            fail(uiText("ZIP entry bounds or ZIP64 values are invalid."));
        if ((flags & 1) !== 0)
            fail(uiText("Encrypted ZIP entries are not supported."));
        if ((flags & ~(0x0008 | 0x0800)) !== 0)
            fail(uiText("ZIP entry uses unsupported general-purpose flags."));
        if (method !== 0 && method !== 8)
            fail(uiText("ZIP compression method is not supported."));
        if (uncompressedSize > MAX_ENTRY_BYTES || compressedSize > MAX_FILE_BYTES)
            fail(uiText("A ZIP entry exceeds the safe size limit."));
        let name;
        try {
            name = decoder.decode(bytes.subarray(cursor + 46, cursor + 46 + nameLength));
        } catch {
            fail(uiText("ZIP member name is not valid UTF-8."));
        }
        if (!(flags & 0x0800) && /[^\x00-\x7f]/.test(name))
            fail(uiText("Non-ASCII ZIP names must declare UTF-8 encoding."));
        if (!name || name.startsWith("/") || name.includes("\\") || name.split("/").some(part => part === ".."))
            fail(uiText("ZIP contains an unsafe or ambiguous member name."));
        cursor = entryEnd;
        if (name.endsWith("/"))
            continue;
        if (entries.has(name))
            fail(uiText("ZIP contains duplicate member names."));
        if (localOffset + 30 > directoryOffset || view.getUint32(localOffset, true) !== 0x04034b50)
            fail(uiText("ZIP local file header is invalid."));
        const localFlags = view.getUint16(localOffset + 6, true);
        const localMethod = view.getUint16(localOffset + 8, true);
        const localNameLength = view.getUint16(localOffset + 26, true);
        const localExtraLength = view.getUint16(localOffset + 28, true);
        if (localFlags !== flags || localMethod !== method || (method === 0 && compressedSize !== uncompressedSize))
            fail(uiText("ZIP local and central entry metadata do not match."));
        const dataStart = localOffset + 30 + localNameLength + localExtraLength;
        const dataEnd = dataStart + compressedSize;
        if (dataEnd > directoryOffset || localNameLength !== nameLength)
            fail(uiText("ZIP compressed data bounds are invalid."));
        const localName = decoder.decode(bytes.subarray(localOffset + 30, localOffset + 30 + localNameLength));
        if (localName !== name)
            fail(uiText("ZIP central and local member names do not match."));
        for (const [start, end] of localRanges) {
            if (localOffset < end && dataEnd > start)
                fail(uiText("ZIP entries overlap or alias the same data."));
        }
        localRanges.push([localOffset, dataEnd]);
        const compressed = bytes.subarray(dataStart, dataEnd);
        const content = method === 0 ? new Uint8Array(compressed) : asBytes(await inflateRaw(compressed, MAX_ENTRY_BYTES));
        if (content.byteLength !== uncompressedSize || content.byteLength > MAX_ENTRY_BYTES || crc32(content) !== expectedCrc)
            fail(uiText`ZIP entry ${name} failed its length or CRC check.`);
        totalExpanded += content.byteLength;
        if (totalExpanded > MAX_TOTAL_UNCOMPRESSED_BYTES)
            fail(uiText("ZIP archive expands beyond the 13 MiB aggregate limit."));
        entries.set(name, content);
    }
    if (cursor !== endOffset)
        fail(uiText("ZIP central directory has trailing or missing entries."));
    return entries;
}

function normalizeStorage(value, label) {
    if (value == null)
        return undefined;
    if (value && typeof value === "object" && !Array.isArray(value) && value.data && typeof value.data === "object" && !Array.isArray(value.data))
        value = value.data;
    return serializedValues(value, label);
}

function decodeTypedScriptValues(values, label) {
    if (!values || typeof values !== "object" || Array.isArray(values))
        return undefined;
    const decoded = Object.create(null);
    for (const [key, raw] of Object.entries(values)) {
        if (typeof raw !== "string" || !raw.length)
            fail(uiText`${label} use an unsupported encoding.`);
        const type = raw[0];
        const payload = raw.slice(1);
        if (type === "s")
            decoded[key] = payload;
        else if (type === "n") {
            const number = Number(payload);
            if (!Number.isFinite(number)) fail(uiText`${label} include an invalid number.`);
            decoded[key] = number;
        } else if (type === "b") {
            if (payload !== "true" && payload !== "false") fail(uiText`${label} include an invalid boolean.`);
            decoded[key] = payload === "true";
        } else if (type === "o") {
            try { decoded[key] = JSON.parse(payload); } catch { fail(uiText`${label} include malformed JSON.`); }
        } else {
            fail(uiText`${label} use an unsupported value type.`);
        }
    }
    return decoded;
}

function vmOptionsFor(entries) {
    for (const [name, bytes] of entries) {
        const base = name.split("/").pop().toLowerCase();
        if (base === "violentmonkey" || base === "violentmonkey.json")
            return parseJSON(bytes, uiText("Violentmonkey manifest"));
    }
    return null;
}

function zipRecords(entries) {
    const vm = vmOptionsFor(entries);
    const vmScripts = vm?.scripts && typeof vm.scripts === "object" && !Array.isArray(vm.scripts) ? vm.scripts : {};
    const vmValues = vm?.values && typeof vm.values === "object" && !Array.isArray(vm.values) ? vm.values : {};
    const records = [];
    const warnings = [];
    const recognized = new Set();
    for (const [path, bytes] of entries) {
        if (!path.toLowerCase().endsWith(".user.js"))
            continue;
        const source = readText(bytes, uiText`${path} source`);
        const pathBase = path.slice(0, -".user.js".length);
        const filename = pathBase.split("/").pop();
        let sourceDetails = null;
        let storage = undefined;
        let externalEnabled = true;
        let order = 0;
        let matchOverrides = false;
        let itemWarnings = [];
        if (vm) {
            sourceDetails = vmScripts[filename] || vmScripts[pathBase] || null;
            if (sourceDetails) recognized.add(filename + ".user.js");
            const custom = sourceDetails?.custom && typeof sourceDetails.custom === "object" && !Array.isArray(sourceDetails.custom)
                ? sourceDetails.custom : {};
            const keys = Object.keys(custom);
            matchOverrides = keys.some(key => ["exclude", "include", "match", "excludeMatch"].includes(key)
                && hasActiveOverride(custom[key]))
                || hasDisabledOriginalScope(custom, ["origExclude", "origInclude", "origMatch", "origExcludeMatch"]);
            externalEnabled = sourceDetails?.config?.enabled !== 0;
            order = sourceDetails?.position ?? 0;
            const uri = vmNameUri(source);
            if (Object.hasOwn(vmValues, uri))
                storage = decodeTypedScriptValues(vmValues[uri], uiText("Violentmonkey stored values"));
            if (vm.settings && Object.keys(vm.settings).some(key => key !== "sync"))
                warnings.push(uiText("Violentmonkey global settings are not imported."));
            if (Object.keys(custom).some(key => !["exclude", "include", "match", "excludeMatch", "origExclude", "origInclude", "origMatch", "origExcludeMatch"].includes(key)))
                itemWarnings.push(uiText("Other Violentmonkey per-script options are not imported."));
        } else {
            const tmOptionsName = pathBase + ".options.json";
            const gmDetailsName = `${pathBase.split("/")[0]}/.gm.json`;
            const tmStorageName = pathBase + ".storage.json";
            const gmStoredName = `${pathBase.split("/")[0]}/.stored.json`;
            if (entries.has(tmOptionsName)) {
                const options = parseJSON(entries.get(tmOptionsName), uiText`${tmOptionsName} metadata`);
                recognized.add(tmOptionsName);
                externalEnabled = options.settings?.enabled !== false;
                order = options.settings?.position ?? 0;
                const overrides = options.options?.override || {};
                matchOverrides = hasTampermonkeyScopeOverrides(overrides);
                if (options.options && Object.keys(options.options).some(key => key !== "override"))
                    itemWarnings.push(uiText("Tampermonkey per-script settings beyond enablement/order are not imported."));
                if (Object.keys(overrides).some(key => !["use_excludes", "use_includes", "use_matches"].includes(key)) && !matchOverrides)
                    itemWarnings.push(uiText("Tampermonkey per-script overrides are not imported."));
            } else if (entries.has(gmDetailsName)) {
                const details = parseJSON(entries.get(gmDetailsName), uiText`${gmDetailsName} metadata`);
                recognized.add(gmDetailsName);
                externalEnabled = details.enabled !== false;
                matchOverrides = ["userExcludes", "userIncludes", "userMatches"].some(key => hasActiveOverride(details[key]))
                    || ["userExcludesExclusive", "userIncludesExclusive", "userMatchesExclusive"].some(key => details[key] === true);
                if (["iconFilename", "iconType", "downloadUrl"].some(key => details[key]))
                    itemWarnings.push(uiText("Greasemonkey icons and update metadata are not imported."));
                if (entries.has(gmStoredName)) {
                    storage = parseJSON(entries.get(gmStoredName), uiText`${gmStoredName} values`);
                    recognized.add(gmStoredName);
                }
            }
            if (entries.has(tmStorageName)) {
                const tmStorage = parseJSON(entries.get(tmStorageName), uiText`${tmStorageName} values`);
                storage = tmStorage?.data && typeof tmStorage.data === "object"
                    ? decodeTypedScriptValues(tmStorage.data, uiText("Tampermonkey stored values"))
                    : tmStorage;
                recognized.add(tmStorageName);
            }
        }
        records.push(normalizeScript({ source, enabled: externalEnabled, order, values: storage, matchOverrides, warnings: itemWarnings }));
        recognized.add(path);
    }
    if (!records.length)
        fail(uiText("ZIP contains no .user.js scripts supported by this importer."));
    if (records.length > MAX_IMPORT_RECORDS)
        fail(uiText("A customization import is limited to 50 items."));
    if (vm && !Object.keys(vmScripts).length)
        warnings.push(uiText("Violentmonkey manifest contains no per-script settings; script headers were preserved."));
    const extras = [...entries.keys()].filter(name => !recognized.has(name) && !name.split("/").pop().startsWith(".") && !/^violentmonkey(?:\.json)?$/i.test(name.split("/").pop()));
    if (extras.length)
        warnings.push(uiText("Supplemental archive files such as icons, dependencies, or resources are not imported."));
    const format = vm ? "Violentmonkey" : [...entries.keys()].some(name => name.endsWith(".options.json")) ? "Tampermonkey" : "Greasemonkey";
    return { records, warnings: [...new Set(warnings)], format };
}

export async function parseCustomizationImport(filename, input, options = {}) {
    const bytes = asBytes(input);
    if (bytes.byteLength > MAX_FILE_BYTES)
        fail(uiText("Selected import file exceeds the 13 MiB limit."));
    const lowerName = String(filename).toLowerCase();
    if (lowerName.endsWith(".zip")) {
        const entries = await parseZip(bytes, options.inflateRaw || inflateRawBounded);
        return zipRecords(entries);
    }
    if (!lowerName.endsWith(".json"))
        return null;
    const data = parseJSON(bytes, uiText("Selected JSON file"));
    const stylus = normalizeStylusJSON(data);
    if (stylus)
        return stylus;
    return null;
}
