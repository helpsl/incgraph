// CI integration: SARIF 2.1.0 output and baselines (only *new* findings fail the build).
#pragma once
#include <string>
#include <vector>

#include "report.hpp"

namespace ig {
namespace ci {

std::string fingerprint(const Model& model, const Finding& f);
std::string message(const Model& model, const Finding& f);
json::Value sarif(const Model& model, const std::vector<FindingP>& findings);
size_t write_baseline(const Model& model, const std::vector<FindingP>& findings, const std::string& path);
// -> new findings; n_old / stale filled in
std::vector<FindingP> apply_baseline(const Model& model, const std::vector<FindingP>& findings, const std::string& path,
                                     size_t& n_old, std::vector<std::string>& stale);

}  // namespace ci
}  // namespace ig
