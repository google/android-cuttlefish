load("@aspect_rules_lint//lint:buildifier.bzl", "lint_buildifier_aspect")
load("@aspect_rules_lint//lint:clang_tidy.bzl", "lint_clang_tidy_aspect")
load("@aspect_rules_lint//lint:lint_test.bzl", "lint_test")
load("@aspect_rules_lint//lint:shellcheck.bzl", "lint_shellcheck_aspect")
load("@depend_on_what_you_use//dwyu/cc:defs.bzl", "dwyu_cc_aspect_factory")

buildifier = lint_buildifier_aspect(
    binary = Label("@buildifier_prebuilt//:buildifier"),
    args = ["--mode=check"],
)

buildifier_test = lint_test(aspect = buildifier)

clang_tidy = lint_clang_tidy_aspect(
    binary = "@@//tools/lint:clang_tidy",
    global_config = ["@@//clang_tidy_configs:base_config"],
    rule_kinds = ["cc_binary", "cc_library", "cc_test"],
    lint_target_headers = True,
)

clang_tidy_with_include_cleaner = lint_clang_tidy_aspect(
    binary = "@@//tools/lint:clang_tidy",
    global_config = ["@@//clang_tidy_configs:with_include_cleaner"],
    rule_kinds = ["cc_binary", "cc_library", "cc_test"],
    lint_target_headers = True,
)

clang_tidy_test = lint_test(aspect = clang_tidy)

clang_tidy_include_cleaner_test = lint_test(aspect = clang_tidy_with_include_cleaner)

depend_on_what_you_use = dwyu_cc_aspect_factory(
    preprocessing_mode = "fast",
    target_mapping = Label("@//tools/lint:map_external_deps")
)

def _dwyu_rule_impl(ctx):
    # gather artifacts to make sure the DWYU aspect is executed
    # In Bazel < 8, native cc_binary/cc_test do not provide CcInfo, so the DWYU
    # aspect (which requires CcInfo) does not run on them and OutputGroupInfo
    # has no `dwyu` field.
    dwyu_artifacts = depset(transitive = [
        dep[OutputGroupInfo].dwyu
        for dep in ctx.attr.deps
        if hasattr(dep[OutputGroupInfo], "dwyu")
    ])
    return [DefaultInfo(files = dwyu_artifacts)]

dwyu_rule = rule(
    implementation = _dwyu_rule_impl,
    attrs = {
        # You can control what this rule does (e.g. recursive vs. non recursive analysis) by specifying a DWYU aspect
        # which is configured in the desired way here.
        "deps": attr.label_list(aspects = [depend_on_what_you_use]),
        # Some DWYU flags can be controlled via '--aspects_parameters'. If their default value is 'False', they have to
        # be set explicitly by the rule wrapper.
        "dwyu_analysis_optimizes_impl_deps": attr.bool(default = False),
        "dwyu_verbose": attr.bool(default = False),
    },
)

shellcheck = lint_shellcheck_aspect(
    binary = "@aspect_rules_lint//lint:shellcheck_bin",
    config = "@@//:.shellcheckrc",
)

shellcheck_test = lint_test(aspect = shellcheck)
