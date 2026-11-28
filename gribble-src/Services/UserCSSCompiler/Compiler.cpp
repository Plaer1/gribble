/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16View.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibJS/Runtime/GlobalObject.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibJS/Script.h>
#include <LibJS/Runtime/VM.h>
#include <UserCSSCompiler/Compiler.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#if defined(AK_OS_LINUX)
#include <errno.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace UserCSSCompiler {

extern String const& less_bundle;
extern String const& stylus_bundle;

namespace {

static constexpr size_t maximum_source_bytes = 2 * 1024 * 1024;
static constexpr size_t maximum_modify_vars_bytes = 128 * 1024;
static constexpr size_t maximum_modify_var_count = 256;
static constexpr size_t maximum_modify_var_name_bytes = 128;
static constexpr size_t maximum_modify_var_value_bytes = 8 * 1024;
static constexpr size_t maximum_output_bytes = 2 * 1024 * 1024;
#if defined(AK_OS_LINUX)
// Private anonymous mappings, including MAP_FIXED commits inside pre-reserved GC cages, are bounded separately from
// total virtual address space. This is an allocation-growth bound, not a total RSS limit.
static constexpr size_t maximum_private_data_growth_bytes = 256 * 1024 * 1024;
#endif

static bool is_less_identifier_byte(u8 byte)
{
    return is_ascii_alphanumeric(byte) || byte == '-' || byte == '_' || byte >= 0x80;
}

static bool is_forbidden_directive_or_function(StringView source, CompilerKind kind)
{
    enum class State { Code, SingleQuoted, DoubleQuoted, LineComment, BlockComment };
    auto bytes = source.bytes();
    State state = State::Code;
    for (size_t i = 0; i < bytes.size();) {
        auto byte = bytes[i];
        if (state == State::LineComment) {
            if (byte == '\n' || byte == '\r')
                state = State::Code;
            ++i;
            continue;
        }
        if (state == State::BlockComment) {
            if (byte == '*' && i + 1 < bytes.size() && bytes[i + 1] == '/') {
                state = State::Code;
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        if (state == State::SingleQuoted || state == State::DoubleQuoted) {
            auto closing = state == State::SingleQuoted ? '\'' : '"';
            if (byte == '\\') {
                i += min(static_cast<size_t>(2), bytes.size() - i);
                continue;
            }
            if (byte == closing)
                state = State::Code;
            ++i;
            continue;
        }
        if (byte == '/' && i + 1 < bytes.size() && bytes[i + 1] == '*') {
            state = State::BlockComment;
            i += 2;
            continue;
        }
        if (byte == '/' && i + 1 < bytes.size() && bytes[i + 1] == '/') {
            state = State::LineComment;
            i += 2;
            continue;
        }
        if (byte == '\'') {
            state = State::SingleQuoted;
            ++i;
            continue;
        }
        if (byte == '"') {
            state = State::DoubleQuoted;
            ++i;
            continue;
        }
        // Less inline JavaScript uses backticks. It stays disabled in the engine too, but reject it before parsing.
        if (byte == '`')
            return true;
        if (byte == '@') {
            size_t end = i + 1;
            while (end < bytes.size() && is_less_identifier_byte(bytes[end]))
                ++end;
            auto name = source.substring_view(i + 1, end - i - 1);
            if (name.equals_ignoring_ascii_case("import"sv) || name.equals_ignoring_ascii_case("plugin"sv)
                || (kind == CompilerKind::Stylus && (name.equals_ignoring_ascii_case("require"sv) || name.equals_ignoring_ascii_case("use"sv))))
                return true;
            i = end;
            continue;
        }
        if (is_ascii_alpha(byte) || byte == '_' || byte == '-') {
            size_t end = i + 1;
            while (end < bytes.size() && is_less_identifier_byte(bytes[end]))
                ++end;
            auto name = source.substring_view(i, end - i);
            if (name.equals_ignoring_ascii_case("data-uri"sv)) {
                size_t after_name = end;
                while (after_name < bytes.size() && is_ascii_space(bytes[after_name]))
                    ++after_name;
                if (after_name < bytes.size() && bytes[after_name] == '(')
                    return true;
            }
            i = end;
            continue;
        }
        ++i;
    }
    return state == State::BlockComment || state == State::SingleQuoted || state == State::DoubleQuoted;
}

static bool valid_stylus_variable_name(StringView name)
{
    if (name.is_empty() || name.bytes().size() > maximum_modify_var_name_bytes)
        return false;
    auto first = static_cast<u8>(name[0]);
    if (!is_ascii_alpha(first) && first != '_' && first != '-')
        return false;
    if (name == "-"sv)
        return false;
    return all_of(name.bytes(), [](auto byte) { return is_ascii_alphanumeric(byte) || byte == '_' || byte == '-'; });
}

static ErrorOr<JsonObject> validate_modify_vars(StringView json, CompilerKind kind)
{
    if (json.bytes().size() > maximum_modify_vars_bytes)
        return Error::from_string_literal("modifyVars exceeds its limit");
    auto parsed = TRY(JsonValue::from_string(json));
    if (!parsed.is_object() || parsed.as_object().size() > maximum_modify_var_count)
        return Error::from_string_literal("modifyVars must be a bounded object");
    JsonObject normalized;
    size_t total_bytes = 0;
    ErrorOr<void> result;
    parsed.as_object().for_each_member([&](String const& name, JsonValue const& value) {
        if (result.is_error())
            return;
        auto less_name_is_valid = name.bytes().size() >= 2 && name.bytes().size() <= maximum_modify_var_name_bytes && name.bytes()[0] == '@';
        auto stylus_name_is_valid = valid_stylus_variable_name(name.bytes_as_string_view());
        if ((kind == CompilerKind::Less ? !less_name_is_valid : !stylus_name_is_valid) || !value.is_string()) {
            result = Error::from_string_literal("modifyVars contains an invalid entry");
            return;
        }
        if (kind == CompilerKind::Less) {
            auto variable_name = name.bytes_as_string_view().substring_view(1);
            if (!is_ascii_alpha(variable_name[0]) && variable_name[0] != '_' && variable_name[0] != '-') {
                result = Error::from_string_literal("modifyVars contains an invalid name");
                return;
            }
            for (auto byte : variable_name.bytes()) {
                if (!is_less_identifier_byte(byte)) {
                    result = Error::from_string_literal("modifyVars contains an invalid name");
                    return;
                }
            }
        }
        auto value_bytes = value.as_string().bytes().size();
        if (value_bytes > maximum_modify_var_value_bytes || name.bytes().size() > maximum_modify_vars_bytes - min(total_bytes, maximum_modify_vars_bytes) || value_bytes > maximum_modify_vars_bytes - min(total_bytes + name.bytes().size(), maximum_modify_vars_bytes)) {
            result = Error::from_string_literal("modifyVars entries exceed their limit");
            return;
        }
        total_bytes += name.bytes().size() + value_bytes;
        normalized.set(name, value.as_string());
    });
    TRY(result);
    return normalized;
}

#if defined(AK_OS_LINUX)
static ErrorOr<u64> measure_linux_status_field_bytes(Core::File& status, StringView field_name)
{
    TRY(status.seek(0, SeekMode::SetPosition));
    auto status_text = TRY(status.read_until_eof());
    if (status_text.bytes().size() > 64 * 1024)
        return Error::from_string_literal("Process status exceeded its expected bound");

    for (auto line : StringView { status_text.bytes() }.split_view('\n')) {
        if (!line.starts_with(field_name))
            continue;
        auto value = line.substring_view(field_name.length()).trim_whitespace();
        auto parts = value.split_view(' ');
        if (parts.size() != 2 || parts[1] != "kB"sv)
            return Error::from_string_literal("Process status memory field had an invalid format");
        auto kilobytes = parts[0].to_number<u64>();
        if (!kilobytes.has_value())
            return Error::from_string_literal("Process status memory field was invalid");
        Checked<u64> bytes = *kilobytes;
        bytes *= 1024;
        if (bytes.has_overflow())
            return Error::from_string_literal("Process status memory field overflowed");
        return bytes.value();
    }
    return Error::from_string_literal("Process status memory field was unavailable");
}

static ErrorOr<void> set_bounded_resource_limit(int resource, u64 requested_limit)
{
    rlimit current {};
    if (::getrlimit(resource, &current) != 0)
        return Error::from_syscall("getrlimit"sv, errno);
    auto limit = static_cast<rlim_t>(min(requested_limit, static_cast<u64>(NumericLimits<rlim_t>::max())));
    // Repeated in-process native tests must not relax a limit as later VM baselines move. The production helper is
    // one-shot, but preserving the tighter existing soft limit makes this safe for both uses.
    limit = min(limit, current.rlim_cur);
    return Core::System::set_resource_limits(resource, limit);
}
#endif

static ErrorOr<void> evaluate(JS::VM& vm, JS::Realm& realm, StringView source)
{
    // The caller validates UTF-8 before reaching the parser; this conversion is infallible for that input.
    auto utf16_source = Utf16String::from_utf8(source);
    auto parsed = JS::Script::parse(utf16_source, realm);
    if (parsed.is_error())
        return Error::from_string_literal("Less runtime script failed to parse");
    auto completion = vm.run(*parsed.value());
    if (completion.is_throw_completion())
        return Error::from_string_literal("Less runtime script failed");
    return {};
}

}

Compiler::Compiler(CompilerKind kind, NonnullRefPtr<JS::VM> vm, NonnullOwnPtr<JS::ExecutionContext> execution_context)
    : m_kind(kind)
    , m_vm(move(vm))
    , m_execution_context(move(execution_context))
{
}

ErrorOr<ResourceMeasurementFiles> Compiler::open_resource_measurement_files()
{
#if defined(AK_OS_LINUX)
    // Open only these read-only, CLOEXEC proc files before Landlock, then use and close them after VM startup.
    auto statm = TRY(Core::File::open("/proc/self/statm"sv, Core::File::OpenMode::Read));
    auto status = TRY(Core::File::open("/proc/self/status"sv, Core::File::OpenMode::Read));
    return ResourceMeasurementFiles { move(statm), move(status) };
#else
    return Error::from_string_literal("Preopened compiler memory measurement files are supported only on Linux");
#endif
}

ErrorOr<NonnullOwnPtr<Compiler>> Compiler::create(CompilerKind kind)
{
#if defined(AK_OS_LINUX)
    return create(TRY(open_resource_measurement_files()), kind);
#else
    auto vm = JS::VM::create();
    auto execution_context = JS::create_simple_execution_context<JS::GlobalObject>(*vm);
    auto compiler = adopt_own(*new (nothrow) Compiler { kind, move(vm), move(execution_context) });
    TRY(compiler->initialize());
    return compiler;
#endif
}

ErrorOr<NonnullOwnPtr<Compiler>> Compiler::create(ResourceMeasurementFiles measurement_files, CompilerKind kind)
{
    auto vm = JS::VM::create();
    auto execution_context = JS::create_simple_execution_context<JS::GlobalObject>(*vm);
    auto compiler = adopt_own(*new (nothrow) Compiler { kind, move(vm), move(execution_context) });
    TRY(compiler->initialize(move(measurement_files)));
    return compiler;
}

ErrorOr<void> Compiler::initialize(Optional<ResourceMeasurementFiles> measurement_files)
{
    auto const& selected_bundle = m_kind == CompilerKind::Less ? less_bundle : stylus_bundle;
    auto actual_bundle_digest = encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, selected_bundle.bytes()).bytes());
    if (actual_bundle_digest != compiler_bundle_digest_for_kind(m_kind))
        return Error::from_string_literal("Embedded style compiler bundle identity did not match the pinned release");

    m_realm = m_execution_context->realm().ptr();
    m_vm->push_execution_context(*m_execution_context);
    auto pop_context = ScopeGuard([&] { m_vm->pop_execution_context(); });
    // Both UMD distributions export through this short-lived module facade. Less also probes a tiny inert browser
    // facade during bootstrap; Stylus does not receive a window or document global at all.
    TRY(evaluate(*m_vm, *m_realm,
        "globalThis.module = { exports: {} }; globalThis.exports = globalThis.module.exports; globalThis.console = { warn() {}, error() {}, log() {} }; delete globalThis.SharedArrayBuffer; delete globalThis.Atomics; if (typeof globalThis.SharedArrayBuffer !== 'undefined' || typeof globalThis.Atomics !== 'undefined') throw new Error('shared memory globals unavailable');"sv));
    if (m_kind == CompilerKind::Less) {
        TRY(evaluate(*m_vm, *m_realm,
            "globalThis.window = { document: { currentScript: null, getElementsByTagName() { return []; } }, location: { protocol: 'file:', hostname: '', port: '', hash: '' }, less: { onReady: false, javascriptEnabled: false, disablePluginRule: true, processImports: false } };"sv));
    }
    TRY(evaluate(*m_vm, *m_realm, selected_bundle.bytes_as_string_view()));
    if (m_kind == CompilerKind::Less) {
        TRY(evaluate(*m_vm, *m_realm,
            "globalThis.__ladybirdLess = module && module.exports; delete globalThis.module; delete globalThis.exports; delete globalThis.console; delete globalThis.window; if (!globalThis.__ladybirdLess || typeof globalThis.__ladybirdLess.render !== 'function' || typeof globalThis.SharedArrayBuffer !== 'undefined' || typeof globalThis.Atomics !== 'undefined') throw new Error('Less export or isolation unavailable');"sv));
    } else {
        TRY(evaluate(*m_vm, *m_realm,
            "globalThis.__ladybirdStylus = module && module.exports; delete globalThis.module; delete globalThis.exports; delete globalThis.window; delete globalThis.console; if (typeof globalThis.__ladybirdStylus !== 'function' || typeof globalThis.__ladybirdStylus.Renderer !== 'function' || typeof globalThis.SharedArrayBuffer !== 'undefined' || typeof globalThis.Atomics !== 'undefined') throw new Error('Stylus export or isolation unavailable');"sv));
    }

#if defined(AK_OS_LINUX)
    if (!measurement_files.has_value())
        return Error::from_string_literal("Compiler memory measurement files were unavailable");
    auto& files = *measurement_files;
    // Bound both total address space and private data mappings. LibGC reserves large PROT_NONE cages and later commits
    // private MAP_FIXED pages inside them; AS alone does not constrain those commits. Linux RLIMIT_DATA covers private
    // anonymous mmap allocations (Linux 4.7+). Shared-memory APIs are not exposed to the compiler realm.
    TRY(files.statm->seek(0, SeekMode::SetPosition));
    auto statm_text = TRY(files.statm->read_until_eof());
    auto fields = StringView { statm_text.bytes() }.split_view(' ');
    if (fields.is_empty())
        return Error::from_string_literal("Could not measure the initialized compiler VM");
    auto virtual_pages = fields[0].to_number<u64>();
    auto page_size = sysconf(_SC_PAGESIZE);
    if (!virtual_pages.has_value() || page_size <= 0)
        return Error::from_string_literal("Could not measure the initialized compiler VM");
    Checked<u64> baseline = *virtual_pages;
    baseline *= static_cast<u64>(page_size);
    if (baseline.has_overflow())
        return Error::from_string_literal("Compiler VM memory baseline overflowed");
    auto data_baseline = TRY(measure_linux_status_field_bytes(*files.status, "VmData:"sv));
    files.statm->close();
    files.status->close();
    Checked<u64> address_space_limit = baseline.value();
    address_space_limit += maximum_private_data_growth_bytes;
    Checked<u64> data_limit = data_baseline;
    data_limit += maximum_private_data_growth_bytes;
    if (address_space_limit.has_overflow() || data_limit.has_overflow())
        return Error::from_string_literal("Compiler VM memory baseline overflowed");
    if (auto set_limit = set_bounded_resource_limit(RLIMIT_AS, address_space_limit.value()); set_limit.is_error())
        return Error::from_string_literal("Could not enforce the measured compiler memory ceiling");
    if (auto set_limit = set_bounded_resource_limit(RLIMIT_DATA, data_limit.value()); set_limit.is_error())
        return Error::from_string_literal("Could not enforce the measured compiler private-data ceiling");
    m_resource_limit_baseline_bytes = baseline.value();
    m_has_resource_limit_baseline = true;
    m_data_limit_baseline_bytes = data_baseline;
    m_has_data_limit_baseline = true;
#else
    (void)measurement_files;
#endif
    return {};
}

ErrorOr<Result> Compiler::compile(StringView source, StringView modify_vars_json)
{
    if (source.is_empty() || source.bytes().size() > maximum_source_bytes || String::from_utf8(source).is_error())
        return Error::from_string_literal("Source is empty, invalid UTF-8, or too large");
    auto modify_vars = TRY(validate_modify_vars(modify_vars_json, m_kind));
    if (is_forbidden_directive_or_function(source, m_kind))
        return Result { false, {}, "unsupported-resource-or-evaluation"_string, 0, 0 };

    if (m_kind == CompilerKind::Stylus) {
        // The manager supplies values already resolved by the strict typed UserCSS resolver. Stylus variables
        // are expressions (including colors and numeric dimensions), matching the pinned addon compiler; they
        // are not uniformly quoted strings. Calculate the combined bound before allocating the prelude.
        Checked<size_t> combined_source_bytes = source.bytes().size();
        modify_vars.for_each_member([&](String const& name, JsonValue const& value) {
            combined_source_bytes += name.bytes().size();
            combined_source_bytes += " = "sv.bytes().size();
            combined_source_bytes += value.as_string().bytes().size();
            combined_source_bytes += 2; // semicolon and newline
        });
        if (combined_source_bytes.has_overflow() || combined_source_bytes.value() > maximum_source_bytes)
            return Result { false, {}, "source-too-large"_string, 0, 0 };

        StringBuilder input;
        modify_vars.for_each_member([&](String const& name, JsonValue const& value) {
            input.append(name);
            input.append(" = "sv);
            input.append(value.as_string());
            input.append(";\n"sv);
        });
        input.append(source);
        auto stylus_source = TRY(input.to_string());
        if (is_forbidden_directive_or_function(stylus_source.bytes_as_string_view(), m_kind))
            return Result { false, {}, "unsupported-resource-or-evaluation"_string, 0, 0 };
        JsonValue source_json { stylus_source };
        StringBuilder wrapper;
        wrapper.append("globalThis.__ladybirdStylusResult = null;\n"sv);
        wrapper.append("try { globalThis.__ladybirdStylus("sv);
        wrapper.append(source_json.serialized());
        wrapper.append(", { filename: 'stylus', cache: false, use: [], paths: [], imports: [], sourcemap: false }).render(function(error, css) {\n"sv);
        wrapper.append("  if (error) { globalThis.__ladybirdStylusResult = JSON.stringify({ success: false }); return; }\n"sv);
        wrapper.append("  if (typeof css !== 'string' || css.length > 2097152) { globalThis.__ladybirdStylusResult = JSON.stringify({ tooLarge: true }); return; }\n"sv);
        wrapper.append("  globalThis.__ladybirdStylusResult = JSON.stringify({ success: true, css: css });\n"sv);
        wrapper.append("}); } catch (error) { globalThis.__ladybirdStylusResult = JSON.stringify({ success: false }); }\n"sv);
        m_vm->push_execution_context(*m_execution_context);
        auto pop_context = ScopeGuard([&] { m_vm->pop_execution_context(); });
        auto wrapper_string = TRY(wrapper.to_string());
        if (auto result = evaluate(*m_vm, *m_realm, wrapper_string.bytes_as_string_view()); result.is_error())
            return Result { false, {}, "compile-failed"_string, 0, 0 };
        auto value = MUST(m_realm->global_object().get("__ladybirdStylusResult"_utf16_fly_string));
        if (!value.is_string())
            return Result { false, {}, "compile-failed"_string, 0, 0 };
        auto result_text = value.as_string().utf16_string_view().to_utf8_but_should_be_ported_to_utf16();
        auto result_json = TRY(JsonValue::from_string(result_text));
        if (!result_json.is_object())
            return Result { false, {}, "compile-failed"_string, 0, 0 };
        auto const& object = result_json.as_object();
        if (object.get_bool("tooLarge"sv).value_or(false))
            return Result { false, {}, "output-too-large"_string, 0, 0 };
        if (!object.get_bool("success"sv).value_or(false))
            return Result { false, {}, "stylus-syntax-error"_string, 0, 0 };
        auto css = object.get_string("css"sv);
        if (!css.has_value() || css->bytes().size() > maximum_output_bytes)
            return Result { false, {}, "output-too-large"_string, 0, 0 };
        return Result { true, *css, {}, 0, 0 };
    }

    JsonObject options;
    options.set("javascriptEnabled"sv, false);
    options.set("processImports"sv, false);
    options.set("disablePluginRule"sv, true);
    options.set("modifyVars"sv, move(modify_vars));
    auto options_json = options.serialized();
    JsonValue source_json { MUST(String::from_utf8(source)) };
    JsonValue options_text_json { options_json };

    StringBuilder wrapper;
    wrapper.append("globalThis.__ladybirdLessResult = null;\n"sv);
    wrapper.append("globalThis.__ladybirdLess.render("sv);
    wrapper.append(source_json.serialized());
    wrapper.append(", "sv);
    // JSON is parsed in the isolated VM so compiler options stay data, not executable source.
    wrapper.append("JSON.parse("sv);
    wrapper.append(options_text_json.serialized());
    wrapper.append("), function(error, output) {\n"sv);
    wrapper.append("  if (error) {\n"sv);
    wrapper.append("    globalThis.__ladybirdLessResult = JSON.stringify({ success: false, line: Number(error.line) || 0, column: Number(error.column) || 0 });\n"sv);
    wrapper.append("    return;\n  }\n"sv);
    wrapper.append("  if (!output || typeof output.css !== 'string' || output.css.length > 2097152) {\n"sv);
    wrapper.append("    globalThis.__ladybirdLessResult = JSON.stringify({ success: false, tooLarge: true });\n"sv);
    wrapper.append("    return;\n  }\n"sv);
    wrapper.append("  globalThis.__ladybirdLessResult = JSON.stringify({ success: true, css: output.css });\n"sv);
    wrapper.append("});\n"sv);

    m_vm->push_execution_context(*m_execution_context);
    auto pop_context = ScopeGuard([&] { m_vm->pop_execution_context(); });
    auto wrapper_string = TRY(wrapper.to_string());
    if (auto result = evaluate(*m_vm, *m_realm, wrapper_string.bytes_as_string_view()); result.is_error())
        return Result { false, {}, "compile-failed"_string, 0, 0 };

    auto value = MUST(m_realm->global_object().get("__ladybirdLessResult"_utf16_fly_string));
    if (!value.is_string())
        return Result { false, {}, "compile-failed"_string, 0, 0 };
    auto result_text = value.as_string().utf16_string_view().to_utf8_but_should_be_ported_to_utf16();
    auto result_json = TRY(JsonValue::from_string(result_text));
    if (!result_json.is_object())
        return Result { false, {}, "compile-failed"_string, 0, 0 };
    auto const& object = result_json.as_object();
    if (object.get_bool("tooLarge"sv).value_or(false))
        return Result { false, {}, "output-too-large"_string, 0, 0 };
    if (!object.get_bool("success"sv).value_or(false))
        return Result { false, {}, "less-syntax-error"_string, object.get_integer<u32>("line"sv).value_or(0), object.get_integer<u32>("column"sv).value_or(0) };
    auto css = object.get_string("css"sv);
    if (!css.has_value() || css->bytes().size() > maximum_output_bytes)
        return Result { false, {}, "output-too-large"_string, 0, 0 };
    return Result { true, *css, {}, 0, 0 };
}

}
