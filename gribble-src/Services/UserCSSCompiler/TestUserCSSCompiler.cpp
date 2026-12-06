/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibTest/TestCase.h>
#include <UserCSSCompiler/Compiler.h>
#include <errno.h>
#include <stdio.h>

#if defined(AK_OS_LINUX)
#    include <sys/mman.h>
#    include <sys/resource.h>
#    include <sys/wait.h>
#    include <unistd.h>
#    include <time.h>
#endif

#if defined(AK_OS_LINUX)
static void kill_and_reap_compiler_test_child(pid_t child)
{
    (void)kill(child, SIGKILL);
    int status = 0;
    pid_t reaped;
    do {
        reaped = waitpid(child, &status, 0);
    } while (reaped < 0 && errno == EINTR);
    EXPECT_EQ(reaped, child);
}

template<typename TestFunction>
static void run_compiler_test_in_fresh_process(TestFunction test_function)
{
    auto child = fork();
    ASSERT(child >= 0);
    if (child == 0) {
        Test::set_current_test_result(Test::TestResult::NotRun);
        test_function();
        auto result = Test::current_test_result();
        _exit(result == Test::TestResult::NotRun || result == Test::TestResult::Passed ? 0 : 1);
    }

    timespec started {};
    if (clock_gettime(CLOCK_MONOTONIC, &started) != 0) {
        EXPECT(false);
        kill_and_reap_compiler_test_child(child);
        return;
    }
    constexpr i64 timeout_ns = 45'000'000'000ll;
    int status = 0;
    bool timed_out = false;
    for (;;) {
        auto waited = waitpid(child, &status, WNOHANG);
        if (waited == child)
            break;
        if (waited < 0 && errno == EINTR)
            continue;
        if (waited < 0) {
            // A non-EINTR wait failure may mean this process no longer owns the child's wait status. Do not
            // signal a PID after losing wait ownership.
            EXPECT(false);
            return;
        }

        timespec now {};
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            EXPECT(false);
            kill_and_reap_compiler_test_child(child);
            return;
        }
        auto elapsed_ns = static_cast<i64>(now.tv_sec - started.tv_sec) * 1'000'000'000ll
            + static_cast<i64>(now.tv_nsec - started.tv_nsec);
        if (elapsed_ns >= timeout_ns) {
            timed_out = true;
            kill_and_reap_compiler_test_child(child);
            break;
        }
        usleep(10'000);
    }

    EXPECT(!timed_out);
    EXPECT(WIFEXITED(status));
    if (WIFEXITED(status))
        EXPECT_EQ(WEXITSTATUS(status), 0);
    else
        EXPECT(false);
}
#endif

TEST_CASE(less_bundle_bootstraps_and_applies_modify_vars)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create());
#if defined(AK_OS_LINUX)
    EXPECT(compiler->has_resource_limit_baseline());
    EXPECT(compiler->resource_limit_baseline_bytes() > 0);
    EXPECT(compiler->has_data_limit_baseline());
    EXPECT(compiler->data_limit_baseline_bytes() > 0);
#endif
    auto result = MUST(compiler->compile("@accent: red; .card { color: @accent; .label { font-weight: bold; } }"sv,
        R"({"@accent":"blue"})"sv));
    EXPECT(result.success);
    EXPECT(result.css.contains("color: blue"sv));
    EXPECT(result.css.contains("font-weight: bold"sv));
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(stylus_bundle_bootstraps_and_compiles_nesting_variables_and_sections)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create(UserCSSCompiler::CompilerKind::Stylus));
    EXPECT_EQ(compiler->identity(), UserCSSCompiler::stylus_compiler_identity);

    auto result = MUST(compiler->compile(R"STYLUS(
.card
  color: accent
  margin: gap * 2
  border-color: lighten(tone, 10%)
  .label
    font-weight: bold

@-moz-document domain("example.com")
  .scoped
    padding: gap
)STYLUS"sv,
        R"JSON({"accent":"blue","gap":"8px","tone":"#0000ff"})JSON"sv));
    EXPECT(result.success);
    EXPECT(result.css.contains(".card"sv));
    EXPECT(result.css.contains("color: #00f"sv));
    EXPECT(result.css.contains("margin: 16px"sv));
    EXPECT(result.css.contains("border-color: #1a1aff"sv));
    EXPECT(result.css.contains("font-weight: bold"sv));
    EXPECT(result.css.contains("@-moz-document domain(\"example.com\")"sv));
    EXPECT(result.css.contains("padding: 8px"sv));
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(stylus_rejects_external_imports_and_treats_modify_vars_as_data)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create(UserCSSCompiler::CompilerKind::Stylus));

    auto require = MUST(compiler->compile("@require 'file:///etc/passwd'"sv, "{}"sv));
    EXPECT(!require.success);
    EXPECT_EQ(require.error_code, "unsupported-resource-or-evaluation"sv);

    auto use = MUST(compiler->compile("@use 'file:///tmp/plugin.styl'"sv, "{}"sv));
    EXPECT(!use.success);
    EXPECT_EQ(use.error_code, "unsupported-resource-or-evaluation"sv);

    auto injected_directive = MUST(compiler->compile(".generated\n  color: accent\n"sv,
        R"JSON({"accent":"red; @require 'file:///etc/passwd'"})JSON"sv));
    EXPECT(!injected_directive.success);
    EXPECT_EQ(injected_directive.error_code, "unsupported-resource-or-evaluation"sv);

    auto injected_javascript = MUST(compiler->compile(".generated\n  color: accent\n"sv,
        R"JSON({"accent":"red `process.exit()`"})JSON"sv));
    EXPECT(!injected_javascript.success);
    EXPECT_EQ(injected_javascript.error_code, "unsupported-resource-or-evaluation"sv);

    EXPECT(compiler->compile(".x\n  color: red\n"sv, R"JSON({"@accent":"blue"})JSON"sv).is_error());
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(stylus_modify_vars_preserve_expression_semantics)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create(UserCSSCompiler::CompilerKind::Stylus));
    auto result = MUST(compiler->compile(".math\n  margin: gap * 2\n  color: lighten(tone, 10%)\n"sv,
        R"JSON({"gap":"8px","tone":"#0000ff"})JSON"sv));
    EXPECT(result.success);
    EXPECT(result.css.contains("margin: 16px"sv));
    EXPECT(result.css.contains("color: #1a1aff"sv));

    auto quoted_string = MUST(compiler->compile(".font\n  font-family: family\n"sv,
        R"JSON({"family":"\"Example Serif\""})JSON"sv));
    EXPECT(quoted_string.success);
    EXPECT(quoted_string.css.contains("\"Example Serif\""sv));
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(stylus_prelude_counts_toward_source_limit_before_allocation)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create(UserCSSCompiler::CompilerKind::Stylus));
    StringBuilder source;
    for (size_t i = 0; i < 2 * 1024 * 1024 - 8; ++i)
        source.append(' ');
    auto result = MUST(compiler->compile(source.string_view(), R"JSON({"gap":"8px"})JSON"sv));
    EXPECT(!result.success);
    EXPECT_EQ(result.error_code, "source-too-large"sv);
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(less_compile_failures_are_bounded_and_coded)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create());

    auto syntax_error = MUST(compiler->compile(".broken { color: ;"sv, "{}"sv));
    EXPECT(!syntax_error.success);
    EXPECT_EQ(syntax_error.error_code, "less-syntax-error"sv);

    auto import = MUST(compiler->compile("@import (less) \"file:///etc/passwd\";"sv, "{}"sv));
    EXPECT(!import.success);
    EXPECT_EQ(import.error_code, "unsupported-resource-or-evaluation"sv);

    auto plugin = MUST(compiler->compile("@plugin \"file:///tmp/plugin.js\";"sv, "{}"sv));
    EXPECT(!plugin.success);
    EXPECT_EQ(plugin.error_code, "unsupported-resource-or-evaluation"sv);

    auto data_uri = MUST(compiler->compile(".x { background: data-uri(\"file:///etc/passwd\"); }"sv, "{}"sv));
    EXPECT(!data_uri.success);
    EXPECT_EQ(data_uri.error_code, "unsupported-resource-or-evaluation"sv);

    auto inline_javascript = MUST(compiler->compile(".x { value: `process.exit()`; }"sv, "{}"sv));
    EXPECT(!inline_javascript.success);
    EXPECT_EQ(inline_javascript.error_code, "unsupported-resource-or-evaluation"sv);

    StringBuilder oversized;
    for (size_t i = 0; i < 2 * 1024 * 1024 + 1; ++i)
        oversized.append(' ');
    EXPECT(compiler->compile(oversized.string_view(), "{}"sv).is_error());
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(less_escaped_resource_syntax_cannot_load_files)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create());
    auto escaped_import = MUST(compiler->compile(R"(@\69mport (less) "file:///etc/passwd";)"sv, "{}"sv));
    if (escaped_import.success)
        EXPECT(!escaped_import.css.contains("root:"sv));
    else
        EXPECT(escaped_import.error_code == "less-syntax-error"sv || escaped_import.error_code == "unsupported-resource-or-evaluation"sv);

    auto escaped_plugin = MUST(compiler->compile(R"(@\70lugin "file:///tmp/plugin.js";)"sv, "{}"sv));
    if (escaped_plugin.success)
        EXPECT(!escaped_plugin.css.contains("plugin-loaded"sv));
    else
        EXPECT(escaped_plugin.error_code == "less-syntax-error"sv || escaped_plugin.error_code == "unsupported-resource-or-evaluation"sv);

    auto escaped_data_uri = MUST(compiler->compile(R"(.x { image: d\61ta-uri("file:///etc/passwd"); })"sv, "{}"sv));
    if (escaped_data_uri.success)
        EXPECT(!escaped_data_uri.css.contains("root:"sv));
    else
        EXPECT(escaped_data_uri.error_code == "less-syntax-error"sv || escaped_data_uri.error_code == "unsupported-resource-or-evaluation"sv);
#if defined(AK_OS_LINUX)
    });
#endif
}

TEST_CASE(modify_vars_output_still_uses_final_css_resource_policy)
{
#if defined(AK_OS_LINUX)
    run_compiler_test_in_fresh_process([] {
#endif
    auto compiler = MUST(UserCSSCompiler::Compiler::create());
    auto generated_url = MUST(compiler->compile(".generated { background: @image; }"sv,
        R"JSON({"@image":"url(file:///etc/passwd)"})JSON"sv));
    EXPECT(generated_url.success);
    EXPECT(generated_url.css.contains("file:///etc/passwd"sv));
    auto policy_result = Web::Customization::check_user_css_resource_policy(generated_url.css);
    EXPECT(policy_result.is_error());

    auto generated_import = MUST(compiler->compile(".generated { color: @color; }"sv,
        R"({"@color":"red; @import (less) \"file:///etc/passwd\""})"sv));
    if (generated_import.success)
        EXPECT(!generated_import.css.contains("root:"sv));
    else
        EXPECT(generated_import.error_code == "less-syntax-error"sv || generated_import.error_code == "unsupported-resource-or-evaluation"sv);
#if defined(AK_OS_LINUX)
    });
#endif
}

#if defined(AK_OS_LINUX)
TEST_CASE(linux_rlimit_data_bounds_private_commits_inside_reserved_cage)
{
    auto child = fork();
    ASSERT(child >= 0);
    if (child == 0) {
        constexpr size_t reservation_size = 4 * 1024 * 1024;
        auto* reservation = mmap(nullptr, reservation_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (reservation == MAP_FAILED)
            _exit(1);

        // VmData is the private writable mapping baseline. The preceding PROT_NONE reservation is intentionally
        // outside that accounting; committing a larger RW private mapping into it must hit RLIMIT_DATA.
        unsigned long long baseline_kb = 0;
        FILE* status = fopen("/proc/self/status", "r");
        if (!status)
            _exit(2);
        char line[256];
        bool found = false;
        while (fgets(line, sizeof(line), status)) {
            if (sscanf(line, "VmData: %llu kB", &baseline_kb) == 1) {
                found = true;
                break;
            }
        }
        fclose(status);
        if (!found)
            _exit(3);

        rlimit limit {};
        if (getrlimit(RLIMIT_DATA, &limit) != 0)
            _exit(4);
        auto requested = static_cast<rlim_t>(baseline_kb * 1024ull + 1024 * 1024);
        limit.rlim_cur = min(requested, limit.rlim_max);
        if (setrlimit(RLIMIT_DATA, &limit) != 0)
            _exit(5);

        auto* committed = mmap(reservation, 2 * 1024 * 1024, PROT_READ | PROT_WRITE,
            MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (committed != MAP_FAILED)
            _exit(6);
        if (errno != ENOMEM)
            _exit(7);
        _exit(0);
    }

    int status = 0;
    ASSERT(waitpid(child, &status, 0) == child);
    EXPECT(WIFEXITED(status));
    if (WIFEXITED(status))
        EXPECT_EQ(WEXITSTATUS(status), 0);
}
#endif
