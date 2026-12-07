# IncGraphHook.cmake
#
# Inject into any CMake project without modifying it (`incgraph configure` does this for you;
# `incgraph hook-path` prints a path to this file for your own cmake command line / presets):
#   cmake -S <src> -B <build> -DCMAKE_PROJECT_INCLUDE=/path/to/IncGraphHook.cmake
# or, if the project already uses CMAKE_PROJECT_INCLUDE (CMake >= 3.24):
#   cmake -S <src> -B <build> -DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=/path/to/IncGraphHook.cmake
# or include() it from the top-level CMakeLists.txt (before its end).
#
# Options:
#   -DINCGRAPH_TARGETS=ON     add build targets `incgraph` (report) and `incgraph-check` (fails on errors)
#   -DINCGRAPH_ARGS="..."     extra arguments for those targets (e.g. --baseline;incgraph-baseline.json)
#   -DINCGRAPH_EXECUTABLE=... the incgraph executable those targets run (default: the one that wrote this
#                             copy of the hook, else `incgraph` next to an installed hook or on PATH)
#
# At the end of configuring the top-level directory it writes
#   <build>/incgraph/targets.json
# containing, for every target (including imported ones), the *raw* (unevaluated)
# include-directory and link properties, so incgraph can attribute each final
# include directory to the target that declared it and its PRIVATE/PUBLIC/INTERFACE
# visibility. It also registers a CMake File API codemodel query (takes effect on
# the next configure if the query did not exist before this run).
#
# Requires CMake >= 3.19 (cmake_language(DEFER)).

include_guard(GLOBAL)
set(_INCGRAPH_HOOK_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "")
# Replaced by the path of the incgraph executable when it writes out this (embedded) file.
set(_INCGRAPH_SELF "@INCGRAPH_SELF@")
option(INCGRAPH_TARGETS "Add incgraph / incgraph-check build targets" OFF)
set(INCGRAPH_ARGS "" CACHE STRING "Extra arguments for the incgraph build targets")

if(CMAKE_VERSION VERSION_LESS 3.19)
  message(WARNING "incgraph: CMake >= 3.19 required for the hook; skipping")
  return()
endif()

set(_INCGRAPH_QUERY_DIR "${CMAKE_BINARY_DIR}/.cmake/api/v1/query/client-incgraph")
if(NOT EXISTS "${_INCGRAPH_QUERY_DIR}/query.json")
  file(WRITE "${_INCGRAPH_QUERY_DIR}/query.json"
    "{\"requests\":[{\"kind\":\"codemodel\",\"version\":2},{\"kind\":\"toolchains\",\"version\":1}]}\n")
  message(STATUS "incgraph: File API query created; CMake answers it on the next configure (incgraph re-runs cmake itself if needed)")
endif()

function(_incgraph_json_escape out value)
  string(REPLACE "\\" "\\\\" value "${value}")
  string(REPLACE "\"" "\\\"" value "${value}")
  string(REPLACE "\n" "\\n" value "${value}")
  string(REPLACE "\t" "\\t" value "${value}")
  set(${out} "${value}" PARENT_SCOPE)
endfunction()

function(_incgraph_collect_dir dir out_targets)
  set(result "")
  get_property(bs DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  list(APPEND result ${bs})
  if(NOT CMAKE_VERSION VERSION_LESS 3.21)
    get_property(imp DIRECTORY "${dir}" PROPERTY IMPORTED_TARGETS)
    list(APPEND result ${imp})
  endif()
  get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(sd IN LISTS subdirs)
    _incgraph_collect_dir("${sd}" sub)
    list(APPEND result ${sub})
  endforeach()
  set(${out_targets} "${result}" PARENT_SCOPE)
endfunction()

function(_incgraph_dump)
  _incgraph_collect_dir("${CMAKE_SOURCE_DIR}" all_targets)
  list(REMOVE_DUPLICATES all_targets)

  set(props
    TYPE IMPORTED ALIASED_TARGET SOURCE_DIR BINARY_DIR SYSTEM
    INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    LINK_LIBRARIES INTERFACE_LINK_LIBRARIES
    PRECOMPILE_HEADERS PRECOMPILE_HEADERS_REUSE_FROM)

  set(json "{\n  \"cmake_version\": \"${CMAKE_VERSION}\",\n")
  _incgraph_json_escape(esc "${CMAKE_SOURCE_DIR}")
  string(APPEND json "  \"source_dir\": \"${esc}\",\n")
  _incgraph_json_escape(esc "${CMAKE_BINARY_DIR}")
  string(APPEND json "  \"binary_dir\": \"${esc}\",\n")
  _incgraph_json_escape(esc "${CMAKE_BUILD_TYPE}")
  string(APPEND json "  \"build_type\": \"${esc}\",\n")

  # Where dependency managers put third-party sources (used to classify code as external).
  set(_fc "${FETCHCONTENT_BASE_DIR}")
  if(NOT _fc)
    set(_fc "${CMAKE_BINARY_DIR}/_deps")
  endif()
  set(_cpm "${CPM_SOURCE_CACHE}")
  if(NOT _cpm AND DEFINED ENV{CPM_SOURCE_CACHE})
    set(_cpm "$ENV{CPM_SOURCE_CACHE}")
  endif()
  set(_vcpkg "${VCPKG_INSTALLED_DIR}")
  if(NOT _vcpkg)
    set(_vcpkg "${_VCPKG_INSTALLED_DIR}")
  endif()
  string(APPEND json "  \"external_roots\": {")
  set(_first TRUE)
  foreach(pair "FetchContent download dir|${_fc}" "CPM source cache|${_cpm}" "vcpkg installed dir|${_vcpkg}"
               "Conan cache|$ENV{CONAN_HOME}")
    string(FIND "${pair}" "|" _bar)
    string(SUBSTRING "${pair}" 0 ${_bar} _k)
    math(EXPR _bar "${_bar} + 1")
    string(SUBSTRING "${pair}" ${_bar} -1 _v)
    if(_v)
      _incgraph_json_escape(_v "${_v}")
      if(NOT _first)
        string(APPEND json ",")
      endif()
      set(_first FALSE)
      string(APPEND json "\"${_k}\": \"${_v}\"")
    endif()
  endforeach()
  string(APPEND json "},\n  \"targets\": {")

  set(first_t TRUE)
  foreach(t IN LISTS all_targets)
    if(NOT TARGET "${t}")
      continue()
    endif()
    if(first_t)
      set(first_t FALSE)
    else()
      string(APPEND json ",")
    endif()
    _incgraph_json_escape(tn "${t}")
    string(APPEND json "\n    \"${tn}\": {")
    set(first_p TRUE)
    foreach(p IN LISTS props)
      get_target_property(v "${t}" ${p})
      if(v MATCHES "-NOTFOUND$")
        set(v "")
      endif()
      _incgraph_json_escape(v "${v}")
      if(first_p)
        set(first_p FALSE)
      else()
        string(APPEND json ",")
      endif()
      string(APPEND json "\n      \"${p}\": \"${v}\"")
    endforeach()
    string(APPEND json "\n    }")
  endforeach()
  string(APPEND json "\n  },\n  \"aliases\": {")

  # ALIAS targets are not listed in BUILDSYSTEM_TARGETS: discover them from link items.
  set(aliases "")
  foreach(t IN LISTS all_targets)
    if(NOT TARGET "${t}")
      continue()
    endif()
    foreach(p LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      get_target_property(v "${t}" ${p})
      if(v MATCHES "-NOTFOUND$")
        continue()
      endif()
      string(REGEX MATCHALL "[A-Za-z0-9_.+:-]+" toks "${v}")
      foreach(tok IN LISTS toks)
        if(TARGET "${tok}")
          get_target_property(real "${tok}" ALIASED_TARGET)
          if(real AND NOT real MATCHES "-NOTFOUND$")
            list(APPEND aliases "${tok}=${real}")
          endif()
        endif()
      endforeach()
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES aliases)
  set(first_a TRUE)
  foreach(a IN LISTS aliases)
    string(REPLACE "=" ";" pair "${a}")
    list(GET pair 0 an)
    list(GET pair 1 ar)
    if(first_a)
      set(first_a FALSE)
    else()
      string(APPEND json ",")
    endif()
    string(APPEND json "\n    \"${an}\": \"${ar}\"")
  endforeach()
  string(APPEND json "\n  }\n}\n")

  file(WRITE "${CMAKE_BINARY_DIR}/incgraph/targets.json" "${json}")
  message(STATUS "incgraph: wrote ${CMAKE_BINARY_DIR}/incgraph/targets.json")

  if(INCGRAPH_TARGETS AND NOT TARGET incgraph)
    if(INCGRAPH_EXECUTABLE)
      set(_exe "${INCGRAPH_EXECUTABLE}")
    elseif(EXISTS "${_INCGRAPH_SELF}")
      set(_exe "${_INCGRAPH_SELF}")
    else()
      find_program(INCGRAPH_EXECUTABLE incgraph
        HINTS "${_INCGRAPH_HOOK_DIR}" "${_INCGRAPH_HOOK_DIR}/../../bin")
      set(_exe "${INCGRAPH_EXECUTABLE}")
    endif()
    if(NOT _exe)
      message(WARNING "incgraph: executable not found (set INCGRAPH_EXECUTABLE); incgraph targets not created")
      return()
    endif()
    set(_run "${_exe}" analyze -B "${CMAKE_BINARY_DIR}" "--config=$<CONFIG>")
    # The analysis reads sources + the File API reply only: no build dependencies needed.
    add_custom_target(incgraph COMMAND ${_run} ${INCGRAPH_ARGS}
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" USES_TERMINAL VERBATIM
      COMMENT "incgraph: include-graph analysis")
    add_custom_target(incgraph-check COMMAND ${_run} --werror ${INCGRAPH_ARGS}
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" USES_TERMINAL VERBATIM
      COMMENT "incgraph: failing on include-graph errors")
    set_target_properties(incgraph incgraph-check PROPERTIES FOLDER "incgraph")
  endif()
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _incgraph_dump)
