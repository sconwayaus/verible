#!/usr/bin/env bash
# Copyright 2026 The Verible Authors.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Run from the repository root after generating compile_flags.txt.
set -eu

if (( $# == 0 )); then
  sources=$(git grep -lE 'nlohmann/json[.]hpp|nlohmann::' -- 'verible/*.cc')
  mapfile -t files <<< "$sources"
else
  files=("$@")
fi

# Match the canonical types so aliases do not hide the comparison from the
# check. GoogleTest compares the values inside its helper template.
output=$("${CLANG_QUERY:-clang-query-18}" "${files[@]}" \
  -c 'set bind-root false' \
  -c 'let jsonValue expr(hasType(qualType(hasCanonicalType(qualType(
        hasDeclaration(cxxRecordDecl(matchesName("^::nlohmann::.*basic_json$"))))))))' \
  -c 'let stringViewValue expr(hasType(qualType(hasCanonicalType(qualType(
        hasDeclaration(cxxRecordDecl(matchesName("^::std::.*basic_string_view$"))))))))' \
  -c 'match callExpr(
        isExpansionInMainFile(),
        callee(functionDecl(matchesName("^::testing::internal::(EqHelper::Compare|CmpHelperNE)$"))),
        anyOf(allOf(hasArgument(2, jsonValue), hasArgument(3, stringViewValue)),
              allOf(hasArgument(2, stringViewValue), hasArgument(3, jsonValue)))
      ).bind("mixed JSON/string_view assertion")' \
  -c 'set traversal IgnoreUnlessSpelledInSource' \
  -c 'match cxxOperatorCallExpr(
        isExpansionInMainFile(),
        anyOf(hasOverloadedOperatorName("=="), hasOverloadedOperatorName("!=")),
        anyOf(allOf(hasArgument(0, jsonValue), hasArgument(1, stringViewValue)),
              allOf(hasArgument(0, stringViewValue), hasArgument(1, jsonValue)))
      ).bind("mixed JSON/string_view comparison")' 2>&1) || {
  printf '%s\n' "$output" >&2
  exit 1
}

# clang-query can print frontend errors and still exit successfully.
if grep -Eq '(^|: )(fatal )?error:' <<< "$output"; then
  printf '%s\n' "$output" >&2
  exit 1
fi

if [[ "$output" == *"Match #1:"* ]]; then
  printf '%s\n' "$output" >&2
  printf '%s\n' 'Use an explicit JSON conversion or extract a string before comparing.' >&2
  exit 1
fi
