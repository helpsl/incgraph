// Cross-check the static include graph against the real compiler.
//
// GCC / Clang:       dependency output (-M -MG [-fpch-deps])
// MSVC / clang-cl:   /showIncludes with /Zs (syntax only)
//
// With a built precompiled header the check runs in two phases: the PCH as its *builder* compiles it,
// then the TU with its own flags. That's needed because the compilers do not report what came out of a
// loaded PCH faithfully: GCC's -fpch-deps re-resolves the PCH's #include names with the consuming TU's
// include path, and MSVC's /showIncludes does not list the PCH's contents.
#pragma once
#include <string>

#include "analyze.hpp"

namespace ig {

// "Note: including file:   C:\x\y.h" (any language) -> the path; "" if the line is not one of those
std::string parse_show_includes_line(const std::string& line);
int verify_tu(Model& model, const TU& tu, bool absolute = false);

}  // namespace ig
