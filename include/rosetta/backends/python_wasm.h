// Copyright (c) fmaerten@gmail.com
// License: MIT

// Python-in-the-browser generation backend, registered under the
// "python-wasm" target.
//
// Emits the very same pybind11 source as the "python" target (python_sources()
// from backends/python.h — not a second binding generator), plus an Emscripten
// CMake project that compiles it with emsdk and links it STATICALLY into a
// CPython cross-built for wasm32-emscripten. There is no dlopen in that build:
// the module is a built-in, appended to the interpreter's inittab by a small
// registration TU before Py_Initialize, so `import <lib>` works in any host the
// binding library is linked into.
//
// Generated tree (bindings/python-wasm/):
//   auto_pybind*.cpp     the python target's pybind11 source, byte for byte
//   CMakeLists.txt       CPython fetch + cross-build, its link line, the static
//                        binding library, rosetta_python_wasm() for hosts, and a
//                        default interpreter <lib>_python.mjs
//   inittab.cpp          registers PyInit_<lib> as a built-in module
//   python_main.cpp      the default interpreter's main (Py_BytesMain)
//   run.mjs              node runner for that interpreter
//   printvar.mk          reads one variable out of CPython's Makefile
//   stage_stdlib.py      copies a trimmed stdlib for --preload-file
//
// Implementation in inline/python_wasm.hxx.

#pragma once

namespace rosetta {
    namespace backend {
        using namespace gen_detail; // shared render / IR helpers

        struct PythonWasm : Backend {
            void        emit(const GenContext &c) const override;
            std::string render(const GenContext &c) const override;
        };

    } // namespace backend
} // namespace rosetta

#include "inline/python_wasm.hxx"
