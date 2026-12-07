// Evaluation of the CMake generator expressions that matter for include dirs / link items.
#pragma once
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ig {

struct GenexContext {
    std::string config, lang = "CXX", platform;
    std::map<std::string, std::string> compiler_ids;
    std::set<std::string> known_targets;
    std::vector<std::string> unresolved;
};

std::string eval_genex(const std::string& s, GenexContext& ctx);
// value split on ';' with empty (whitespace-only) items dropped; items are not stripped
std::vector<std::string> eval_list(const std::string& value, GenexContext& ctx);

}  // namespace ig
