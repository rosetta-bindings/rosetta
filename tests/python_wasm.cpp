// Copyright (c) fmaerten@gmail.com
// License: MIT

// Google Test suite for the "python-wasm" backend: the python target's pybind11
// source, unchanged, plus an emscripten project linking it statically into
// CPython for wasm32-emscripten. The binding must be byte-identical to the
// python target's, the module must register itself as a built-in, and the
// coverage it records must be its own.
//
// Requires: -freflection -freflection-latest -fannotation-attributes

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <rosetta/generate.h>
#include <string>

namespace pwns {
    struct Point {
        double x = 0;
        double y = 0;
        double norm() const { return x * x + y * y; }
    };
    struct Grid {
        int n = 0;
        int size() const { return n * n; }
    };
} // namespace pwns

template <> struct rosetta::binding_info<pwns::Point> {
    static constexpr const char *header = "pw.h";
};
template <> struct rosetta::binding_info<pwns::Grid> {
    static constexpr const char *header = "pw.h";
};

namespace {
    namespace fs = std::filesystem;

    std::string read_all(const fs::path &p) {
        std::ifstream in(p);
        return {std::istreambuf_iterator<char>(in), {}};
    }

    bool has(const std::string &hay, const std::string &needle) {
        return hay.find(needle) != std::string::npos;
    }

    rosetta::GenContext context(const std::string &tag) {
        auto c    = rosetta::gen_detail::make_context<pwns::Point, pwns::Grid>("pw");
        c.out_dir = fs::temp_directory_path() / ("rosetta_python_wasm_" + tag);
        fs::remove_all(c.out_dir);
        return c;
    }

    fs::path emit(const rosetta::GenContext &c, const char *lang = "python-wasm") {
        rosetta::backend_registry().at(lang)->emit(c);
        return c.out_dir / lang;
    }
} // namespace

TEST(PythonWasm, IsRegistered) {
    EXPECT_TRUE(rosetta::backend_registry().contains("python-wasm"));
}

TEST(PythonWasm, BindingIsThePythonTargetsSource) {
    const auto     c    = context("same");
    const fs::path wasm = emit(c);
    const fs::path py   = emit(c, "python");
    const std::string src = read_all(wasm / "auto_pybind.cpp");
    ASSERT_FALSE(src.empty());
    EXPECT_EQ(src, read_all(py / "auto_pybind.cpp"));
    EXPECT_TRUE(has(src, "PYBIND11_MODULE(pw, m)"));
}

TEST(PythonWasm, EmitsTheEmscriptenProject) {
    const fs::path dir = emit(context("files"));
    for (const char *f : {"CMakeLists.txt", "inittab.cpp", "python_main.cpp", "run.mjs",
                          "printvar.mk", "stage_stdlib.py", "README.md"}) {
        EXPECT_TRUE(fs::exists(dir / f)) << f;
    }
    const std::string cm = read_all(dir / "CMakeLists.txt");
    EXPECT_TRUE(has(cm, "if(NOT EMSCRIPTEN)"));
    EXPECT_TRUE(has(cm, "add_library(pw STATIC auto_pybind.cpp"));
    EXPECT_TRUE(has(cm, "target_link_libraries(pw PUBLIC rosetta_cpython_wasm)"));
    EXPECT_TRUE(has(cm, "target_sources(pw INTERFACE \"${CMAKE_CURRENT_SOURCE_DIR}/inittab.cpp\")"));
    EXPECT_TRUE(has(cm, "function(rosetta_python_wasm target)"));
    EXPECT_TRUE(has(cm, "add_executable(pw_python python_main.cpp)"));
    EXPECT_TRUE(has(cm, "set(ROSETTA_CPYTHON_EXCEPTIONS \"auto\" CACHE STRING"))
        << "follows CPython's build unless the manifest says otherwise";
    EXPECT_FALSE(has(cm, "{{")) << "every placeholder substituted";
    EXPECT_FALSE(has(cm, "rosetta/include")) << "rosetta's headers stay out of the build";
    // make needs a TAB before a recipe line.
    EXPECT_TRUE(has(read_all(dir / "printvar.mk"), "\n\t@echo '$($*)'"));
}

TEST(PythonWasm, ModuleRegistersItselfAsABuiltin) {
    const fs::path    dir = emit(context("inittab"));
    const std::string it  = read_all(dir / "inittab.cpp");
    EXPECT_TRUE(has(it, "extern \"C\" PyObject *PyInit_pw();"));
    EXPECT_TRUE(has(it, "PyImport_AppendInittab(\"pw\", &PyInit_pw)"));
    EXPECT_TRUE(has(read_all(dir / "run.mjs"), "import createPython from \"./pw_python.mjs\";"));
}

TEST(PythonWasm, SplitSourcesAreAllCompiled) {
    auto c           = context("shards");
    c.binding_shards = 2;
    const fs::path    dir = emit(c);
    const std::string cm  = read_all(dir / "CMakeLists.txt");
    EXPECT_TRUE(fs::exists(dir / "auto_pybind_part_1.cpp"));
    EXPECT_TRUE(has(cm, "add_library(pw STATIC auto_pybind.cpp auto_pybind_part_0.cpp "
                        "auto_pybind_part_1.cpp"))
        << cm;
}

TEST(PythonWasm, ManifestOptionsReachTheProject) {
    auto c         = context("options");
    c.exceptions   = "wasm";
    c.link_options = {"-sASSERTIONS=1"};
    c.artifact_dir = (c.out_dir / "site").string();
    const std::string cm = read_all(emit(c) / "CMakeLists.txt");
    EXPECT_TRUE(has(cm, "set(ROSETTA_CPYTHON_EXCEPTIONS \"wasm\" CACHE STRING"));
    // A static library has no link step: its link options go to whoever links it.
    EXPECT_TRUE(has(cm, "target_link_options(pw INTERFACE")) << cm;
    EXPECT_FALSE(has(cm, "target_link_options(pw PRIVATE")) << cm;
    EXPECT_TRUE(has(cm, "add_custom_command(TARGET pw_python POST_BUILD\n"
                        "        COMMAND ${CMAKE_COMMAND} -E make_directory \"" +
                            c.artifact_dir + "\""))
        << cm;
}

TEST(PythonWasm, CoverageIsRecordedUnderItsOwnName) {
    rosetta::coverage::reset();
    emit(context("coverage"));
    const auto &bound = rosetta::coverage::log().bound;
    ASSERT_FALSE(bound.empty());
    EXPECT_TRUE(std::ranges::all_of(bound, [](const auto &b) { return b.target == "python-wasm"; }));
    rosetta::coverage::reset();
}
