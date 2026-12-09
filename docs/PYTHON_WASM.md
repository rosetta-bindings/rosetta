# Python in the browser: the `python-wasm` target

The `python-wasm` target puts a bound library inside a CPython that runs in the
browser (or in node). It emits the **same pybind11 source** as the `python`
target, plus an Emscripten CMake project that compiles that source with emsdk
and links it **statically** into CPython cross-built for `wasm32-emscripten`.

```json
"targets": ["python", "python-wasm"]
```

`bindings/python/` is the native module, as before. `bindings/python-wasm/` is
the same module for the browser:

| File | What |
|---|---|
| `auto_pybind*.cpp` | the `python` target's source, byte for byte |
| `CMakeLists.txt` | fetches and cross-builds CPython, reads its link line, builds the binding as a static library, defines `rosetta_python_wasm()`, builds a default interpreter |
| `inittab.cpp` | registers `PyInit_<lib>` as a built-in module |
| `python_main.cpp`, `run.mjs` | the default interpreter (`Py_BytesMain`) and its node runner |
| `printvar.mk`, `stage_stdlib.py` | read one variable out of CPython's Makefile; copy a trimmed stdlib for `--preload-file` |

This is not Pyodide. CPython's emscripten build has no `dlopen` by default, so
there is no wheel and no `micropip`: the module is compiled into the
interpreter. In exchange, you need only CPython's own build and no other
toolchain.

## Build and try it

```sh
source <emsdk>/emsdk_env.sh            # the version CPython's build asks for
cd bindings/python-wasm
emcmake cmake -S . -B build            # first time: fetches + cross-builds CPython, several minutes
cmake --build build
node build/run.mjs -c "import mylib; print(mylib.__doc__)"
```

`rosetta_gen --build` does the same (`emcmake`, like the `wasm` target), and
skips the target when `emcc` is not on `PATH`.

CPython and the binding are both built with the emsdk active in the shell.
CPython's `Platforms/emscripten/config.toml` names the version CPython is tested
with (4.0.12 for 3.14), but its script enforces it only when it is given an
`EMSDK_CACHE`. CPython 3.14.10 also builds and runs with emsdk 6.0.2. If a newer
emsdk fails, use the pinned version.

CPython 3.14's build is an emscripten `MAIN_MODULE` (it enables wasm dynamic
linking), so every object linked into the interpreter must be position
independent. The generated project adds `-fPIC` to the binding and its
`user_sources`. A prebuilt `user_lib` archive must be compiled with `-fPIC` as
well.

The configure options are cache variables:

| Variable | Default | |
|---|---|---|
| `CPYTHON_DIR` | `<build>/cpython` | CPython checkout. It is fetched when missing. Point it at an existing checkout to reuse its wasm build. |
| `ROSETTA_CPYTHON_TAG` | `v3.14.10` | The tag fetched into an empty `CPYTHON_DIR`. |
| `ROSETTA_CPYTHON_HOST_RUNNER` | emsdk's node | The node that runs CPython's wasm configure. emcmake names it. Empty lets CPython's script install node through nvm, which is what it does when run by hand. |
| `ROSETTA_CPYTHON_EXCEPTIONS` | `auto` | `auto` uses the exception model CPython was built with. `js` or `wasm` forces one. The manifest's per-target `"exceptions"` sets the default. |
| `ROSETTA_PYBIND11_INCLUDE` | pip's, else fetched | pybind11 headers. Only the headers are used; pybind11's CMake support targets a native Python. |
| `ROSETTA_PYTHON_WASM_INTERPRETER` | `ON` when stand-alone | Builds `<lib>_python.mjs`. It is off under `add_subdirectory()`. |

## Use it from your own page

A real page has its own host: it embeds the interpreter, redirects
stdout, and exposes something to JavaScript. Add the generated directory to
your emscripten project and link the binding into that host:

```cmake
add_subdirectory(../bindings/python-wasm python-wasm)

add_executable(app host.cpp)
target_link_libraries(app PRIVATE mylib)      # `import mylib` works in app
rosetta_python_wasm(app
    EXPORT_NAME createApp                     # the ES6 module's factory (default createPython)
    RUNTIME_METHODS FS                        # merged with CPython's own list
    PRELOAD "${CMAKE_SOURCE_DIR}/python@/lib/app")
```

The host does not need to call `PyImport_AppendInittab`. Linking `mylib`
compiles `inittab.cpp` into `app`, and that file adds the module to the inittab
before `main()`, so before `Py_Initialize`.

`rosetta_python_wasm(<target> [MAIN] [EXPORT_NAME n] [RUNTIME_METHODS m...] [PRELOAD src@dst...])`
does the following:

- adds CPython's link line (`PY_CORE_LDFLAGS`, `LINKFORSHARED`, and the
  libraries from `LIBRARY`, `MODLIBS`, `LIBS` and `SYSLIBS`), read from CPython's
  Makefile so the host links what `python.mjs` links;
- preloads the staged standard library at `/lib/python<X.Y>`, where CPython's
  compiled-in prefix looks for it;
- writes one merged `-sEXPORTED_RUNTIME_METHODS`. Emscripten keeps only the last
  spelling of that flag, so it cannot be repeated;
- makes the target an ES6 module (`.mjs`, `MODULARIZE`, `EXPORT_ES6`) for web,
  worker and node;
- without `MAIN`, adds `-sEXIT_RUNTIME=0`. CPython's own flags ask for
  `-sEXIT_RUNTIME`, which suits `python.mjs` (whose `main` runs Python to the
  end) but would shut down the runtime of a host whose `main` returns
  immediately and is then called from JavaScript.

CPython's link line exports `_main`, so a host defines `main`, even an empty
one.

Several `python-wasm` bindings can be added to one project. The first one sets
up CPython, and the others reuse it.

## Worked example: pyw

`python-interp` (pyw) runs a small numpy/matplotlib
written in C++ inside CPython-wasm. Its `web/CMakeLists.txt` held about 200
lines that fetched and built CPython, read its Makefile, filtered the link line,
detected the exception model, staged the stdlib, and compiled
`bindings/python/auto_pybind.cpp` together with the core sources. With the
manifest's targets set to `["python", "python-wasm", "markdown"]`, most of that
file is generated:

```cmake
cmake_minimum_required(VERSION 3.20)
project(pyw_web C CXX)

add_subdirectory(../bindings/python-wasm python-wasm)   # _pyw, with src/*.cpp (user_sources)

add_executable(pyw host.cpp)
target_link_libraries(pyw PRIVATE _pyw)
target_link_options(pyw PRIVATE -lembind)
rosetta_python_wasm(pyw
    EXPORT_NAME createPyw
    RUNTIME_METHODS FS
    PRELOAD "${CMAKE_CURRENT_SOURCE_DIR}/../python@/lib/pyw")

foreach(f index.html app.js examples.js style.css)
    configure_file(${f} ${f} COPYONLY)
endforeach()
```

`host.cpp` can drop its `PyImport_AppendInittab("_pyw", ...)` line. Keeping it
does no harm, because the first inittab entry with a given name wins.
