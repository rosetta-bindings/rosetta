cmake_minimum_required(VERSION 3.28)

# Reflection toolchain: clang-p2996 when installed, else GCC 16+.
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/RosettaReflection.cmake)

project(introspection-cpp26 CXX)

rosetta_reflection_setup()
add_compile_options(${ROSETTA_REFLECTION_COMPILE_OPTIONS})
add_link_options(${ROSETTA_REFLECTION_LINK_OPTIONS})

# GoogleTest is built from source (FetchContent) AFTER the options above so it
# shares this toolchain's libc++ / -fexperimental-library ABI. A prebuilt gtest
# (e.g. from Homebrew) is compiled against a different libc++ and would not link.
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG        v1.15.2
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# nlohmann/json — header-only, used by the JSON visitor (rosetta::to_json).
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
)
FetchContent_MakeAvailable(nlohmann_json)

enable_testing()
include(GoogleTest)

add_executable(docgen docgen.cpp)
target_include_directories(docgen PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(docgen PRIVATE ${ROSETTA_ANNOTATION_FLAGS})

add_executable(moc moc.cpp)
target_include_directories(moc PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(moc PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(moc PRIVATE GTest::gtest_main)
gtest_discover_tests(moc)

# Out-of-line annotations: metadata supplied via the ann_json_source<T>
# customization point (the same point rosetta_gen bakes a JSON side-car into).
add_executable(annotate_json annotate_json.cpp)
target_include_directories(annotate_json PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(annotate_json PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(annotate_json PRIVATE GTest::gtest_main)
gtest_discover_tests(annotate_json)

# Inherited-member flattening in walk<T>(): single inheritance, shadowing,
# and virtual-diamond collapse. Verified via to_json/from_json and to_markdown.
add_executable(inheritance inheritance.cpp)
target_include_directories(inheritance PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(inheritance PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(inheritance PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(inheritance)

# The other half of inheritance: GenClass::bases reaching py::class_<T, Base>
# and nb::class_<T, Base>, so a derived instance converts to its base at the
# boundary. Includes nanobind's single-base rule. Verifies the emitted source.
add_executable(base_classes base_classes.cpp)
target_include_directories(base_classes PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(base_classes PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(base_classes PRIVATE GTest::gtest_main)
gtest_discover_tests(base_classes)

# Python backend trampoline emission for virtual methods (consumes virtual_spec).
# Verifies the generated auto_pybind.cpp source, not a live pybind build.
add_executable(python_trampoline python_trampoline.cpp)
target_include_directories(python_trampoline PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(python_trampoline PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(python_trampoline PRIVATE GTest::gtest_main)
gtest_discover_tests(python_trampoline)

# Node backend trampoline emission for virtual methods (consumes virtual_spec).
# Verifies the generated auto_napi.cpp source (no live N-API build needed).
add_executable(node_trampoline node_trampoline.cpp)
target_include_directories(node_trampoline PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(node_trampoline PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(node_trampoline PRIVATE GTest::gtest_main)
gtest_discover_tests(node_trampoline)

# Member-object property binding (mesh.vertices-style aliased references) and
# overload-set gating in the *-expanded backends. Verifies generated sources.
add_executable(member_object member_object.cpp)
target_include_directories(member_object PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(member_object PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(member_object PRIVATE GTest::gtest_main)
gtest_discover_tests(member_object)

# Qualified C++ spelling of class template specializations: template arguments
# keep their namespaces, and libc++'s std::__1 never leaks into emitted code.
add_executable(template_spelling template_spelling.cpp)
target_include_directories(template_spelling PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(template_spelling PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(template_spelling PRIVATE GTest::gtest_main)
gtest_discover_tests(template_spelling)

# Overload support in the reflection walk: a class's whole overload set reaches
# the IR, C++ name hiding is honoured across bases, and what the walk cannot bind
# is recorded rather than silently dropped.
add_executable(overload overload.cpp)
target_include_directories(overload PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(overload PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(overload PRIVATE GTest::gtest_main)
gtest_discover_tests(overload)

# Overload selection on FREE functions (manifest "signature"): one member of a
# namespace-scope overload set reaches the IR without a reflection of it, and the
# backends that form a function pointer disambiguate with a static_cast.
add_executable(free_overload free_overload.cpp)
target_include_directories(free_overload PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(free_overload PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(free_overload PRIVATE GTest::gtest_main)
gtest_discover_tests(free_overload)

# std::filesystem::path as a string boundary + std::shared_ptr on the
# caster-less backends (embind smart_ptr, the N-API adopt path, sol2's native
# handling) — the two gaps that kept a factory API off those targets.
add_executable(path_shared path_shared.cpp)
target_include_directories(path_shared PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(path_shared PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(path_shared PRIVATE GTest::gtest_main)
gtest_discover_tests(path_shared)

# std::map / std::unordered_map / std::optional: flagged in the IR (kind
# stays "unknown"), bound by python / nanobind / node, declared by typescript,
# and skipped by every backend that has not opted in.
add_executable(std_wrappers std_wrappers.cpp)
target_include_directories(std_wrappers PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(std_wrappers PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(std_wrappers PRIVATE GTest::gtest_main)
gtest_discover_tests(std_wrappers)

# std::unique_ptr: flagged in the IR, bound only as a by-value factory return
# (python / nanobind / node / wasm / lua), refused as a parameter, field or
# reference everywhere.
add_executable(unique_ptr unique_ptr.cpp)
target_include_directories(unique_ptr PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(unique_ptr PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(unique_ptr PRIVATE GTest::gtest_main)
gtest_discover_tests(unique_ptr)

# The two manifest fields for what is not a binding: "module_init" (statements
# run at module load) and "generated_headers" (a header the bound library's own
# build system would have produced).
add_executable(module_init module_init.cpp)
target_include_directories(module_init PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(module_init PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(module_init PRIVATE GTest::gtest_main)
gtest_discover_tests(module_init)

# Out-parameters (manifest "out_params"): a value a function returns through a
# reference leaves the exposed signature and joins the return — a tuple in
# Python, multiple returns in Lua, an array in JS. Never inferred.
add_executable(out_params out_params.cpp)
target_include_directories(out_params PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(out_params PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(out_params PRIVATE GTest::gtest_main)
gtest_discover_tests(out_params)

# The machine-readable coverage report (coverage.json): every bind/skip decision
# is recorded with a reason, and the JSON parses.
add_executable(coverage coverage.cpp)
target_include_directories(coverage PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(coverage PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(coverage PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(coverage)

# The public-API snapshot (api.json) and the diff between two of them
# (<rosetta/api_diff.h>, `rosetta_gen --api-diff`).
add_executable(api_diff api_diff.cpp)
target_include_directories(api_diff PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(api_diff PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(api_diff PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(api_diff)

# Foreign-sequence marshalling (rosetta::is_sequence — GEO::vector-style
# containers through a std::vector boundary). Verifies generated sources.
add_executable(sequence sequence.cpp)
target_include_directories(sequence PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(sequence PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(sequence PRIVATE GTest::gtest_main)
gtest_discover_tests(sequence)

# External-library link block (manifest "user_lib", one library or a list of
# them). Verifies the CMake text emitted into every compiled backend.
add_executable(user_lib user_lib.cpp)
target_include_directories(user_lib PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(user_lib PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(user_lib PRIVATE GTest::gtest_main)
gtest_discover_tests(user_lib)

# std::shared_ptr marshalling (GenType::is_shared_ptr + the python-expanded
# holder registration), the pybind11 override-macro comma fix, and nanobind's
# per-header STL casters / abstract-class constructor guard. Generated sources.
add_executable(shared_ptr shared_ptr.cpp)
target_include_directories(shared_ptr PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(shared_ptr PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(shared_ptr PRIVATE GTest::gtest_main)
gtest_discover_tests(shared_ptr)

# The manifest "expose" rename on free functions and extension methods
# (make_function's override + every backend's exposed-name / qualified-call
# split). Verifies generated sources.
add_executable(expose expose.cpp)
target_include_directories(expose PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(expose PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(expose PRIVATE GTest::gtest_main)
gtest_discover_tests(expose)

# Enumerations nested inside a class: GenEnum::qualified must carry the
# enclosing class, while name_space stays namespace-only (it becomes a
# `using namespace`). Verifies generated sources.
# Foreign-library interop ("interop": ["eigen"]): the walk marks types by
# enclosing namespace, so the suite runs against a stub Eigen namespace and
# needs no Eigen dependency.
add_executable(interop_eigen interop_eigen.cpp)
target_include_directories(interop_eigen PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(interop_eigen PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(interop_eigen PRIVATE GTest::gtest_main)
gtest_discover_tests(interop_eigen)

# Per-target artifact directory (manifest target "out_dir"): the built module
# is copied where the project wants it, wasm's .js+.wasm pair included.
add_executable(out_dir out_dir.cpp)
target_include_directories(out_dir PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(out_dir PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(out_dir PRIVATE GTest::gtest_main)
gtest_discover_tests(out_dir)

# Per-target runtime pins (manifest "python" / "requires_python" /
# "napi_version" / "node_engine") in the emitted CMake, pyproject and package.json.
add_executable(runtime_pins runtime_pins.cpp)
target_include_directories(runtime_pins PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(runtime_pins PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(runtime_pins PRIVATE GTest::gtest_main)
gtest_discover_tests(runtime_pins)

# Reference returns in the Python family: a non-const lvalue-ref return of a
# bound class binds with reference_internal instead of being copied.
add_executable(ref_return ref_return.cpp)
target_include_directories(ref_return PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(ref_return PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(ref_return PRIVATE GTest::gtest_main)
gtest_discover_tests(ref_return)

# Foreign 2-D matrices (rosetta::is_matrix — Eigen::MatrixXd-shaped grids
# through a vector-of-rows boundary). Verifies generated sources.
add_executable(matrix matrix.cpp)
target_include_directories(matrix PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(matrix PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(matrix PRIVATE GTest::gtest_main)
gtest_discover_tests(matrix)

# The flat-array escape hatch: a concrete interop-owned type ALSO registered as
# a sequence, so the caster-less backends bind it as an array while the Python
# family keeps numpy. Same stub-Eigen trick as above.
add_executable(interop_sequence interop_sequence.cpp)
target_include_directories(interop_sequence PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(interop_sequence PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(interop_sequence PRIVATE GTest::gtest_main)
gtest_discover_tests(interop_sequence)

# Class-entry GLOBS in the manifest loader ({"header": "geom/*.h"} standing for
# every header it matches). The subject is rosetta_gen's own manifest.cpp, so
# the suite compiles that file directly and needs neither reflection nor
# annotations — only nlohmann/json, which the loader parses with.
add_executable(manifest_glob manifest_glob.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/manifest.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(manifest_glob PRIVATE ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_link_libraries(manifest_glob PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(manifest_glob)

# Manifest-local VARIABLES ("variables": [{"name": "P", "value": "..."}], used
# as $P / ${P}). Same arrangement as manifest_glob above — the loader itself,
# compiled directly, with no reflection involved.
add_executable(manifest_vars manifest_vars.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/manifest.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(manifest_vars PRIVATE ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_link_libraries(manifest_vars PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(manifest_vars)

# Per-target packaging ("wheel" / "wheel_dir" on a python / nanobind target,
# plus the wheel's contents: "wheel_files" / "wheel_dependencies" /
# "wheel_scripts"), including the guard against the old top-level spelling. Same arrangement as
# the two suites above — the loader itself, with no reflection involved.
add_executable(manifest_wheel manifest_wheel.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/manifest.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(manifest_wheel PRIVATE ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_link_libraries(manifest_wheel PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(manifest_wheel)

# The DOC-COMMENT HARVESTER (rosetta_gen's doccomments.cpp): Doxygen blocks and
# default arguments read out of header TEXT. Same arrangement as the manifest
# suites — the tool's own source, compiled directly, no reflection involved.
add_executable(doc_comments doc_comments.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(doc_comments PRIVATE ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_link_libraries(doc_comments PRIVATE GTest::gtest_main)
gtest_discover_tests(doc_comments)

# Matching harvested doc comments onto reflected signatures
# (gen_detail::apply_doc_comments): overload disambiguation, the fill-never-
# overwrite rule, and the cross-check that keeps a mis-read default argument out
# of the generated C++. Hand-built IR, so no annotations are needed.
add_executable(doc_apply doc_apply.cpp)
target_include_directories(doc_apply PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_link_libraries(doc_apply PRIVATE GTest::gtest_main)
gtest_discover_tests(doc_apply)

# Parameter NAMES and DEFAULT ARGUMENTS read from the declaration by
# gen_detail::params_of. Reflection-only (no annotations needed): the suite
# reads several differently-shaped signatures in one binary, which is what
# catches names leaking between functions.
add_executable(param_names param_names.cpp)
target_include_directories(param_names PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_link_libraries(param_names PRIVATE GTest::gtest_main)
gtest_discover_tests(param_names)

add_executable(nested_enum nested_enum.cpp)
target_include_directories(nested_enum PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(nested_enum PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(nested_enum PRIVATE GTest::gtest_main)
gtest_discover_tests(nested_enum)


# The dynamic object model. Two suites:
#   dynamic     — the RUNTIME (<rosetta/dynamic.h>) against hand-built metadata.
#                 Deliberately stock C++20: no -freflection, no annotations. It
#                 is the target-side claim, so it must not need the fork.
#   dynamic_gen — the `dynamic` BACKEND, checking that what it emits has the
#                 shape the runtime suite exercises.
add_executable(dynamic dynamic.cpp)
target_include_directories(dynamic PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_link_libraries(dynamic PRIVATE GTest::gtest_main)
gtest_discover_tests(dynamic)

add_executable(dynamic_gen dynamic_gen.cpp)
target_include_directories(dynamic_gen PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(dynamic_gen PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(dynamic_gen PRIVATE GTest::gtest_main)
gtest_discover_tests(dynamic_gen)

# The MCP server (<rosetta/runtime/mcp.h>) over hand-built metadata, driven
# through Server::handle(). Stock C++20, like the dynamic runtime suite.
add_executable(mcp mcp.cpp)
target_include_directories(mcp PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_link_libraries(mcp PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(mcp)

# The extended annotation set: through the generator (annotations_ext, C++26)
# and through the dynamic core + MCP server (dynamic_annotations, stock).
add_executable(annotations_ext annotations_ext.cpp)
target_include_directories(annotations_ext PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(annotations_ext PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(annotations_ext PRIVATE GTest::gtest_main)
gtest_discover_tests(annotations_ext)

add_executable(dynamic_annotations dynamic_annotations.cpp)
target_include_directories(dynamic_annotations PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_link_libraries(dynamic_annotations PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(dynamic_annotations)

# The scripting tools (run_script / run_python) over the same fixture. Built
# only when Lua 5.3+ is found; the Python half joins when Python 3.10+ and
# pybind11 are found too.
if(APPLE AND EXISTS /opt/homebrew)
    list(APPEND CMAKE_PREFIX_PATH /opt/homebrew)
endif()
find_package(Lua 5.3 QUIET)
if(LUA_LIBRARIES)
    add_executable(mcp_scripting mcp_scripting.cpp)
    target_include_directories(mcp_scripting PRIVATE ${CMAKE_SOURCE_DIR}/../include ${LUA_INCLUDE_DIR})
    target_link_libraries(mcp_scripting PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json
                          ${LUA_LIBRARIES})
    find_package(Python 3.10 QUIET COMPONENTS Interpreter Development.Embed)
    if(Python_FOUND)
        execute_process(COMMAND "${Python_EXECUTABLE}" -c "import pybind11; print(pybind11.get_cmake_dir())"
            OUTPUT_VARIABLE _pybind11_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        find_package(pybind11 CONFIG QUIET HINTS "${_pybind11_dir}")
    endif()
    if(Python_FOUND AND pybind11_FOUND)
        target_link_libraries(mcp_scripting PRIVATE pybind11::embed)
        target_compile_definitions(mcp_scripting PRIVATE ROSETTA_TEST_MCP_PYTHON=1)
    else()
        message(STATUS "mcp_scripting: Python 3.10+ / pybind11 not found — Lua tests only")
    endif()
    gtest_discover_tests(mcp_scripting)
else()
    message(STATUS "Lua 5.3+ not found — skipping the mcp_scripting tests")
endif()

# Per-target build overrides (manifest target "compile_options" / "user_include" /
# "user_lib" / "exceptions"): the loader's parsing and refusals, and what each
# backend's emitted CMake ends up with — including generate()'s per-target
# replacement of the shared include and library lists. Links the loader like the
# manifest suites, and reflects a class like the emitter suites.
add_executable(target_build target_build.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/manifest.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(target_build PRIVATE
    ${CMAKE_SOURCE_DIR}/../include
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_compile_options(target_build PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(target_build PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(target_build)

# Holder policies (manifest "holders", rosetta/holder.h): intrusively
# reference-counted classes — protected destructor, factory, library smart
# pointer — bound through that holder by python / wasm / julia. Verifies the IR
# (creatability, owned returns) and the rendered sources of the three backends.
add_executable(holder holder.cpp)
target_include_directories(holder PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(holder PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(holder PRIVATE GTest::gtest_main)
gtest_discover_tests(holder)

# Library shapes a large real code base (VTK) brought out: overload sets hidden
# behind a using-declaration or a protected sibling, a static and an instance
# overload under one name (pybind11), and an unbound enum in a signature (jlcxx).
add_executable(library_patterns library_patterns.cpp)
target_include_directories(library_patterns PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(library_patterns PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(library_patterns PRIVATE GTest::gtest_main)
gtest_discover_tests(library_patterns)

# Split binding sources (GenerateOptions::binding_shards): python / wasm / julia
# cut their class registrations into part files listed in the emitted CMake.
add_executable(sharding sharding.cpp)
target_include_directories(sharding PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(sharding PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(sharding PRIVATE GTest::gtest_main)
gtest_discover_tests(sharding)

# python-wasm: the python target's pybind11 source plus an emscripten project
# linking it statically into CPython for wasm32-emscripten.
add_executable(python_wasm python_wasm.cpp)
target_include_directories(python_wasm PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(python_wasm PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(python_wasm PRIVATE GTest::gtest_main)
gtest_discover_tests(python_wasm)

# Signal members (rosetta/signal.h): the walk records them as GenSignal, the
# wasm / node backends bind each as `on<Name>(fn)` through an emitted connect
# thunk, the TypeScript declarations follow.
add_executable(signals signals.cpp)
target_include_directories(signals PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(signals PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(signals PRIVATE GTest::gtest_main)
gtest_discover_tests(signals)

# The manifest "signals" field: defaults and validation (the loader alone).
add_executable(manifest_signals manifest_signals.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/manifest.cpp
    ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen/doccomments.cpp)
target_include_directories(manifest_signals PRIVATE ${CMAKE_SOURCE_DIR}/../tools/rosetta_gen)
target_link_libraries(manifest_signals PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
gtest_discover_tests(manifest_signals)

# The "agents" backend (backends/inline/agents.hxx): AGENTS.md / CLAUDE.md /
# skill / rules / .mcp.json rendered from hand-built IR and coverage log.
add_executable(agents_gen agents_gen.cpp)
target_include_directories(agents_gen PRIVATE ${CMAKE_SOURCE_DIR}/../include)
target_compile_options(agents_gen PRIVATE ${ROSETTA_ANNOTATION_FLAGS})
target_link_libraries(agents_gen PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
# The checked-in generic guide (rosetta_gen --agents-guide agents), compared
# against what <rosetta/agents_guide.h> renders now.
target_compile_definitions(agents_gen PRIVATE ROSETTA_AGENTS_DIR="${CMAKE_SOURCE_DIR}/../agents")
gtest_discover_tests(agents_gen)
