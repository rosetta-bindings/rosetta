// Copyright (c) fmaerten@gmail.com
// License: MIT

// ---------------------------------------------------------------------------
// --build: the whole pipeline in one command (portable — std::system +
// std::filesystem only, so the same code drives sh on POSIX and cmd on
// Windows). Emits the generator project, builds and runs it, then compiles
// every generated backend with its own build shape: plain CMake for most,
// npm for node, emcmake for wasm, a dotnet/mvn second stage for csharp/java.
// A backend whose toolchain is absent is SKIPPED (not an error); a failed
// build is reported in the summary and --build exits non-zero after trying
// the rest.
// ---------------------------------------------------------------------------

#include "agents.h"
#include "build.h"
#include "emit.h"
#include "manifest.h"
#include "util.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct BuildOptions {
    fs::path                 manifest;
    fs::path                 gen_dir;      // default <manifest dir>/gen
    fs::path                 bindings_dir; // default <manifest dir>/bindings
    std::string              p2996_root;   // -DCLANG_P2996_ROOT for every configure
    std::string              qt_dir;       // -DQT_DIR for qt / qml
    std::string              jobs;         // cmake --build --parallel N
    std::vector<std::string> only, skip;   // backend (target lang) filters
    std::vector<std::string> cmake_args;   // extra args for every configure
    bool                     fresh = false;
    bool                     wheel = false; // also run make_wheel.py (the expanded python backends)
    fs::path                 wheel_dir;     // shared --outdir for every make_wheel.py (implies wheel)
};

// Do this backend's generated projects carry a make_wheel.py? Only the two
// Python backends emit one.
static bool is_wheel_backend(const std::string &lang) {
    return lang == "python" || lang == "nanobind";
}

// The interpreter to run make_wheel.py with. Probed rather than assumed, in a
// platform-appropriate order: `python3` is the POSIX spelling, while on Windows
// it is usually the Store stub and `python` (or the `py` launcher) is the real
// one. Empty when none is on PATH.
static std::string find_python() {
#ifdef _WIN32
    const char *candidates[] = {"python", "python3", "py"};
#else
    const char *candidates[] = {"python3", "python"};
#endif
    for (const char *p : candidates) {
        if (have_tool(p)) {
            return p;
        }
    }
    return {};
}

static std::vector<std::string> split_list(const std::string &s) {
    std::vector<std::string> out;
    std::string::size_type   pos = 0;
    while (pos <= s.size()) {
        const auto comma = s.find(',', pos);
        const auto end   = (comma == std::string::npos) ? s.size() : comma;
        if (end > pos) {
            out.push_back(s.substr(pos, end - pos));
        }
        pos = end + 1;
    }
    return out;
}

// --only / --skip name backends the way the manifest does, so an alias
// ("js", "webassembly") means its backend here too.
static std::vector<std::string> canonical_langs(std::vector<std::string> langs) {
    for (auto &l : langs) {
        l = canonical_lang(l);
    }
    return langs;
}

// A job count as written on the command line: digits only, at least 1. The
// value ends up inside a `cmake --build --parallel N` command line, so anything
// else is rejected here rather than passed through to the shell.
static bool is_job_count(const std::string &s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos &&
           s.find_first_not_of('0') != std::string::npos;
}

// The core count for a bare `-j` (make's "as many as you have"). 0 — an
// unknowable hardware_concurrency — means "let CMake decide": an empty string
// leaves --parallel off entirely.
static std::string all_cores() {
    const unsigned n = std::thread::hardware_concurrency();
    return n ? std::to_string(n) : std::string{};
}

static bool contains(const std::vector<std::string> &v, const std::string &s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

// The interpreter a target's wheel is built FOR. A wheel is tagged for whatever
// interpreter runs make_wheel.py, so a manifest that pins "python" must pin it
// here too — configuring CMake with python3.11 and then packaging with the
// probed python3.12 would produce a cp312 wheel from a 3.11 build. A bare
// version becomes pythonX.Y, resolved on PATH like any other command.
static std::string target_python(const TargetEntry &t, const std::string &fallback) {
    if (t.python.empty()) {
        return fallback;
    }
    return t.python.find_first_not_of("0123456789.") == std::string::npos ? "python" + t.python
                                                                          : t.python;
}

static int run_build(const BuildOptions &opt) {
    const Manifest m            = load(opt.manifest);
    const fs::path manifest_dir = fs::absolute(opt.manifest).parent_path();
    const fs::path gen_dir = opt.gen_dir.empty() ? manifest_dir / "gen" : opt.gen_dir;
    const fs::path bindings_dir =
        opt.bindings_dir.empty() ? manifest_dir / "bindings" : opt.bindings_dir;

    if (opt.fresh) {
        fs::remove_all(gen_dir);
        fs::remove_all(bindings_dir);
    }

    // Configure/build fragments shared by every CMake invocation.
    std::string conf;
    for (const auto &a : opt.cmake_args) {
        conf += " " + q(a);
    }
    if (!opt.p2996_root.empty()) {
        conf += " " + q("-DCLANG_P2996_ROOT=" + opt.p2996_root);
    }
    const std::string par = opt.jobs.empty() ? "" : " --parallel " + q(opt.jobs);

    auto cmake_build = [&](const fs::path &src, const std::string &extra = "") {
        return run_cmd("cmake -S " + q(src) + " -B " + q(src / "build") + conf + extra) == 0 &&
               run_cmd("cmake --build " + q(src / "build") + par) == 0;
    };

    // 1. generator project sources.
    emit_generator_project(m, gen_dir);

    // 2. build and run the generator (clang-p2996).
    std::fprintf(stderr, "== building the generator\n");
    if (!cmake_build(gen_dir)) {
        std::fprintf(stderr, "rosetta_gen: generator build failed\n");
        return 1;
    }
    const fs::path generator = find_generator(gen_dir.parent_path());
    if (generator.empty()) {
        std::fprintf(stderr, "rosetta_gen: generator binary not found beside %s\n",
                     gen_dir.string().c_str());
        return 1;
    }
    std::fprintf(stderr, "== generating bindings -> %s\n", bindings_dir.string().c_str());
    if (run_cmd(q(generator) + " " + q(bindings_dir)) != 0) {
        std::fprintf(stderr, "rosetta_gen: binding generation failed\n");
        return 1;
    }

    // 2b. agent context (AGENTS.md / CLAUDE.md / ...), when the manifest asks.
    // Needs only what generation wrote, so a failing backend build below does
    // not stop it.
    if (m.agents.enabled) {
        std::fprintf(stderr, "== writing agent context\n");
        if (write_agent_context(m, opt.manifest, bindings_dir) != 0) {
            return 1;
        }
    }

    // 3. build each declared backend.
    std::vector<std::pair<std::string, std::string>> results; // backend -> verdict
    bool failed = false;
    auto record = [&](const std::string &b, const std::string &v) {
        results.emplace_back(b, v);
    };
    auto attempt = [&](const std::string &b, bool ok, const std::string &what = "") {
        if (ok) {
            record(b, "OK" + what);
        } else {
            record(b, "FAILED" + what);
            failed = true;
        }
    };

    // Does THIS target package? A target's own "wheel" / "wheel_dir" says so —
    // a project that always ships states it once instead of on every command
    // line — and --wheel turns it on for every wheel-capable target. The flag
    // only ever moves toward doing MORE, so a target saying false cannot disarm
    // a --wheel that was typed. A "wheel_dir" implies wheeling, as the flag does.
    const auto wants_wheel = [&opt](const TargetEntry &t) {
        return is_wheel_backend(t.lang) && (opt.wheel || t.wheel || !t.wheel_dir.empty());
    };
    // Where this target's wheels go. --wheel-dir overrides every target's own,
    // which is what makes "collect them all in one place" a one-flag decision.
    // Resolved against the *invocation* cwd, before any per-backend run_cmd
    // changes directory — make_wheel.py chdirs to its own location, so a
    // relative --outdir would land inside the binding dir and defeat the point.
    const auto wheel_outdir = [&opt](const TargetEntry &t) {
        const std::string d = opt.wheel_dir.empty() ? t.wheel_dir : opt.wheel_dir.string();
        return d.empty() ? std::string{} : " --outdir " + q(fs::absolute(fs::path(d)));
    };

    // The interpreter probe spawns a process, so it runs only when something is
    // actually going to package — and honours --only / --skip, since those are
    // the likelier reason no wheel backend survives to be built. A --wheel that
    // can never fire says so rather than doing nothing quietly.
    const auto surviving = [&](const TargetEntry &t) {
        return (opt.only.empty() || contains(opt.only, t.lang)) && !contains(opt.skip, t.lang);
    };
    const bool any_wheel = std::any_of(m.targets.begin(), m.targets.end(),
                                       [&](const TargetEntry &t) {
                                           return wants_wheel(t) && surviving(t);
                                       });
    const std::string python = any_wheel ? find_python() : std::string{};
    if (opt.wheel && !any_wheel) {
        std::fprintf(stderr,
                     "rosetta_gen: --wheel has no effect — no python / nanobind "
                     "target is being built\n");
    }

    std::vector<std::string> done; // a lang may appear once per manifest only, but be safe
    for (const auto &t : m.targets) {
        const std::string &lang = t.lang;
        if (contains(done, lang)) {
            continue;
        }
        done.push_back(lang);
        if (!opt.only.empty() && !contains(opt.only, lang)) {
            continue;
        }
        if (contains(opt.skip, lang)) {
            record(lang, "SKIPPED (--skip)");
            continue;
        }
        const fs::path dir = bindings_dir / lang;
        if (!fs::exists(dir)) {
            record(lang, "SKIPPED (nothing generated)");
            continue;
        }
        std::fprintf(stderr, "== building %s\n", lang.c_str());

        if (lang == "html" || lang == "markdown" || lang == "typescript" ||
            lang == "paraview" || lang == "openapi" || lang == "json-schema") {
            record(lang, "OK (nothing to compile)");
        } else if (lang == "node") {
            if (!have_tool("npm")) {
                record(lang, "SKIPPED (npm not found)");
                continue;
            }
            std::string build = "npm run build";
            if (!opt.p2996_root.empty()) {
                build += " -- " + q("--CDCLANG_P2996_ROOT=" + opt.p2996_root);
            }
            attempt(lang, run_cmd("npm install", dir) == 0 && run_cmd(build, dir) == 0);
        } else if (lang == "wasm") {
            if (!have_tool("emcc")) {
                record(lang, "SKIPPED (emcc not found — activate emsdk)");
                continue;
            }
            std::string extra;
            for (const auto &a : opt.cmake_args) {
                extra += " " + q(a);
            }
            attempt(lang, run_cmd("emcmake cmake -S " + q(dir) + " -B " + q(dir / "build") +
                                  extra) == 0 &&
                              run_cmd("cmake --build " + q(dir / "build") + par) == 0);
        } else if (lang == "julia") {
            // the generated CMake locates JlCxx by running julia (CxxWrap.prefix_path())
            if (!have_tool("julia")) {
                record(lang, "SKIPPED (julia not found)");
                continue;
            }
            attempt(lang, cmake_build(dir));
        } else if (lang == "csharp") {
            if (!cmake_build(dir)) {
                attempt(lang, false);
            } else if (!have_tool("dotnet")) {
                record(lang, "OK (native only — dotnet not found)");
            } else {
                attempt(lang, run_cmd("dotnet build " + q(t.name + ".csproj"), dir) == 0,
                        " (dotnet)");
            }
        } else if (lang == "java") {
            if (!cmake_build(dir)) {
                attempt(lang, false);
            } else if (!have_tool("mvn")) {
                record(lang, "OK (native only — mvn not found)");
            } else {
                attempt(lang, run_cmd("mvn -q package", dir) == 0, " (mvn)");
            }
        } else if (lang == "qt" || lang == "qml") {
            std::string extra;
            if (!opt.qt_dir.empty()) {
                extra = " " + q("-DQT_DIR=" + opt.qt_dir);
            }
            attempt(lang, cmake_build(dir, extra));
        } else {
            // python, nanobind, rest, json, lua, imgui, …
            if (!cmake_build(dir)) {
                attempt(lang, false);
            } else if (!wants_wheel(t)) {
                attempt(lang, true);
            } else if (target_python(t, python).empty()) {
                record(lang, "OK (no wheel — no python interpreter found)");
            } else {
                // The wheel is a second, independent build: scikit-build-core
                // re-runs this same CMakeLists in its own tree (SKBUILD set),
                // so it neither reuses nor disturbs the build/ dir above.
                std::fprintf(stderr, "== packaging %s\n", lang.c_str());
                attempt(lang,
                        run_cmd(q(target_python(t, python)) + " make_wheel.py" + wheel_outdir(t),
                                dir) == 0,
                        " (wheel)");
            }
        }
    }

    std::fprintf(stderr, "\n== summary\n");
    for (const auto &[b, v] : results) {
        std::fprintf(stderr, "   %-20s %s\n", b.c_str(), v.c_str());
    }
    return failed ? 1 : 0;
}

const char *kBuildOptions =
    "  --gen-dir DIR            generator project dir   (default: <manifest dir>/gen)\n"
    "  --bindings-dir DIR       generated bindings dir  (default: <manifest dir>/bindings)\n"
    "  --clang-p2996-root PATH  -DCLANG_P2996_ROOT for every CMake configure\n"
    "  --qt-dir PATH            -DQT_DIR for the qt / qml builds\n"
    "  --only a,b / --skip a,b  restrict the backend builds to / exclude these\n"
    "                           (aliases accepted: js, javascript, webassembly, py)\n"
    "  --cmake-arg ARG          extra argument for every CMake configure (repeatable)\n"
    "  --jobs N, -jN            parallel build jobs (bare -j: one per core)\n"
    "  --fresh                  wipe the gen and bindings dirs first\n"
    "  --wheel                  also build a Python wheel for the python /\n"
    "                           nanobind targets (runs their make_wheel.py;\n"
    "                           wheels land in <bindings>/<lang>/dist)\n"
    "  --wheel-dir DIR          collect every wheel in DIR instead of a per-backend\n"
    "                           dist/ (implies --wheel)\n";

static void print_build_usage(std::FILE *to) {
    std::fprintf(to, "usage: rosetta_gen --build <manifest.json> [options]\n%s", kBuildOptions);
}

int build_main(int argc, char **argv) {
    BuildOptions opt;
    for (int i = 2; i < argc; ++i) {
        const std::string a    = argv[i];
        auto              next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "rosetta_gen: %s needs a value\n", a.c_str());
                print_build_usage(stderr);
                std::exit(1);
            }
            return argv[++i];
        };
        if (a == "--gen-dir") {
            opt.gen_dir = next();
        } else if (a == "--bindings-dir") {
            opt.bindings_dir = next();
        } else if (a == "--clang-p2996-root") {
            opt.p2996_root = next();
        } else if (a == "--qt-dir") {
            opt.qt_dir = next();
        } else if (a == "--only") {
            opt.only = canonical_langs(split_list(next()));
        } else if (a == "--skip") {
            opt.skip = canonical_langs(split_list(next()));
        } else if (a == "--cmake-arg") {
            opt.cmake_args.push_back(next());
        } else if (a == "--jobs" || a.rfind("-j", 0) == 0) {
            // make-style spellings, all equivalent: `--jobs 8`, `-j8`, `-j 8`.
            // A bare `-j` (nothing attached, no digits following) means "use
            // every core", as it does for make.
            std::string n;
            if (a == "--jobs") {
                n = next();
            } else if (a.size() > 2) {
                n = a.substr(2);
            } else if (i + 1 < argc && is_job_count(argv[i + 1])) {
                n = next();
            } else {
                n = all_cores();
            }
            if (!n.empty() && !is_job_count(n)) {
                std::fprintf(stderr, "rosetta_gen: %s needs a positive job count, got %s\n",
                             a.c_str(), n.c_str());
                print_build_usage(stderr);
                return 1;
            }
            opt.jobs = n;
        } else if (a == "--fresh") {
            opt.fresh = true;
        } else if (a == "--wheel") {
            opt.wheel = true;
        } else if (a == "--wheel-dir") {
            opt.wheel_dir = next();
            opt.wheel     = true; // asking where the wheels go is asking for wheels
        } else if (a == "-h" || a == "--help") {
            print_build_usage(stdout);
            return 0;
        } else if (a[0] == '-') {
            std::fprintf(stderr, "rosetta_gen: unknown --build option %s\n", a.c_str());
            print_build_usage(stderr);
            return 1;
        } else if (opt.manifest.empty()) {
            opt.manifest = a;
        } else {
            std::fprintf(stderr, "rosetta_gen: unexpected argument %s\n", a.c_str());
            print_build_usage(stderr);
            return 1;
        }
    }
    if (opt.manifest.empty()) {
        print_build_usage(stderr);
        return 1;
    }
    if (!fs::exists(opt.manifest)) {
        std::fprintf(stderr, "rosetta_gen: manifest not found: %s\n",
                     opt.manifest.string().c_str());
        return 1;
    }
    try {
        return run_build(opt);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "rosetta_gen: %s\n", e.what());
        return 1;
    }
}
