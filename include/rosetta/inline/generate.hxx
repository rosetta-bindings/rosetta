namespace rosetta {

    namespace gen_detail {

        inline void write_file(const std::filesystem::path &path, std::string_view content) {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path) << content;
        }

        // write_file + the executable bit, for the shell scripts a backend emits
        // (the wheel builders). Permissions are added, not replaced, so the
        // user's umask still decides the read/write bits.
        inline void write_script(const std::filesystem::path &path, std::string_view content) {
            write_file(path, content);
            std::error_code ec; // best effort: a filesystem without exec bits is not fatal
            std::filesystem::permissions(path,
                                         std::filesystem::perms::owner_exec |
                                             std::filesystem::perms::group_exec |
                                             std::filesystem::perms::others_exec,
                                         std::filesystem::perm_options::add, ec);
        }

        // Substitute {{KEY}} placeholders. Plain string scan — no escapes.
        // (Named `subst`, not `render`, so it isn't shadowed by Backend::render
        // when called unqualified inside a backend's emit().)
        inline std::string
        subst(std::string_view                                                     tmpl,
              std::initializer_list<std::pair<std::string_view, std::string_view>> vars) {
            std::string out{tmpl};
            for (const auto &[k, v] : vars) {
                std::string needle = "{{" + std::string(k) + "}}";
                for (std::string::size_type pos = 0;
                     (pos = out.find(needle, pos)) != std::string::npos; pos += v.size()) {
                    out.replace(pos, needle.size(), v);
                }
            }
            return out;
        }

        // Look up a type-erased annotation by type in a GenClass/GenField's
        // `annotations`. Returns nullptr if absent. Lets a backend read its own
        // annotation kinds without the core ever naming them.
        template <class A> inline const A *find_annotation(const std::vector<std::any> &anns) {
            for (const auto &a : anns) {
                if (const A *p = std::any_cast<A>(&a)) {
                    return p;
                }
            }
            return nullptr;
        }

        // ---- portable integer spelling -----------------------------------------
        //
        // A type is reflected CANONICAL: std::size_t, std::ptrdiff_t and (on
        // Linux) std::uint64_t / std::int64_t come out as `unsigned long` /
        // `long`, the LP64 types they alias on macOS and Linux. Spelled that way,
        // a generated binding does not compile on Windows (LLP64), where long is
        // 32-bit and size_t is `unsigned long long`: the exact-signature casts
        // that pick an overload (static_cast<R (T::*)(unsigned long)>) match
        // nothing (MSVC C2440). The alias is gone by the time the type is
        // reflected, so spell those two types back as the aliases they almost
        // always come from — identical to them where the binding was generated,
        // and right on Windows too. The cost is a header that literally says
        // `unsigned long` (rare outside platform code), which then becomes
        // size_t on Windows.
        //
        // Only on hosts where long is as wide as size_t: generated on Windows,
        // `long` really is 32-bit and is left alone. `long long`, `unsigned long
        // long` and `long double` are the same everywhere and never touched.
        constexpr bool is_ident_char(char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_';
        }

        constexpr std::string portable_integers(std::string s) {
            if constexpr (sizeof(long) != sizeof(std::size_t)) {
                return s;
            }
            // the identifier starting at or after `pos` (spaces skipped), and its end
            auto next_word = [&](std::size_t pos) {
                while (pos < s.size() && s[pos] == ' ') {
                    ++pos;
                }
                std::size_t end = pos;
                while (end < s.size() && is_ident_char(s[end])) {
                    ++end;
                }
                return std::pair{s.substr(pos, end - pos), end};
            };
            std::string out;
            std::size_t i = 0;
            while (i < s.size()) {
                if (!is_ident_char(s[i]) || (i > 0 && is_ident_char(s[i - 1]))) {
                    out += s[i++];
                    continue;
                }
                auto [w, end] = next_word(i);
                if (w == "unsigned") {
                    auto [w2, end2] = next_word(end);
                    if (w2 == "long") {
                        auto [w3, end3] = next_word(end2);
                        if (w3 == "long") { // unsigned long long: portable as is
                            out += s.substr(i, end3 - i);
                            i = end3;
                        } else {
                            out += "std::size_t";
                            i = w3 == "int" ? end3 : end2;
                        }
                        continue;
                    }
                } else if (w == "long") {
                    auto [w2, end2] = next_word(end);
                    if (w2 == "long" || w2 == "double") { // long long, long double
                        out += s.substr(i, end2 - i);
                        i = end2;
                    } else {
                        out += "std::ptrdiff_t";
                        i = w2 == "int" ? end2 : end;
                    }
                    continue;
                }
                out += w;
                i = end;
            }
            return out;
        }

        // ---- structural type spelling ------------------------------------------
        //
        // std::meta::display_string_of() is NOT a C++ spelling. For a class
        // template specialization it renders the template-id with every argument
        // stripped of its namespaces:
        //
        //     Horizon<std::vector<lookup::math::Point2D>>
        //         -> "Horizon<vector<Point2D, allocator<Point2D>>>"
        //
        // Prefixing that with the OUTER class's namespace — which is all the
        // scope walk can do — produces
        // `lookup::…::Horizon<vector<Point2D, allocator<Point2D>>>`: the outer
        // name is right and every argument is unresolvable. The expanded
        // backends normally paper over bare identifiers with `using namespace`
        // directives, but those only cover the namespaces of BOUND types
        // (using_namespaces_of), so nothing rescues the `std::` half — and
        // binding more classes cannot ever fix it.
        //
        // So spell the type STRUCTURALLY instead: walk template_of /
        // template_arguments_of and qualify each argument recursively, the same
        // way sequence_spelling() / marshal_spelling() already compose theirs by
        // hand. Every backend and every future templated bind gets it right.
        //
        // Note this deliberately keeps defaulted template arguments
        // (std::vector<T, std::allocator<T>>): they are what the reflection
        // reports, they name the same type, and dropping them would mean knowing
        // each template's defaults.

        // Is `id` a namespace name reserved to the implementation? libc++ puts
        // everything in the inline namespace `std::__1`, and the fork exposes no
        // is_inline_namespace() to detect it properly — so emitting the walked
        // scope verbatim would produce `std::__1::vector`, which is correct here
        // and breaks the moment the generated source is built against libstdc++
        // or MSVC (the whole point of the expanded backends). A leading
        // underscore is reserved to the implementation at namespace scope, so
        // user code cannot legally declare one and skipping these is safe.
        consteval bool is_reserved_namespace_name(std::string_view id) {
            return !id.empty() && id.front() == '_';
        }

        // "a::b::" for a type declared in a::b — enclosing namespaces AND
        // classes, minus any implementation-reserved namespace. Empty at global
        // scope. `r` may be a type or a template.
        consteval std::string scope_prefix_of(std::meta::info r) {
            std::vector<std::string_view> parts;
            std::meta::info               scope = std::meta::parent_of(r);
            while (std::meta::has_identifier(scope) &&
                   (std::meta::is_namespace(scope) || std::meta::is_type(scope))) {
                const std::string_view id = std::meta::identifier_of(scope);
                if (!(std::meta::is_namespace(scope) && is_reserved_namespace_name(id))) {
                    parts.push_back(id);
                }
                scope = std::meta::parent_of(scope);
            }
            std::string out;
            for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                out += std::string(*it) + "::";
            }
            return out;
        }

        // A fully qualified, compilable C++ spelling for the type `ty`.
        consteval std::string qualified_type_spelling(std::meta::info ty) {
            ty = std::meta::dealias(ty);

            // Peel cv / reference / pointer so the qualification lands on the
            // underlying type, which is the part display_string_of gets wrong.
            //
            // Known gap: a CONST POINTER template argument (`T *const`) comes out
            // as `T *`, losing the pointer's own constness — telling it apart
            // from pointer-to-const (`const T *`, which IS handled) needs a real
            // declarator printer that tracks suffix position. Left alone
            // deliberately: it has never appeared as a bound class's template
            // argument, and every shape that has is now exact rather than
            // uniformly wrong.
            if (std::meta::is_lvalue_reference_type(ty)) {
                return qualified_type_spelling(std::meta::remove_reference(ty)) + " &";
            }
            if (std::meta::is_rvalue_reference_type(ty)) {
                return qualified_type_spelling(std::meta::remove_reference(ty)) + " &&";
            }
            if (std::meta::is_pointer_type(ty)) {
                return qualified_type_spelling(std::meta::remove_pointer(ty)) + " *";
            }
            if (std::meta::is_const_type(ty)) {
                return "const " + qualified_type_spelling(std::meta::remove_const(ty));
            }

            // A template-id: qualify the template, then each argument.
            if (std::meta::has_template_arguments(ty)) {
                const std::meta::info tmpl = std::meta::template_of(ty);
                std::string out = scope_prefix_of(tmpl) + std::string(std::meta::identifier_of(tmpl));
                out += "<";
                bool first = true;
                for (const std::meta::info arg : std::meta::template_arguments_of(ty)) {
                    if (!first) {
                        out += ", ";
                    }
                    first = false;
                    // A non-type argument (SpatialFieldND<2>) is a value, not a
                    // type: its display spelling is the literal and needs no
                    // qualification.
                    out += std::meta::is_type(arg) ? qualified_type_spelling(arg)
                                                   : std::string(rosetta::display_type(arg));
                }
                return out + ">";
            }

            // A builtin (`int`, `double`) has no identifier and no scope; its
            // display spelling is already the C++ one.
            if (!std::meta::has_identifier(ty)) {
                return portable_integers(std::string(rosetta::display_type(ty)));
            }
            return scope_prefix_of(ty) + std::string(std::meta::identifier_of(ty));
        }

        // Reflected name of T as a runtime string. A plain class/enum yields its
        // bare identifier ("Point"); a template specialization
        // (Eigen::SparseMatrix<double>, pmp::Matrix<float, 3, 1>) has no
        // identifier, so fall back to its full display spelling — identifier_of
        // would otherwise be a hard constant-evaluation error.
        template <typename T> inline std::string class_name() {
            constexpr const char *n = rosetta::static_string(
                std::meta::has_identifier(^^T) ? std::string(std::meta::identifier_of(^^T))
                                               : rosetta::display_type(^^T));
            return std::string(n);
        }

        // Enclosing-namespace spelling of T as a runtime string: "" for a global
        // type, "space" for space::Vector3, "a::b" for a::b::T. Walks parent
        // scopes via reflection, stopping at the (identifier-less) global
        // namespace. The *-expanded backends emit a `using namespace` for each
        // distinct namespace so they can keep spelling bound types by their
        // unqualified identifier (see using_namespaces_of()).
        template <typename T> inline std::string class_namespace() {
            constexpr const char *n = rosetta::static_string([] consteval -> std::string {
                std::vector<std::string_view> parts;
                std::meta::info               scope = std::meta::parent_of(^^T);
                while (std::meta::is_namespace(scope) && std::meta::has_identifier(scope)) {
                    parts.push_back(std::meta::identifier_of(scope));
                    scope = std::meta::parent_of(scope);
                }
                std::string out;
                for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
                    if (!out.empty()) {
                        out += "::";
                    }
                    out += *it;
                }
                return out;
            }());
            return std::string(n);
        }

        // Namespace-qualified spelling of T ("arch::sinv::Data"; the bare
        // identifier for a global type). This is what GenType::object_qualified
        // carries, i.e. how a backend spells the type of a field, parameter or
        // return — so it must be compilable for a template specialization too,
        // and goes through the same structural spelling as
        // qualified_class_name(). (It used to concatenate class_namespace() with
        // class_name(), inheriting the latter's display-string fallback and its
        // stripped template arguments.)
        template <typename T> inline std::string ns_qualified_name() {
            constexpr const char *n =
                rosetta::static_string(qualified_type_spelling(^^T));
            return std::string(n);
        }

    } // namespace gen_detail

    // ------------------------------------------------------------------------
    // IR accessors — PUBLIC. Every backend spells a bound type through these,
    // and docs/EXTENDING_BACKEND.md documents them to out-of-tree backend
    // authors, so they are API, not detail: they live in rosetta:: rather than
    // in gen_detail:: for the same reason Backend / register_backend do. The
    // built-in backends reach them by unqualified lookup from inside
    // gen_detail; the pre-2026-08 `rosetta::gen_detail::` spellings still
    // resolve (see the compatibility block below).
    // ------------------------------------------------------------------------

    // The qualified C++ spelling of a bound class, for emitted code. Always
    // unambiguous — unlike the unqualified `name`, which needs the
    // `using namespace` directives and breaks down as soon as two bound
    // namespaces declare the same identifier (the "expose" rename case).
    inline std::string qualified_of(const GenClass &k) {
        // Prefers GenClass::qualified, which also carries the enclosing
        // *classes* — a nested class has an empty `name_space`, so the
        // namespace-only spelling would emit the bare identifier and fail
        // to compile. Falls back to `name_space::name` for hand-built IR.
        if (!k.qualified.empty()) {
            return k.qualified;
        }
        return k.name_space.empty() ? k.name : k.name_space + "::" + k.name;
    }

    // The host-language-visible name of a bound class: the manifest
    // "expose" override when set, else the reflected identifier. Falls back
    // to `name` so hand-built GenClass values (tests, render callers) keep
    // working without filling `expose`.
    inline std::string exposed_of(const GenClass &k) {
        return k.expose.empty() ? k.name : k.expose;
    }

    // Same pair for an enumeration. Prefers GenEnum::qualified, which also
    // carries the enclosing *classes* — a nested enum has an empty
    // `name_space`, so the namespace-only spelling would emit the bare
    // identifier and fail to compile. Falls back to `name_space::name` for
    // hand-built IR that leaves `qualified` empty.
    inline std::string qualified_of(const GenEnum &e) {
        if (!e.qualified.empty()) {
            return e.qualified;
        }
        return e.name_space.empty() ? e.name : e.name_space + "::" + e.name;
    }

    inline std::string exposed_of(const GenEnum &e) {
        return e.expose.empty() ? e.name : e.expose;
    }

    // Does this IR type name that bound class / enumeration? Compares the
    // QUALIFIED spelling when the IR carries it — `object` alone cannot tell
    // two bound types apart once they share an unqualified identifier (the
    // "expose" rename case) — and falls back to the bare identifier so
    // hand-built IR (tests, render() callers) keeps resolving. Public with the
    // rest of the cluster: it is what exposed_object_of() is built from, it
    // takes nothing but public IR types, and holding it back would have split
    // one group of six accessors across two namespaces.
    template <typename K> inline bool names_type(const GenType &t, const K &k) {
        return t.object_qualified.empty() ? (k.name == t.object)
                                          : (qualified_of(k) == t.object_qualified);
    }

    // The host-language name of the class / enumeration an IR type names:
    // its "expose" override when it is bound, else the reflected identifier
    // the IR carries. Every backend that prints a bound type's name in
    // generated host-language text (a TypeScript class, a C# / Java type, a
    // doc cross-reference) should go through this, so a renamed type is
    // named consistently everywhere it appears.
    inline std::string exposed_object_of(const GenType &t, const GenContext &c) {
        for (const auto &k : c.classes) {
            if (names_type(t, k)) {
                return exposed_of(k);
            }
        }
        for (const auto &e : c.enums) {
            if (names_type(t, e)) {
                return exposed_of(e);
            }
        }
        return t.object;
    }

    namespace gen_detail {

        // DEPRECATED spellings. Until 2026-08 the six accessors above lived in
        // gen_detail, and docs/EXTENDING_BACKEND.md told out-of-tree backend
        // authors to write `using rosetta::gen_detail::qualified_of;` — a
        // "detail" namespace documented as an extension point, which is the
        // contradiction the promotion resolves. These keep that spelling
        // compiling; they name the same functions, not copies. In-tree callers
        // need nothing: a backend sits inside gen_detail, so unqualified
        // `exposed_of(k)` finds the enclosing rosetta:: one either way.
        using rosetta::exposed_object_of;
        using rosetta::exposed_of;
        using rosetta::names_type;
        using rosetta::qualified_of;

        // -------- shared CMake fragment --------

        // Defaults used when the manifest does not set a field. The cache vars
        // below stay overridable at configure time regardless. The compiler /
        // stdlib defaults are CMake expressions deriving from CLANG_P2996_ROOT, so
        // setting only cpp26_root moves all three together.
        constexpr std::string_view DEFAULT_CPP26_ROOT = "$ENV{HOME}/devs/c++/clang-p2996/build";
        constexpr std::string_view DEFAULT_CPP26_CXX  = "${CLANG_P2996_ROOT}/bin/clang++";
        constexpr std::string_view DEFAULT_CPP26_CC   = "${CLANG_P2996_ROOT}/bin/clang";
        constexpr std::string_view DEFAULT_CPP26_LIB  = "${CLANG_P2996_ROOT}/lib";
        // Default Qt 6 prefix for the qt / qml CMakeLists.
        constexpr std::string_view DEFAULT_QT_DIR = "$ENV{HOME}/Qt/6.8.3/macos";
        // Default distribution version for the packaging artifacts (the wheel
        // pyproject.toml) when the manifest sets no "version".
        constexpr std::string_view DEFAULT_DIST_VERSION = "0.1.0";

        // {{CPP26_*}} placeholders are substituted by render_meta(), which lists
        // HEADER_BLOCK before them so the placeholders introduced here resolve.
        // The thin backends' link options reference ${ROSETTA_STDLIB}.
        constexpr std::string_view CMAKE_HEADER =
            R"CMK(# Generated by rosetta::generate — do not edit by hand.
cmake_minimum_required(VERSION 3.28)

set(CLANG_P2996_ROOT "{{CPP26_ROOT}}"
    CACHE PATH "C++26 / P2996 reflection toolchain root (clang-p2996 build dir)")
set(ROSETTA_CXX_COMPILER "{{CPP26_CXX}}"
    CACHE FILEPATH "C++26 / P2996 C++ compiler")
set(ROSETTA_C_COMPILER "{{CPP26_CC}}"
    CACHE FILEPATH "C++26 / P2996 C compiler")
set(ROSETTA_STDLIB "{{CPP26_LIB}}"
    CACHE PATH "Directory holding the fork's libc++ / libc++abi (-L and -rpath)")
# Reflection compiler: an explicit -DCMAKE_CXX_COMPILER wins; otherwise the
# clang-p2996 fork above when it is installed; otherwise CMake's default
# compiler, which must then be GCC 16+.
if(NOT CMAKE_CXX_COMPILER)
    if(IS_ABSOLUTE "${ROSETTA_CXX_COMPILER}")
        set(_rosetta_cxx "${ROSETTA_CXX_COMPILER}")
    else()
        find_program(_rosetta_cxx NAMES "${ROSETTA_CXX_COMPILER}")
    endif()
    if(_rosetta_cxx AND EXISTS "${_rosetta_cxx}")
        set(CMAKE_C_COMPILER   "${ROSETTA_C_COMPILER}")
        set(CMAKE_CXX_COMPILER "${_rosetta_cxx}")
    else()
        message(STATUS "rosetta: no clang-p2996 at ${ROSETTA_CXX_COMPILER} "
                       "— using the default C++ compiler (needs GCC 16+)")
    endif()
endif()
)CMK";

        // Compiler / linker flag fragments shared by every reflection backend, so
        // the flag set lives in one place. Injected as {{REFLECTION_FLAGS}} /
        // {{STDLIB_LINK}} by render_meta() into a target_compile_options /
        // target_link_options call the template still owns (it names the target).
        //   REFLECTION_FLAGS — turn on the p2996 reflection + annotation front-end.
        //   STDLIB_LINK      — link the fork's libc++/libc++abi (-L/-rpath ROSETTA_STDLIB).
        //
        // Both are generator expressions keyed on the compiler, because the
        // header runs before project() and the compiler is only known after:
        // GCC 16+ needs -freflection (annotations included) and its own
        // libstdc++; clang-p2996 needs its flag set and the fork's libc++.
        constexpr std::string_view REFLECTION_FLAGS =
            "\"$<$<CXX_COMPILER_ID:GNU>:-freflection;-fconstexpr-ops-limit=68719476736;"
            "-fconstexpr-loop-limit=1000000000>\"\n"
            "    \"$<$<NOT:$<CXX_COMPILER_ID:GNU>>:-freflection;-freflection-latest;"
            "-fexperimental-library;-fannotation-attributes>\"";
        constexpr std::string_view STDLIB_LINK =
            "\"$<$<NOT:$<CXX_COMPILER_ID:GNU>>:-nostdlib++;-L${ROSETTA_STDLIB};"
            "-Wl,-rpath,${ROSETTA_STDLIB};-lc++;-lc++abi>\"";

        // -------- shared render helpers (used by every backend) --------

        // Append `#include "h"` to `out`, skipping empties and any header already
        // present. The dedup primitive every backend's include-collection uses (a
        // class and enum may share a header; backends prepend their own framework
        // includes first). Backends keep a one-line `add` lambda over this.
        inline void append_include(std::string &out, const std::string &h) {
            if (h.empty()) {
                return;
            }
            const std::string line = "#include \"" + h + "\"\n";
            if (out.find(line) == std::string::npos) {
                out += line;
            }
        }

        // One `#include "..."` line per class / enum — shared by every backend.
        // Headers are de-duplicated (a class and enum may share a header).
        // rosetta's annotations are included first so user headers that carry
        // `[[ = rosetta::doc{...} ]]` annotations parse (they don't include
        // rosetta themselves).
        inline std::string using_namespaces_of(const GenContext &c); // defined below

        // --- Module init (manifest "module_init") -------------------------------
        // The statements a backend runs at the top of its module entry point,
        // one per line at `indent`, each terminated (the manifest writes
        // expressions, not statements — a trailing ';' is accepted and not
        // doubled). Empty when the manifest declared none, so a backend can
        // prepend the result unconditionally.
        inline std::string init_block(const GenContext &c, const std::string &indent = "    ") {
            if (c.init_statements.empty()) {
                return {};
            }
            std::string s = indent + "// Module init (manifest \"module_init\").\n";
            for (const std::string &st : c.init_statements) {
                const std::string trimmed = st.find_last_not_of(" \t") == std::string::npos
                                                ? st
                                                : st.substr(0, st.find_last_not_of(" \t") + 1);
                s += indent + trimmed + (trimmed.ends_with(";") ? "" : ";") + "\n";
            }
            return s;
        }

        // `#include` lines for the headers those statements need. Same quoted
        // form as the bound classes' headers, so one include path serves both.
        inline std::string init_includes(const GenContext &c) {
            std::string s;
            for (const std::string &h : c.init_headers) {
                s += "#include \"" + h + "\"\n";
            }
            return s;
        }


        inline std::string includes_of(const GenContext &c) {
            std::string s   = "#include <rosetta/annotations.h>\n";
            auto        add = [&](const std::string &h) { append_include(s, h); };
            for (const auto &k : c.classes) {
                add(k.header);
            }
            for (const auto &e : c.enums) {
                add(e.header);
            }
            for (const auto &f : c.functions) {
                add(f.header);
            }
            s += init_includes(c); // manifest "module_init" (see init_block)
            // `using namespace` for namespaced user types, emitted right after the
            // class headers (so T is complete) and *before* everything below that
            // spells T unqualified — the annotation specializations here and the
            // backend's own bind_*<T> / trampoline code. Empty when all bound
            // types are global, so global-namespace projects are byte-identical.
            s += using_namespaces_of(c);
            // Out-of-line annotations: backends whose emitted .cpp re-walks the
            // type at its own compile time (python / node) need the
            // ann_json_source<T> specialization in their TU, or they would see
            // the empty primary and lose the side-car. Re-emit it here, after
            // the class headers (so T is complete). Backends that render purely
            // from GenClass ignore the unused specialization.
            std::string anns;
            for (const auto &k : c.classes) {
                if (k.annotations_json.empty()) {
                    continue;
                }
                std::string bytes;
                char        buf[16];
                for (unsigned char ch : k.annotations_json) {
                    std::snprintf(buf, sizeof buf, "char(0x%02x), ", ch);
                    bytes += buf;
                }
                const std::string kq = qualified_of(k); // unambiguous even when two
                                                        // bound classes share an identifier
                anns += "template <> inline constexpr auto rosetta::detail::ann_storage<" + kq +
                        "> =\n    std::to_array<char>({" + bytes + "'\\0'});\n" +
                        "template <> inline constexpr std::string_view rosetta::ann_json_source<" +
                        kq + "> =\n    std::string_view{rosetta::detail::ann_storage<" +
                        kq + ">.data(), rosetta::detail::ann_storage<" + kq +
                        ">.size() - 1};\n";
            }
            if (!anns.empty()) {
                s += "#include <rosetta/annotate.h>\n" + anns;
            }
            return s;
        }

        // The per-class reference docs, concatenated into the README body.
        inline std::string readme_body_of(const std::vector<GenClass> &classes) {
            std::string s;
            for (const auto &c : classes) {
                s += c.doc + "\n";
            }
            return s;
        }

        // `using namespace X;` lines for every distinct, non-global namespace the
        // bound classes/enums live in, in first-seen order. The *-expanded
        // backends spell bound types by their unqualified identifier; emitting
        // these directives after the includes lets a namespaced user library
        // (e.g. space::Vector3) bind without qualifying every spelling. Empty
        // when all bound types are global (matching the older examples).
        inline std::string using_namespaces_of(const GenContext &c) {
            std::vector<std::string> seen;
            auto                     add = [&](const std::string &ns) {
                if (!ns.empty() && std::find(seen.begin(), seen.end(), ns) == seen.end()) {
                    seen.push_back(ns);
                }
            };
            for (const auto &k : c.classes) {
                add(k.name_space);
            }
            for (const auto &e : c.enums) {
                add(e.name_space);
            }
            std::string s;
            for (const auto &ns : seen) {
                s += "using namespace " + ns + ";\n";
            }
            return s;
        }

        // CMake block linking the external user libraries (manifest "user_lib") into
        // a *native* binding target — one per entry, in the manifest's order, so a
        // library and the dependencies it needs link together. Honors each entry's
        // `link` ("shared" | "static"): it prefers that form but falls back to
        // whichever is actually present, and references the library by full path —
        // so a same-named project target is never linked by mistake, and the
        // static/shared choice is unambiguous (a bare -l<name> lets the linker, not
        // the manifest, decide). Resolution runs at CMake configure time; if neither
        // form exists yet (library not built), it falls back to a name-based link
        // resolved at build time. Returns "" when no user_lib is set.
        //
        // The block links whatever target ${ROSETTA_BINDING_TARGET} names; it
        // defaults to c.lib, so backends whose target IS c.lib just drop in
        // {{USER_LIB_BLOCK}}. Backends with a suffixed target (e.g. <lib>_qt,
        // <lib>_demo) set(ROSETTA_BINDING_TARGET <target>) right before it.
        //
        // WebAssembly does NOT use this (a native shared object cannot enter a wasm
        // module) — the wasm backends link the static archive directly.
        // True when a user source is a C translation unit (vendored zlib / rply /
        // libMeshb…), so the generated CMakeLists must enable_language(C).
        inline bool has_c_user_sources(const GenContext &c) {
            for (const auto &src : c.user_sources) {
                if (src.size() > 2 && src.compare(src.size() - 2, 2, ".c") == 0) {
                    return true;
                }
            }
            return false;
        }

        // set_source_files_properties block pinning the user sources to the
        // manifest's "cxx_standard". The generated binding TU keeps the
        // template's C++20 (the node runtime, e.g., is not C++17-clean); the
        // per-source -std lands after the target's standard flag on the
        // command line, so it wins for those files only. Empty when the
        // manifest is silent, asks for the stock 20, or there are no user
        // sources. C translation units (.c) are skipped — -std=c++NN is not
        // theirs.
        inline std::string user_sources_std_block(const GenContext &c) {
            if (c.cxx_standard.empty() || c.cxx_standard == "20" || c.user_sources.empty()) {
                return {};
            }
            std::string body;
            for (const auto &src : c.user_sources) {
                if (src.size() > 2 && src.compare(src.size() - 2, 2, ".c") == 0) {
                    continue;
                }
                body += "    " + src + "\n";
            }
            if (body.empty()) {
                return {};
            }
            std::string s;
            s += "# C++ standard of the user sources (manifest \"cxx_standard\") — the\n";
            s += "# generated binding TU stays C++20; this per-source -std wins over it.\n";
            s += "set_source_files_properties(\n" + body;
            s += "    PROPERTIES COMPILE_OPTIONS \"-std=c++" + c.cxx_standard + "\")";
            return s;
        }

        inline std::string user_lib_block(const GenContext &c) {
            if (c.user_libs.empty() && c.user_sources.empty() &&
                c.compile_definitions.empty() && c.link_options.empty() &&
                c.compile_options.empty()) {
                return {};
            }
            std::string s;
            // The user-sources, compile-definitions and user-lib parts all act on
            // ${ROSETTA_BINDING_TARGET}; establish it once (a suffixed-target
            // backend — <lib>_qt, <lib>_demo — sets it before this block, so only
            // default when unset).
            s += "\nif(NOT DEFINED ROSETTA_BINDING_TARGET)\n";
            s += "    set(ROSETTA_BINDING_TARGET " + c.lib + ")\n";
            s += "endif()\n";

            // User sources (manifest "user_sources"): the bound headers declare the
            // API; compile these translation units holding the bodies into the binding.
            if (!c.user_sources.empty()) {
                if (has_c_user_sources(c)) {
                    s += "# Some user sources are C (vendored zlib / rply / libMeshb…).\n";
                    s += "enable_language(C)\n";
                }
                s += "# User sources (manifest \"user_sources\") compiled into the binding.\n";
                s += "target_sources(${ROSETTA_BINDING_TARGET} PRIVATE\n";
                for (const auto &src : c.user_sources) {
                    s += "    " + src + "\n";
                }
                s += ")\n";
                const std::string src_std = user_sources_std_block(c);
                if (!src_std.empty()) {
                    s += src_std + "\n";
                }
            }

            // Preprocessor definitions (manifest "compile_definitions") applied to
            // the binding target — they reach the bound headers and user_sources
            // alike (e.g. GEOGRAM_USE_BUILTIN_DEPS, GEOGRAM_WITH_HLBFGS).
            if (!c.compile_definitions.empty()) {
                s += "# Definitions (manifest \"compile_definitions\") for the binding.\n";
                s += "target_compile_definitions(${ROSETTA_BINDING_TARGET} PRIVATE\n";
                for (const auto &def : c.compile_definitions) {
                    s += "    " + def + "\n";
                }
                s += ")\n";
            }

            // Extra compiler flags for this target (manifest target
            // "compile_options") — the compile-side twin of link_options.
            if (!c.compile_options.empty()) {
                s += "# Compiler flags (manifest target \"compile_options\") for the binding.\n";
                s += "target_compile_options(${ROSETTA_BINDING_TARGET} PRIVATE\n";
                for (const auto &opt : c.compile_options) {
                    s += "    \"" + opt + "\"\n";
                }
                s += ")\n";
            }

            // Extra linker flags for this target (manifest target "link_options") —
            // e.g. "-lnodefs.js" on a wasm target whose bound code mounts NODEFS.
            if (!c.link_options.empty()) {
                s += "# Linker flags (manifest target \"link_options\") for the binding.\n";
                s += "target_link_options(${ROSETTA_BINDING_TARGET} PRIVATE\n";
                for (const auto &opt : c.link_options) {
                    s += "    \"" + opt + "\"\n";
                }
                s += ")\n";
            }

            if (c.user_libs.empty()) {
                return s;
            }
            s += "\n# External user libraries (manifest \"user_lib\"): the bound headers only\n";
            s += "# declare the API; link the separately-compiled libraries holding the bodies\n";
            s += "# (yours, plus the ones it depends on — listed in link order). `link`\n";
            s += "# (\"shared\" | \"static\") picks the preferred form; we fall back to whichever\n";
            s += "# is present and reference it by full path.\n";
            s += "set(_rosetta_rpath \"\")\n";
            for (std::size_t i = 0; i < c.user_libs.size(); ++i) {
                const UserLib    &u  = c.user_libs[i];
                const std::string n  = std::to_string(i);
                const std::string lk = u.link.empty() ? "shared" : u.link;
                s += "set(ROSETTA_USER_LIB_" + n + " \"" + u.name + "\")\n";
                s += "set(ROSETTA_USER_LIB_DIR_" + n + " \"" + u.dir + "\")\n";
                s += "set(ROSETTA_USER_LIB_LINK_" + n + " \"" + lk + "\")\n";
                s += "set(_rosetta_shared \"${ROSETTA_USER_LIB_DIR_" + n +
                     "}/${CMAKE_SHARED_LIBRARY_PREFIX}"
                     "${ROSETTA_USER_LIB_" + n + "}${CMAKE_SHARED_LIBRARY_SUFFIX}\")\n";
                s += "set(_rosetta_static \"${ROSETTA_USER_LIB_DIR_" + n +
                     "}/${CMAKE_STATIC_LIBRARY_PREFIX}"
                     "${ROSETTA_USER_LIB_" + n + "}${CMAKE_STATIC_LIBRARY_SUFFIX}\")\n";
                s += "if(ROSETTA_USER_LIB_LINK_" + n + " STREQUAL \"static\")\n";
                s += "    set(_rosetta_order \"${_rosetta_static}\" \"${_rosetta_shared}\")\n";
                s += "else()\n";
                s += "    set(_rosetta_order \"${_rosetta_shared}\" \"${_rosetta_static}\")\n";
                s += "endif()\n";
                s += "set(_rosetta_lib \"\")\n";
                s += "foreach(_cand IN LISTS _rosetta_order)\n";
                s += "    if(EXISTS \"${_cand}\")\n";
                s += "        set(_rosetta_lib \"${_cand}\")\n";
                s += "        break()\n";
                s += "    endif()\n";
                s += "endforeach()\n";
                s += "if(NOT _rosetta_lib)\n";
                s += "    set(_rosetta_lib \"-l${ROSETTA_USER_LIB_" + n +
                     "}\") # not built yet; resolved at build time\n";
                s += "endif()\n";
                s += "message(STATUS \"rosetta: ${ROSETTA_BINDING_TARGET} links user library "
                     "${_rosetta_lib} (requested ${ROSETTA_USER_LIB_LINK_" + n + "})\")\n";
                s += "target_link_directories(${ROSETTA_BINDING_TARGET} PRIVATE "
                     "${ROSETTA_USER_LIB_DIR_" + n + "})\n";
                s += "target_link_libraries(${ROSETTA_BINDING_TARGET} PRIVATE \"${_rosetta_lib}\")\n";
                s += "list(APPEND _rosetta_rpath \"${ROSETTA_USER_LIB_DIR_" + n + "}\")\n";
            }
            // One rpath list covering every library directory (duplicates — several
            // libs from one dir — collapse).
            s += "list(REMOVE_DUPLICATES _rosetta_rpath)\n";
            s += "set_target_properties(${ROSETTA_BINDING_TARGET} PROPERTIES\n";
            s += "    BUILD_RPATH \"${_rosetta_rpath}\"\n";
            s += "    INSTALL_RPATH \"${_rosetta_rpath}\")\n";
            return s;
        }

        // CMake / package vars — backend source uses {{INCLUDES}}/{{BINDINGS}}
        // which are passed separately by render_source().
        inline std::string render_meta(std::string_view tmpl, const GenContext &c) {
            // HEADER_BLOCK must precede the CPP26_* keys: substituting CMAKE_HEADER
            // injects their placeholders, which the later passes resolve.
            const std::string root =
                c.cpp26_root.empty() ? std::string(DEFAULT_CPP26_ROOT) : c.cpp26_root;
            const std::string cxx =
                c.cpp26_cxx.empty() ? std::string(DEFAULT_CPP26_CXX) : c.cpp26_cxx;
            const std::string cc =
                c.cpp26_cc.empty() ? std::string(DEFAULT_CPP26_CC) : c.cpp26_cc;
            const std::string lib =
                c.cpp26_lib.empty() ? std::string(DEFAULT_CPP26_LIB) : c.cpp26_lib;
            const std::string qt =
                c.qt_dir.empty() ? std::string(DEFAULT_QT_DIR) : c.qt_dir;
            const std::string version =
                c.version.empty() ? std::string(DEFAULT_DIST_VERSION) : c.version;
            // {{USER_SOURCES}} — user .cpp files appended to a backend's source list
            // (used by the wasm templates, whose target name is fixed and so don't go
            // through {{USER_LIB_BLOCK}}/${ROSETTA_BINDING_TARGET}). Each on its own
            // indented line so it slots straight into an add_executable(...) call.
            std::string user_sources;
            for (const auto &src : c.user_sources) {
                user_sources += "\n    " + src;
            }
            // {{USER_LIB_WASM_BLOCK}} — the user-library link block for the wasm
            // templates, whose fixed-name target doesn't go through
            // {{USER_LIB_BLOCK}}/${ROSETTA_BINDING_TARGET}. WebAssembly cannot link
            // a native .dylib/.so and has no rpath, so each entry's `link` choice is
            // overridden here: the library is ALWAYS the wasm static archive
            // (lib<name>.a) compiled with the SAME emsdk. Referenced by full path so
            // a same-named project target (the wasm module is itself named after the
            // manifest target, e.g. `space`) is never linked by mistake. Empty when
            // the manifest declares no user_lib.
            std::string user_lib_wasm_block;
            for (std::size_t i = 0; i < c.user_libs.size(); ++i) {
                const UserLib    &u = c.user_libs[i];
                const std::string n = std::to_string(i);
                user_lib_wasm_block +=
                    "set(ROSETTA_USER_LIB_" + n + " \"" + u.name + "\")\n"
                    "set(ROSETTA_USER_LIB_DIR_" + n + " \"" + u.dir + "\")\n"
                    "target_link_directories(" + c.lib + " PRIVATE ${ROSETTA_USER_LIB_DIR_" + n + "})\n"
                    "set(_rosetta_static \"${ROSETTA_USER_LIB_DIR_" + n +
                    "}/${CMAKE_STATIC_LIBRARY_PREFIX}${ROSETTA_USER_LIB_" + n +
                    "}${CMAKE_STATIC_LIBRARY_SUFFIX}\")\n"
                    "if(EXISTS \"${_rosetta_static}\")\n"
                    "    target_link_libraries(" + c.lib + " PRIVATE \"${_rosetta_static}\")\n"
                    "else()\n"
                    "    # Archive not built yet at configure time — link by name (resolved\n"
                    "    # from the link directory above; emcc's linker takes lib<name>.a).\n"
                    "    target_link_libraries(" + c.lib + " PRIVATE \"-l${ROSETTA_USER_LIB_" + n + "}\")\n"
                    "endif()";
                if (i + 1 < c.user_libs.size()) {
                    user_lib_wasm_block += "\n";
                }
            }
            if (!user_lib_wasm_block.empty()) {
                user_lib_wasm_block =
                    "\n\n# External user libraries (manifest \"user_lib\") — always the wasm\n"
                    "# static archives, in link order.\n" + user_lib_wasm_block;
            }
            // {{USER_ENABLE_C}} — "enable_language(C)" line for the wasm templates
            // (placed right before their add_executable; the native templates get
            // it via {{USER_LIB_BLOCK}} instead). Empty when no .c user source.
            const std::string user_enable_c =
                has_c_user_sources(c) ? "enable_language(C)\n\n" : "";
            // {{USER_DEFS_BLOCK}} — target_compile_definitions (and per-target
            // target_link_options) for the wasm templates, whose fixed-name
            // target doesn't go through {{USER_LIB_BLOCK}}/
            // ${ROSETTA_BINDING_TARGET}. Empty when no defs and no link flags.
            std::string user_defs_block;
            if (!c.compile_definitions.empty()) {
                user_defs_block +=
                    "\n\n# Definitions (manifest \"compile_definitions\") for the binding.\n"
                    "target_compile_definitions(" + c.lib + " PRIVATE";
                for (const auto &def : c.compile_definitions) {
                    user_defs_block += "\n    " + def;
                }
                user_defs_block += ")";
            }
            // Native WebAssembly exception handling (manifest wasm target
            // "exceptions": "wasm"): every object of the link must be compiled
            // with it, the binding TU included — a library built that way (VTK's
            // wasm build forces it) cannot be linked into a JS-EH module. The
            // link half is the {{WASM_EXCEPTIONS}} placeholder in the template.
            if (c.exceptions == "wasm") {
                user_defs_block +=
                    "\n\n# Native wasm exception handling (manifest target \"exceptions\").\n"
                    "target_compile_options(" + c.lib + " PRIVATE -fwasm-exceptions)";
            }
            if (!c.compile_options.empty()) {
                user_defs_block +=
                    "\n\n# Compiler flags (manifest target \"compile_options\") for the binding.\n"
                    "target_compile_options(" + c.lib + " PRIVATE";
                for (const auto &opt : c.compile_options) {
                    user_defs_block += "\n    \"" + opt + "\"";
                }
                user_defs_block += ")";
            }
            if (!c.link_options.empty()) {
                user_defs_block +=
                    "\n\n# Linker flags (manifest target \"link_options\") for the binding.\n"
                    "target_link_options(" + c.lib + " PRIVATE";
                for (const auto &opt : c.link_options) {
                    user_defs_block += "\n    \"" + opt + "\"";
                }
                user_defs_block += ")";
            }
            // The wasm templates splice their user sources straight into
            // add_executable (no {{USER_LIB_BLOCK}}), so the per-source C++
            // standard block rides along here instead.
            {
                const std::string src_std = user_sources_std_block(c);
                if (!src_std.empty()) {
                    user_defs_block += "\n\n" + src_std;
                }
            }
            // {{BUILD_CONFIG}} — build type / optimization level (manifest
            // "build_type" / "optimization"), spliced right after each
            // template's set(CMAKE_CXX_STANDARD_REQUIRED ON) line so it
            // precedes every target. The build type is only a default (kept
            // inside if(NOT CMAKE_BUILD_TYPE), so -DCMAKE_BUILD_TYPE=... at
            // configure time still wins); the optimization flag goes through
            // add_compile_options / add_link_options, which land AFTER the
            // build type's per-config flags on the command line — so this -O
            // overrides the build type's own level (and reaches the wasm
            // link, where emscripten's -O matters).
            //
            // The build type defaults to Release when the manifest does not set
            // one. It used to be omitted entirely, which left CMake with NO
            // build type — and therefore no optimization flags at all — so the
            // documented two-line build produced an unoptimized module. That is
            // never what a binding wants: measured on a pybind11 module, a
            // trivial call cost 707ns without a build type against 84ns at
            // Release, an 8x penalty nothing in the output hinted at. A binding
            // is a redistributable artifact; shipping one built at -O0 by
            // default is a footgun, not a neutral default.
            //
            // The multi-config guard matters: under Visual Studio or Xcode
            // CMAKE_BUILD_TYPE is empty by design and the configuration is
            // chosen at build time, so setting it there would be meaningless.
            std::string build_config;
            {
                const std::string build_type =
                    c.build_type.empty() ? std::string("Release") : c.build_type;
                const std::string source =
                    c.build_type.empty() ? std::string("rosetta default")
                                         : std::string("manifest \"build_type\"");
                build_config +=
                    "\n\n# Default build type (" + source + ") — override with\n"
                    "# -DCMAKE_BUILD_TYPE=... at configure time.\n"
                    "if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)\n"
                    "    set(CMAKE_BUILD_TYPE " + build_type + ")\n"
                    "endif()";
            }
            // Per compiler and never in Debug. A bare add_compile_options(-O2)
            // reached every configuration of a multi-config generator, and
            // Visual Studio builds Debug by default, whose /RTC1 MSVC refuses
            // next to an optimization flag (D8016); MSVC also has no link-time
            // -O, so add_link_options(-O2) only drew LNK4044. MSVC gets the
            // nearest /O level at compile time; other compilers keep -O at
            // compile AND link (emscripten optimizes at link time).
            if (!c.optimization.empty()) {
                const std::string &o = c.optimization;
                const std::string  msvc =
                    (o == "-O0" || o == "-Og")                 ? "/Od"
                    : (o == "-O1" || o == "-Os" || o == "-Oz") ? "/O1"
                                                               : "/O2"; // -O2, -O3, -Ofast
                const std::string not_debug = "$<$<NOT:$<CONFIG:Debug>>:";
                build_config +=
                    "\n\n# Optimization level (manifest \"optimization\") — added after the build\n"
                    "# type's own per-config flags, so this level is the one that wins. Not in\n"
                    "# Debug (MSVC refuses an optimization flag next to /RTC1); MSVC has no\n"
                    "# link-time level, so " + o + " becomes " + msvc + " at compile time only.\n"
                    "if(MSVC)\n"
                    "    add_compile_options(" + not_debug + msvc + ">)\n"
                    "else()\n"
                    "    add_compile_options(" + not_debug + o + ">)\n"
                    "    add_link_options(" + not_debug + o + ">)\n"
                    "endif()";
            }
            // {{OUT_DIR_BLOCK}} — copy the built artifact to the manifest's
            // per-target "out_dir" after every build, so the loadable module
            // lands where the project actually wants it (a Python package dir,
            // a web app's assets) instead of only next to its generated
            // sources. copy_if_different, so an unchanged build touches
            // nothing downstream; the directory is created if missing.
            // {{OUT_DIR_BLOCK_WASM}} is the same for the wasm templates, whose
            // artifact is a PAIR (.js loader + .wasm) and whose target name is
            // fixed — the sibling .wasm is not $<TARGET_FILE> and has to be
            // named on its own.
            std::string out_dir_block, out_dir_block_wasm;
            if (!c.artifact_dir.empty()) {
                const std::string d   = "\"" + c.artifact_dir + "\"";
                const std::string mk  = "    COMMAND ${CMAKE_COMMAND} -E make_directory " + d;
                const std::string hdr = "\n\n# Artifact output directory (manifest \"out_dir\").\n"
                                        "add_custom_command(TARGET " +
                                        c.lib + " POST_BUILD\n" + mk + "\n";
                out_dir_block = hdr +
                                "    COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                                "        $<TARGET_FILE:" +
                                c.lib + "> " + d + ")";
                out_dir_block_wasm = hdr +
                                     "    COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                                     "        $<TARGET_FILE:" +
                                     c.lib + "> " + d +
                                     "\n"
                                     "    COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                                     "        $<TARGET_FILE_DIR:" +
                                     c.lib + ">/" + c.lib + ".wasm " + d + ")";
            }
            // Runtime pins (manifest "python" / "requires_python" /
            // "napi_version" / "node_engine"), each falling back to what the
            // templates hardcoded before they were configurable.
            //
            // {{PYTHON_CMD}} is the interpreter the emitted CMake PROBES: a
            // path goes in as written, a bare "3.11" becomes python3.11, and
            // the probe itself is kept either way — asking the interpreter for
            // its own sys.executable is what turns a PATH name into the
            // absolute path find_package needs.
            std::string python_cmd = "python3";
            if (!c.python.empty()) {
                const bool bare_version =
                    c.python.find_first_not_of("0123456789.") == std::string::npos;
                python_cmd = bare_version ? "python" + c.python : c.python;
            }
            // {{PYTHON_PROBE}} — turns {{PYTHON_CMD}} into Python_EXECUTABLE (and
            // Python3_EXECUTABLE, which the pybind11 template reads). The pin is
            // written at GENERATION time, but the project may be configured on
            // another machine: a Windows build of bindings generated on macOS
            // finds "/Users/.../bin/python3" missing. That used to leave an EMPTY
            // Python_EXECUTABLE forced into the cache, after which find_package
            // took whatever interpreter it found, without a word. Now:
            //   - -DROSETTA_PYTHON=<interpreter> at configure time wins over the
            //     pin (-DPython_EXECUTABLE cannot: the probe has to FORCE it, or
            //     a changed pin would never replace a cached interpreter);
            //   - a pin that does not run here is reported, and find_package
            //     chooses as it would without one;
            //   - a ROSETTA_PYTHON that does not run is an error, never ignored.
            const std::string python_probe =
                "# Python interpreter: -DROSETTA_PYTHON=<python> at configure time, else the\n"
                "# manifest's \"python\" pin. A pin that does not run on this machine (bindings\n"
                "# generated elsewhere) is reported, and find_package chooses instead.\n"
                "set(ROSETTA_PYTHON \"\" CACHE FILEPATH\n"
                "    \"Python interpreter to build for (overrides the manifest pin)\")\n"
                "if(ROSETTA_PYTHON)\n"
                "    set(_rosetta_python_cmd \"${ROSETTA_PYTHON}\")\n"
                "else()\n"
                "    set(_rosetta_python_cmd \"" + python_cmd + "\")\n"
                "endif()\n"
                "execute_process(\n"
                "    COMMAND \"${_rosetta_python_cmd}\" -c \"import sys; print(sys.executable)\"\n"
                "    OUTPUT_VARIABLE _rosetta_python\n"
                "    RESULT_VARIABLE _rosetta_python_rc\n"
                "    ERROR_QUIET\n"
                "    OUTPUT_STRIP_TRAILING_WHITESPACE)\n"
                "if(_rosetta_python_rc EQUAL 0 AND _rosetta_python)\n"
                "    set(Python_EXECUTABLE \"${_rosetta_python}\" CACHE FILEPATH \"\" FORCE)\n"
                "    set(Python3_EXECUTABLE \"${_rosetta_python}\" CACHE FILEPATH \"\" FORCE)\n"
                "elseif(ROSETTA_PYTHON)\n"
                "    message(FATAL_ERROR \"ROSETTA_PYTHON=${ROSETTA_PYTHON} does not run\")\n"
                "else()\n"
                "    message(WARNING \"The pinned Python (${_rosetta_python_cmd}) does not run on this \"\n"
                "        \"machine; find_package chooses the interpreter. Pass \"\n"
                "        \"-DROSETTA_PYTHON=<python> to pick one.\")\n"
                "    unset(Python_EXECUTABLE CACHE)\n"
                "    unset(Python3_EXECUTABLE CACHE)\n"
                "    find_package(Python 3 COMPONENTS Interpreter REQUIRED)\n"
                "    set(Python3_EXECUTABLE \"${Python_EXECUTABLE}\" CACHE FILEPATH \"\" FORCE)\n"
                "endif()";
            // {{PYTHON_MIN}} — the find_package(Python …) floor, taken from the
            // SAME field as pyproject's requires-python so the two cannot drift:
            // ">=3.10" ⇒ 3.10. The version is the first digit run onward, minus
            // any trailing clause (">=3.10,<4" ⇒ 3.10).
            std::string python_min = "3.8";
            if (!c.requires_python.empty()) {
                const auto b = c.requires_python.find_first_of("0123456789");
                if (b != std::string::npos) {
                    const auto e = c.requires_python.find_first_not_of("0123456789.", b);
                    python_min   = c.requires_python.substr(b, e == std::string::npos ? e : e - b);
                }
            }
            const std::string requires_python =
                c.requires_python.empty() ? ">=3.8" : c.requires_python;
            const std::string napi_version = c.napi_version.empty() ? "8" : c.napi_version;
            // {{NODE_ENGINES}} — a package.json "engines" entry, or nothing.
            // Emitted with its leading comma so the surrounding JSON stays
            // valid when it is absent.
            const std::string node_engines =
                c.node_engine.empty()
                    ? std::string{}
                    : ",\n  \"engines\": {\n    \"node\": \"" + c.node_engine + "\"\n  }";
            // {{WHEEL_FILES_BLOCK}} — the manifest's "wheel_files" as install()
            // rules. scikit-build-core packages exactly what CMake installs
            // (the module itself already goes in that way), so a directory
            // installed at "." is an importable package at the wheel root and
            // a file lands wherever `dest` says. Guarded by SKBUILD: a plain
            // build has no install step to speak of and must not start one.
            // A directory is copied as a tree minus the byte-code and
            // packaging litter a working checkout accumulates.
            const auto cmake_str = [](const std::string &v) {
                std::string out = "\"";
                for (char ch : v) {
                    if (ch == '\\' || ch == '"') {
                        out += '\\';
                    }
                    out += ch;
                }
                return out + "\"";
            };
            std::string wheel_files_block;
            if (!c.wheel_files.empty()) {
                wheel_files_block =
                    "\n\n# Extra files bundled into the wheel (manifest \"wheel_files\"), "
                    "installed\n# next to the module. Wheel builds only: a plain build "
                    "leaves them in place.\nif(SKBUILD)\n";
                for (const auto &w : c.wheel_files) {
                    std::error_code ec;
                    if (std::filesystem::is_directory(w.path, ec)) {
                        wheel_files_block += "    install(DIRECTORY " + cmake_str(w.path) +
                                             " DESTINATION " + cmake_str(w.dest) +
                                             "\n        PATTERN \"__pycache__\" EXCLUDE"
                                             "\n        PATTERN \"*.pyc\" EXCLUDE"
                                             "\n        PATTERN \"*.egg-info\" EXCLUDE)\n";
                    } else {
                        wheel_files_block += "    install(FILES " + cmake_str(w.path) +
                                             " DESTINATION " + cmake_str(w.dest) + ")\n";
                    }
                }
                wheel_files_block += "endif()";
            }
            // {{WHEEL_PROJECT_EXTRA}} — pyproject.toml's [project] dependencies
            // and [project.scripts], for the bundled code's own imports and
            // console commands. The scripts table comes LAST: TOML closes the
            // [project] table at the first sub-table header, so any [project]
            // key emitted after it would silently belong to the wrong table.
            const auto toml_str = [](const std::string &v) {
                std::string out = "\"";
                for (char ch : v) {
                    if (ch == '\\' || ch == '"') {
                        out += '\\';
                    }
                    out += ch;
                }
                return out + "\"";
            };
            std::string wheel_project_extra;
            if (!c.wheel_dependencies.empty()) {
                wheel_project_extra += "dependencies = [";
                for (std::size_t i = 0; i < c.wheel_dependencies.size(); ++i) {
                    wheel_project_extra += (i ? ", " : "") + toml_str(c.wheel_dependencies[i]);
                }
                wheel_project_extra += "]\n";
            }
            if (!c.wheel_scripts.empty()) {
                wheel_project_extra += "\n[project.scripts]\n";
                for (const auto &[cmd, entry] : c.wheel_scripts) {
                    wheel_project_extra += toml_str(cmd) + " = " + toml_str(entry) + "\n";
                }
            }
            return subst(tmpl, {{"LIB", c.lib},
                                {"WHEEL_FILES_BLOCK", wheel_files_block},
                                {"WHEEL_PROJECT_EXTRA", wheel_project_extra},
                                {"PYTHON_CMD", python_cmd},
                                {"PYTHON_PROBE", python_probe},
                                {"PYTHON_MIN", python_min},
                                {"REQUIRES_PYTHON", requires_python},
                                {"NAPI_VERSION", napi_version},
                                {"NODE_ENGINES", node_engines},
                                {"OUT_DIR_BLOCK", out_dir_block},
                                {"OUT_DIR_BLOCK_WASM", out_dir_block_wasm},
                                {"HEADER_BLOCK", CMAKE_HEADER},
                                {"BUILD_CONFIG", build_config},
                                {"CPP26_ROOT", root},
                                {"CPP26_CXX", cxx},
                                {"CPP26_CC", cc},
                                {"CPP26_LIB", lib},
                                {"QT_DIR", qt},
                                {"VERSION", version},
                                {"USER_INCLUDE", c.user_include},
                                {"ROSETTA_INCLUDE", c.rosetta_include},
                                {"USER_LIB_BLOCK", user_lib_block(c)},
                                {"USER_LIB_WASM_BLOCK", user_lib_wasm_block},
                                {"USER_SOURCES", user_sources},
                                {"USER_ENABLE_C", user_enable_c},
                                {"USER_DEFS_BLOCK", user_defs_block},
                                // The wasm template's exception model, link side:
                                // emscripten's JS model by default, native wasm EH
                                // when the target asks for it (see user_defs_block).
                                {"WASM_EXCEPTIONS", c.exceptions == "wasm"
                                                        ? "-fwasm-exceptions"
                                                        : "-sDISABLE_EXCEPTION_CATCHING=0"},
                                {"REFLECTION_FLAGS", std::string(REFLECTION_FLAGS)},
                                {"STDLIB_LINK", std::string(STDLIB_LINK)}});
        }

        inline std::string render_source(std::string_view tmpl, const GenContext &c,
                                         std::string_view binds) {
            // includes_of() already appends the `using namespace` directives a
            // namespaced user library needs (the reflection-based C++ TUs spell
            // bound types by their unqualified identifier).
            return subst(tmpl, {{"LIB", c.lib}, {"INCLUDES", includes_of(c)}, {"BINDINGS", binds}});
        }

        // ---- std::unique_ptr (GenType::is_unique_ptr) ---------------------------
        // The pointee of a unique_ptr, or the type itself — like shared_pointee,
        // so a caller can ask unconditionally.
        inline const GenType &unique_pointee(const GenType &t) {
            return (t.is_unique_ptr && !t.element.empty()) ? t.element.front() : t;
        }

        // The one shape every opted-in backend accepts: a BY-VALUE unique_ptr
        // return whose pointee is a class bound in this module. The host-side
        // object takes ownership. (Backend-specific limits — node's
        // no-virtuals rule — are layered on top by the backend.)
        inline bool unique_return_ok(const GenType &ret, bool ret_is_ref, const GenContext &c) {
            if (!ret.is_unique_ptr || ret_is_ref || ret.element.empty()) {
                return false;
            }
            const GenType &p = ret.element.front();
            if (p.kind != "object") {
                return false;
            }
            for (const auto &k : c.classes) {
                if (p.object_qualified.empty() ? (k.name == p.object)
                                               : (qualified_of(k) == p.object_qualified)) {
                    return true;
                }
            }
            return false;
        }

        // ---- std::map / std::optional (GenType::is_map / is_optional) ---------
        // The structural rules every opted-in backend shares; each backend then
        // asks its own question of the elements. A key must be a string, a
        // number or an enum: those are the keys a Python dict hashes and a JS
        // object or JSON document can spell (a number key travels as its
        // decimal string there). Raw pointers and callbacks stay out of both
        // wrappers: the copy that carries the value across would have to
        // decide ownership of a pointee or build an adapter mid-container.
        inline bool map_key_ok(const GenType &t) {
            return t.kind == "string" || t.kind == "number" || t.kind == "enum";
        }

        inline bool std_wrapper_ok(const GenType &t) {
            if (t.is_map) {
                if (t.element.size() != 2 || !map_key_ok(t.element[0])) {
                    return false;
                }
            } else if (t.is_optional) {
                if (t.element.size() != 1) {
                    return false;
                }
            } else {
                return false;
            }
            for (const auto &e : t.element) {
                if (e.is_pointer || e.is_callback) {
                    return false;
                }
            }
            return true;
        }

        // Can a value of this type cross a JSON boundary (REST / OpenAPI)?
        // Scalars, bools, strings, enums (as their underlying int), and vectors
        // of those qualify; user object types and std::function do not. Shared
        // by the REST and OpenAPI backends so they describe the same surface.
        inline bool jsonable_type(const GenType &t) {
            if (t.kind == "number" || t.kind == "boolean" || t.kind == "string" ||
                t.kind == "enum") {
                return true;
            }
            if (t.kind == "vector") {
                return !t.element.empty() && jsonable_type(t.element.front());
            }
            return false; // object / void / unknown
        }

        // A method is exposable over JSON only if its return and every parameter
        // type can cross the boundary.
        inline bool jsonable_method(const GenMethod &m) {
            if (!(m.ret.kind == "void" || jsonable_type(m.ret))) {
                return false;
            }
            for (const auto &p : m.params) {
                if (!jsonable_type(p.type)) {
                    return false;
                }
            }
            return true;
        }

        // A free function is exposable over JSON under the same rule.
        inline bool jsonable_function(const GenFunction &f) {
            if (!(f.ret.kind == "void" || jsonable_type(f.ret))) {
                return false;
            }
            for (const auto &p : f.params) {
                if (!jsonable_type(p.type)) {
                    return false;
                }
            }
            return true;
        }

        // `build` (optional) is a ready-to-append markdown section ("## Build"
        // …) describing how to compile the emitted sources; each backend keeps
        // it next to its CMake template so the two can't drift apart.
        inline std::string readme(std::string_view backend, const GenContext &c,
                                  std::string_view build = {}) {
            std::string s = "# `" + c.lib + "` (";
            s += backend;
            s += ")\n\nAuto-generated bindings.\n\n";
            if (!build.empty()) {
                s += build;
                if (build.back() != '\n') {
                    s += '\n';
                }
                s += '\n';
            }
            s += readme_body_of(c.classes);
            for (const auto &e : c.enums) {
                s += e.doc + "\n";
            }
            if (!c.functions.empty()) {
                s += "# Functions\n\n";
                for (const auto &f : c.functions) {
                    s += "- `" + f.name + "`";
                    if (!f.doc.empty()) {
                        s += " — " + f.doc;
                    }
                    s += "\n";
                }
                s += "\n";
            }
            return s;
        }

        // -------- reflection IR (for pure-data backends) --------

        template <typename T> struct is_vec : std::false_type {};
        template <typename U, typename A> struct is_vec<std::vector<U, A>> : std::true_type {};

        template <typename T> struct is_map : std::false_type {};
        template <typename K, typename V, typename C, typename A>
        struct is_map<std::map<K, V, C, A>> : std::true_type {};
        template <typename K, typename V, typename H, typename E, typename A>
        struct is_map<std::unordered_map<K, V, H, E, A>> : std::true_type {};

        template <typename T> struct is_unique : std::false_type {};
        template <typename P>
            requires(!std::is_array_v<P>)
        struct is_unique<std::unique_ptr<P, std::default_delete<P>>> : std::true_type {};

        template <typename T> struct is_opt : std::false_type {};
        template <typename U> struct is_opt<std::optional<U>> : std::true_type {};

        template <typename T> struct is_shared : std::false_type {};
        template <typename U> struct is_shared<std::shared_ptr<U>> : std::true_type {};

        template <typename T> struct is_func : std::false_type {};
        template <typename R, typename... A>
        struct is_func<std::function<R(A...)>> : std::true_type {};

        // Prettify a canonical type spelling for human docs: display_string_of
        // yields e.g. basic_string<char, …>; show std::string instead.
        inline std::string prettify(std::string s) {
            struct Rule {
                const char *from;
                const char *to;
            };
            static constexpr Rule rules[] = {
                {"basic_string<char, char_traits<char>, allocator<char>>", "std::string"},
                {"basic_string_view<char, char_traits<char>>", "std::string_view"},
            };
            for (const auto &r : rules) {
                std::string::size_type pos  = 0;
                const std::string      from = r.from;
                const std::string      to   = r.to;
                while ((pos = s.find(from, pos)) != std::string::npos) {
                    s.replace(pos, from.size(), to);
                    pos += to.size();
                }
            }
            return s;
        }

        // Forward decl: decompose a std::function<R(A...)> into its return +
        // parameter GenTypes (defined after type_descriptor, which it calls).
        template <typename F> inline void fill_callback_sig(GenType &g);

        // --- Foreign-sequence spelling (rosetta::is_sequence) -----------------
        // A qualified, compilable spelling for the types a sequence adapter has
        // to name in emitted code. display_string_of prints template names and
        // user namespaces unqualified ("vector<double>" for GEO::vector<double>),
        // so the spelling is COMPOSED: enclosing namespaces + the template's own
        // identifier + the (recursively spelled) element. Only the kinds the
        // marshalling gates let through need to round-trip here.
        template <typename E> inline std::string marshal_spelling();

        template <typename U> inline std::string sequence_spelling() {
            // An exact spelling stated by the registration wins: a
            // specialization carrying more than its element (Eigen::VectorXd is
            // Matrix<double, -1, 1>) would compose to the uncompilable
            // `Eigen::Matrix<double>`. See rosetta::sequence_cpp_name.
            if constexpr (requires { std::string(rosetta::sequence_cpp_name<U>::value); }) {
                return std::string(rosetta::sequence_cpp_name<U>::value);
            } else {
                // class_namespace walks the specialization's parents — the same
                // chain encloses the template itself.
                const std::string     ns = class_namespace<U>();
                constexpr const char *id = rosetta::static_string(std::meta::identifier_of(
                    std::meta::template_of(std::meta::dealias(^^U))));
                const std::string     head = ns.empty() ? std::string(id) : ns + "::" + id;
                return head + "<" + marshal_spelling<typename U::value_type>() + ">";
            }
        }

        // The same composition for a registered 2-D matrix (rosetta/matrix.h),
        // with the same stated-spelling escape hatch: Eigen::MatrixXd is
        // Matrix<double, -1, -1>, which composes to an uncompilable
        // `Eigen::Matrix<double>`.
        template <typename U> inline std::string matrix_spelling() {
            if constexpr (requires { std::string(rosetta::matrix_cpp_name<U>::value); }) {
                return std::string(rosetta::matrix_cpp_name<U>::value);
            } else {
                const std::string     ns = class_namespace<U>();
                constexpr const char *id = rosetta::static_string(std::meta::identifier_of(
                    std::meta::template_of(std::meta::dealias(^^U))));
                const std::string     head = ns.empty() ? std::string(id) : ns + "::" + id;
                return head + "<" + marshal_spelling<typename U::value_type>() + ">";
            }
        }

        template <typename E> inline std::string marshal_spelling() {
            using V = std::remove_cvref_t<E>;
            if constexpr (std::is_same_v<V, std::string>) {
                return "std::string";
            } else if constexpr (std::is_same_v<V, bool>) {
                return "bool";
            } else if constexpr (std::is_arithmetic_v<V>) {
                constexpr const char *sp = rosetta::static_string(
                    rosetta::display_type(std::meta::dealias(^^V)));
                return sp; // "double", "unsigned int", ...
            } else if constexpr (is_vec<V>::value) {
                return "std::vector<" + marshal_spelling<typename V::value_type>() + ">";
            } else if constexpr (rosetta::is_sequence<V>::value) {
                return sequence_spelling<V>();
            } else if constexpr (std::is_enum_v<V> || std::is_class_v<V>) {
                const std::string ns = class_namespace<V>();
                return ns.empty() ? class_name<V>() : ns + "::" + class_name<V>();
            } else {
                constexpr const char *sp = rosetta::static_string(
                    rosetta::display_type(std::meta::dealias(^^V)));
                return sp;
            }
        }

        // Map a C++ type to the language-neutral GenType descriptor.
        template <typename T> inline GenType type_descriptor() {
            using U = std::remove_cvref_t<T>;
            GenType g;
            // dealias so we print the underlying type ("std::string", "int"),
            // not the local alias name "U".
            constexpr const char *sp =
                rosetta::static_string(rosetta::display_type(std::meta::dealias(^^U)));
            g.spelling = prettify(sp);
            if constexpr (std::is_void_v<U>) {
                g.kind = "void";
            } else if constexpr (std::is_same_v<U, bool>) {
                g.kind = "boolean";
            } else if constexpr (std::is_same_v<U, std::string>) {
                g.kind = "string";
            } else if constexpr (std::is_same_v<U, std::filesystem::path>) {
                // A path IS a string to every host language — so unlike the
                // is_pointer / is_sequence flags this one sets `kind`, and every
                // backend's string gate passes it unchanged. The flag carries
                // the C++ half: the emitted code speaks std::string at the
                // boundary and converts on both sides (see path_decl_stmts /
                // path_from_expr). Without it a path is just an unregistered
                // class, which is how `CSGCompiler::compile_file` came to be
                // unbindable everywhere.
                g.kind    = "string";
                g.is_path = true;
            } else if constexpr (std::is_arithmetic_v<U>) {
                g.kind    = "number";
                g.integer = std::is_integral_v<U>;
            } else if constexpr (is_func<U>::value) {
                g.kind        = "unknown";
                g.is_callback = true;
                fill_callback_sig<U>(g);
            } else if constexpr (is_vec<U>::value) {
                g.kind = "vector";
                g.element.push_back(type_descriptor<typename U::value_type>());
            } else if constexpr (is_map<U>::value) {
                // kind stays "unknown" (see GenType::is_map): only a backend
                // that opts in marshals it, as a dict / plain object.
                g.is_map = true;
                g.element.push_back(type_descriptor<typename U::key_type>());
                g.element.push_back(type_descriptor<typename U::mapped_type>());
            } else if constexpr (is_unique<U>::value) {
                // kind stays "unknown" (see GenType::is_unique_ptr): only a
                // by-value return crosses, on a backend that opts in.
                g.is_unique_ptr = true;
                g.element.push_back(type_descriptor<typename U::element_type>());
            } else if constexpr (is_opt<U>::value) {
                g.is_optional = true;
                g.element.push_back(type_descriptor<typename U::value_type>());
            } else if constexpr (rosetta::is_sequence<U>::value) {
                // Trait-registered foreign container: `kind` stays "unknown"
                // (backends that don't opt in keep skipping it — the
                // is_pointer / is_callback pattern); an opted-in backend
                // marshals it through std::vector<element> using seq_cpp to
                // construct the container (see rosetta/sequence.h).
                static_assert(requires(U s, std::size_t n) {
                                  typename U::value_type;
                                  s.resize(n);
                                  { s.size() } -> std::convertible_to<std::size_t>;
                                  s.begin();
                                  s.end();
                              } && std::is_default_constructible_v<U>,
                              "rosetta::is_sequence<T>: T must be default-constructible with "
                              "value_type, size(), resize(n) and begin()/end()");
                g.is_sequence = true;
                g.element.push_back(type_descriptor<typename U::value_type>());
                g.seq_cpp = sequence_spelling<U>();
                // A registered container may ALSO belong to an opted-in foreign
                // library — Eigen::VectorXd registered under "sequences" while
                // "interop": ["eigen"] is on, which is how the caster-less
                // backends (node / wasm / lua) get a flat array out of a type
                // pybind and nanobind would rather hand over as numpy. Record
                // BOTH marks and let each backend pick: a backend with the
                // caster drops is_sequence (interop_wins) and binds the type as
                // spelled, the others take the adapter. object /
                // object_qualified are what the former needs to spell it.
                if constexpr (std::is_class_v<U>) {
                    g.interop = interop_detail::owner_of<U>(class_namespace<U>());
                    if (!g.interop.empty()) {
                        g.object             = class_name<U>();
                        g.object_qualified   = ns_qualified_name<U>();
                        g.copy_constructible = std::is_copy_constructible_v<U>;
                        g.copy_assignable    = std::is_copy_assignable_v<U>;
                    }
                }
            } else if constexpr (rosetta::is_matrix<U>::value) {
                // Trait-registered foreign matrix: is_sequence one dimension
                // up. `kind` stays "unknown" for the same reason (a backend
                // that didn't opt in keeps skipping it); an opted-in backend
                // marshals it through std::vector<std::vector<element>> using
                // mat_cpp to construct the matrix (see rosetta/matrix.h).
                static_assert(requires(U m, std::size_t r, std::size_t c) {
                                  typename U::value_type;
                                  m.resize(r, c);
                                  { m.rows() } -> std::convertible_to<std::size_t>;
                                  { m.cols() } -> std::convertible_to<std::size_t>;
                                  m(r, c);
                              } && std::is_default_constructible_v<U>,
                              "rosetta::is_matrix<T>: T must be default-constructible with "
                              "value_type, rows(), cols(), resize(r, c) and operator()(i, j)");
                g.is_matrix = true;
                g.element.push_back(type_descriptor<typename U::value_type>());
                g.mat_cpp = matrix_spelling<U>();
                // Dual marking, exactly as for a registered sequence: a matrix
                // the interop opt-in also owns keeps its numpy binding on the
                // backends that have the caster (see interop_wins).
                if constexpr (std::is_class_v<U>) {
                    g.interop = interop_detail::owner_of<U>(class_namespace<U>());
                    if (!g.interop.empty()) {
                        g.object             = class_name<U>();
                        g.object_qualified   = ns_qualified_name<U>();
                        g.copy_constructible = std::is_copy_constructible_v<U>;
                        g.copy_assignable    = std::is_copy_assignable_v<U>;
                    }
                }
            } else if constexpr (std::is_enum_v<U>) {
                g.kind             = "enum";
                g.object           = class_name<U>();
                g.object_qualified = ns_qualified_name<U>();
                template for (constexpr auto e : std::define_static_array(
                                  std::meta::enumerators_of(std::meta::dealias(^^U)))) {
                    constexpr const char *en =
                        rosetta::static_string(std::meta::identifier_of(e));
                    g.enumerators.push_back(GenEnumerator{en, static_cast<long long>([:e:])});
                }
            } else if constexpr (std::is_same_v<U, const char *> || std::is_same_v<U, char *>) {
                // A C string: kind stays "unknown" (the is_sequence pattern) so
                // only an adapter-aware backend binds it, through a std::string
                // boundary — see GenType::is_cstring.
                g.is_cstring = true;
            } else if constexpr (std::is_pointer_v<U> &&
                                 std::is_class_v<std::remove_cv_t<std::remove_pointer_t<U>>>) {
                // Raw pointer to a class: keep kind "unknown" (backends that can't
                // marshal a pointer keep skipping it), but record the pointee so an
                // opt-in backend can bind it (e.g. embind allow_raw_pointers).
                g.is_pointer       = true;
                g.object           = class_name<std::remove_cv_t<std::remove_pointer_t<U>>>();
                g.object_qualified = ns_qualified_name<std::remove_cv_t<std::remove_pointer_t<U>>>();
            } else if constexpr (is_shared<U>::value) {
                // std::shared_ptr<T>: described exactly as the class branch
                // below would describe it (kind "object", `object` still
                // "shared_ptr"), so no backend's marshalling gate changes —
                // only the flag and the pointee are added. pybind11 needs both
                // to declare the holder on T; see GenType::is_shared_ptr.
                g.kind             = "object";
                g.object           = class_name<U>();
                g.object_qualified = ns_qualified_name<U>();
                g.copy_constructible = std::is_copy_constructible_v<U>;
                g.copy_assignable    = std::is_copy_assignable_v<U>;
                g.is_shared_ptr      = true;
                g.element.push_back(type_descriptor<typename U::element_type>());
            } else if constexpr (std::is_class_v<U>) {
                g.object           = class_name<U>();
                g.object_qualified = ns_qualified_name<U>();
                // A type owned by an opted-in foreign library (rosetta/interop.h)
                // keeps kind "unknown" — the is_pointer / is_sequence pattern —
                // so a backend with no caster for it skips the member instead of
                // emitting a binding that throws at call time. Recognition is by
                // enclosing namespace, so every spelling the library owns
                // (VectorXd, MatrixXd, Map, Ref, …) is covered by one opt-in.
                g.interop = interop_detail::owner_of<U>(class_namespace<U>());
                g.kind    = g.interop.empty() ? "object" : "unknown";
                // Copyability, so emitters can skip/downgrade what would not
                // compile (see GenType). Guarded on completeness: traits on an
                // incomplete type are ill-formed, and an incomplete type can't
                // be copied anywhere either.
                if constexpr (requires { sizeof(U); }) {
                    g.copy_constructible = std::is_copy_constructible_v<U>;
                    g.copy_assignable    = std::is_copy_assignable_v<U>;
                } else {
                    g.copy_constructible = false;
                    g.copy_assignable    = false;
                }
            } else {
                g.kind = "unknown";
            }
            return g;
        }

        // Decompose std::function<R(A...)>: callback_sig[0] = return type (kind
        // "void" when R is void), followed by one entry per parameter. Types are
        // cvref-stripped like every other GenType so a backend can test each with
        // its normal marshalability predicate.
        template <typename R, typename... A>
        inline void fill_callback_sig_impl(GenType &g, std::type_identity<std::function<R(A...)>>) {
            g.callback_sig.push_back(type_descriptor<std::remove_cvref_t<R>>());
            g.callback_sig.back().cb_ref = std::is_lvalue_reference_v<R>;
            (
                [&] {
                    g.callback_sig.push_back(type_descriptor<std::remove_cvref_t<A>>());
                    g.callback_sig.back().cb_ref = std::is_lvalue_reference_v<A>;
                    g.callback_sig.back().cb_mutable_ref =
                        std::is_lvalue_reference_v<A> &&
                        !std::is_const_v<std::remove_reference_t<A>>;
                }(),
                ...);
        }
        template <typename F> inline void fill_callback_sig(GenType &g) {
            fill_callback_sig_impl(g, std::type_identity<F>{});
        }

        // Give every parameter that has no identifier of its own the positional
        // name backends used before names were read at all, so `name` is never
        // empty and a partially-named signature still renders. The index is the
        // parameter's own position, so `f(double, int n)` documents as
        // (arg0, n) — not (arg0, arg1) and not (n, arg1).
        inline void name_unnamed_params(std::vector<GenParam> &params) {
            for (std::size_t i = 0; i < params.size(); ++i) {
                if (params[i].name.empty()) {
                    params[i].name = "arg" + std::to_string(i);
                }
            }
        }

        // The parameters of `Fn`, with each one's own identifier and whether it
        // carries a default argument.
        //
        // Written as a `template for` over the parameter reflections rather than
        // an index_sequence pack, and that is not a style choice. A helper
        // parameterized on the parameter reflection —
        // `template <std::meta::info P> constexpr const char *name_of()` — has
        // its instantiations COLLAPSE across different parameters under
        // clang-p2996: every call in a translation unit returns whichever one
        // was instantiated last, so `Circle::area(radius, segments, closed)`
        // silently reports another function's parameter names. `template for`
        // keeps each `std::define_static_string` at the point of use, where the
        // reflection is a constexpr local rather than a template argument, and
        // reads correctly. Do not "simplify" this back into a pack helper
        // without re-checking tests/param_names.cpp, which pins the behaviour.
        template <std::meta::info Fn> inline std::vector<GenParam> params_of() {
            std::vector<GenParam> out;
            template for (constexpr auto p :
                          std::define_static_array(std::meta::parameters_of(Fn))) {
                using P = typename[:std::meta::type_of(p):];
                GenParam gp;
                // A parameter declared without a name — `void f(double, int n)`,
                // routine in an interface header — has no identifier to read;
                // the positional fallback below fills it in.
                if constexpr (std::meta::has_identifier(p)) {
                    constexpr const char *id =
                        rosetta::static_string(std::meta::identifier_of(p));
                    gp.name = id;
                }
                gp.type           = type_descriptor<std::remove_cvref_t<P>>();
                gp.is_ref         = std::is_lvalue_reference_v<P>;
                gp.is_mutable_ref = std::is_lvalue_reference_v<P> &&
                                    !std::is_const_v<std::remove_reference_t<P>>;
                // A REFERENCE to a C string (`const char *&`, an output the
                // callee writes) cannot be fed from the adapter's local string:
                // leave it unmarshalable rather than adapted.
                // Likewise a reference to a POINTER (`vtkIdList *&`, an output
                // handle): no binding can hand the callee an lvalue pointer to
                // write through, so it is not a pointer parameter at all.
                if constexpr (std::is_reference_v<P>) {
                    gp.type.is_cstring = false;
                    gp.type.is_pointer = false;
                }
                constexpr bool has_def = std::meta::has_default_argument(p);
                gp.has_default         = has_def;
                out.push_back(std::move(gp));
            }
            name_unnamed_params(out);
            return out;
        }

        // Same GenParam shape, built from a TYPE pack instead of from a
        // function's reflection. This is the overload-selection path: an
        // overloaded name has no reflection to walk (`^^name` is ill-formed for
        // an overload set), but its signature — a plain function type — decomposes
        // here. Kept beside params_of so the two stay in step; the ref /
        // mutable-ref rules are literally the same expressions.
        //
        // A function TYPE carries no declaration, so this path cannot know
        // parameter names or default arguments: every entry keeps the positional
        // "argN" and has_default stays false. Harvested doc comments can still
        // reach it — apply_doc_comments matches such an entry by arity alone,
        // and takes the parameter names from the header when it does.
        template <typename... A> inline std::vector<GenParam> params_from_types() {
            std::vector<GenParam> out;
            out.reserve(sizeof...(A));
            std::size_t i = 0;
            // Field-by-field rather than an aggregate initializer: GenParam has
            // grown a doc string and two default-argument members between `type`
            // and `is_ref`, and a positional list silently assigns the wrong
            // ones the next time it grows again.
            (
                [&] {
                    GenParam gp;
                    gp.name           = "arg" + std::to_string(i++);
                    gp.type           = type_descriptor<std::remove_cvref_t<A>>();
                    gp.is_ref         = std::is_lvalue_reference_v<A>;
                    gp.is_mutable_ref = std::is_lvalue_reference_v<A> &&
                                        !std::is_const_v<std::remove_reference_t<A>>;
                    out.push_back(std::move(gp));
                }(),
                ...);
            return out;
        }

        // Decompose a function type into the IR's return / parameter descriptors.
        // Undefined primary: a "signature" that is not a function type is a
        // manifest error the compiler reports at the point of the generated
        // driver, where the user's own spelling is visible.
        template <typename Sig> struct fn_sig_of;
        template <typename R, typename... A> struct fn_sig_of<R(A...)> {
            static GenType               ret() { return type_descriptor<std::remove_cvref_t<R>>(); }
            static constexpr bool        ret_is_ref = std::is_lvalue_reference_v<R>;
            static std::vector<GenParam> params() { return params_from_types<A...>(); }
        };

        // "void(GEO::Mesh &, bool)" -> "void(*)(GEO::Mesh &, bool)": the pointer
        // form the disambiguating static_cast needs. The insertion point is the
        // first `(` outside any template argument list — `std::vector<int>(int)`
        // must not split at the `<`-nested parens a function-pointer template
        // argument could carry.
        inline std::string fn_ptr_spelling(const std::string &sig) {
            int depth = 0;
            for (std::size_t i = 0; i < sig.size(); ++i) {
                if (sig[i] == '<') {
                    ++depth;
                } else if (sig[i] == '>') {
                    --depth;
                } else if (sig[i] == '(' && depth == 0) {
                    return sig.substr(0, i) + "(*)" + sig.substr(i);
                }
            }
            return sig; // not a function type — the driver will not have compiled
        }

        // The address-of expression a backend emits for a free function:
        // `&api::add` normally, and a cast to the selected signature when the
        // manifest picked one overload of a set (GenFunction::sig_cpp). The cast
        // is required in every position a function pointer is formed — `m.def`,
        // `emscripten::function`, `set_function`, and the `<&fn>` template
        // arguments the expanded node / C# / Java backends spell.
        inline std::string fn_addr(const GenFunction &f) {
            if (f.sig_cpp.empty()) {
                return "&" + f.qualified;
            }
            return "static_cast<" + fn_ptr_spelling(f.sig_cpp) + ">(&" + f.qualified + ")";
        }

        // The callee an emitted adapter lambda spells: the plain name normally
        // (letting C++ overload resolution match the lambda's own arguments), and
        // the cast function pointer when the manifest selected one overload — a
        // pointer is directly callable, and it pins the choice to the signature
        // the manifest named instead of re-resolving on the ADAPTED argument
        // types, which are not always the declared ones.
        inline std::string fn_call_expr(const GenFunction &f) {
            return f.sig_cpp.empty() ? f.qualified : fn_addr(f);
        }

        // An overloaded free function is invisible to a backend that splices its
        // reflection (`^^qualified`): there is no reflection for one member of an
        // overload set. Such a backend skips the entry and says so, once.
        inline bool fn_needs_reflection_skip(const GenFunction &f, const char *lang) {
            if (f.sig_cpp.empty()) {
                return false;
            }
            std::fprintf(stderr,
                         "rosetta::%s: free function '%s' selects one overload by signature, "
                         "which this backend cannot spell (it splices ^^%s) — skipped\n",
                         lang, f.qualified.c_str(), f.qualified.c_str());
            return true;
        }

        // Fully qualified name of T: enclosing namespaces AND classes
        // ("stressinv::NodalPlane::Planes"). Unlike class_namespace(), which
        // stops at the first non-namespace scope, this keeps walking through
        // outer classes, so a nested type keeps its owner in the spelling.
        template <typename T> inline std::string qualified_class_name() {
            // dealias inside: ^^T through an alias template (remove_cvref_t)
            // reflects the alias, whose parent is the alias's own scope.
            //
            // A class template SPECIALIZATION has no plain identifier, so this
            // used to fall back to display_string_of and prefix the result like
            // an ordinary identifier — which left every template ARGUMENT
            // unqualified and the emitted spelling uncompilable. See
            // qualified_type_spelling(), which composes the template-id from
            // template_of / template_arguments_of instead.
            constexpr const char *n =
                rosetta::static_string(qualified_type_spelling(^^T));
            return std::string(n);
        }

        // Replace standalone occurrences of `token` in `s` by `repl` — same
        // word-boundary rules as the backends' qualify_std(): the match must
        // not be part of a longer identifier nor already qualified.
        inline std::string replace_type_token(std::string s, std::string_view token,
                                              const std::string &repl) {
            auto ident_char = [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_';
            };
            std::string::size_type pos = 0;
            while ((pos = s.find(token, pos)) != std::string::npos) {
                const bool left_ok = pos == 0 || (!ident_char(s[pos - 1]) && s[pos - 1] != ':');
                const std::string::size_type end = pos + token.size();
                const bool right_ok              = end >= s.size() || !ident_char(s[end]);
                if (left_ok && right_ok) {
                    s.replace(pos, token.size(), repl);
                    pos += repl.size();
                } else {
                    pos = end;
                }
            }
            return s;
        }

        // Re-qualify the user-class token of an IR type inside an EXACT spelling
        // (ret_cpp / param_cpp / ctor_param_cpp). display_string_of prints user
        // types unqualified ("Data &"); the emitted `using namespace` directives
        // resolve that — until two bound namespaces declare the same identifier
        // (the "expose" rename case), where the bare token is ambiguous. The IR
        // knows which class the type actually is, so swap the token for its
        // qualified form (recursing into vector elements and callback
        // signatures). Already-qualified occurrences are left alone.
        inline std::string qualify_objects(std::string s, const GenType &t) {
            if (!t.object.empty() && !t.object_qualified.empty() &&
                t.object != t.object_qualified) {
                s = replace_type_token(std::move(s), t.object, t.object_qualified);
            }
            for (const auto &e : t.element) {
                s = qualify_objects(std::move(s), e);
            }
            for (const auto &cb : t.callback_sig) {
                s = qualify_objects(std::move(s), cb);
            }
            return s;
        }

        // Exact C++ spelling of a reflected type (cv- and ref-qualifiers kept),
        // prettified only for the libc++ basic_string spelling. Unlike
        // type_descriptor (which strips cvref for the language-neutral kind),
        // this is what a trampoline override signature must reproduce verbatim.
        // display_string_of spells a class nested inside another class by its
        // bare identifier ("Planes" for stressinv::NodalPlane::Planes); the
        // emitted code opens namespaces (using_namespaces_of) but cannot open
        // classes, so the bare token would not resolve — re-qualify it with
        // its full parent chain (always legal, whatever scope it lands in).
        template <std::meta::info Ty> inline std::string exact_spelling() {
            constexpr const char *s = rosetta::static_string(rosetta::display_type(Ty));
            std::string out         = prettify(s);
            using U                 = std::remove_cvref_t<typename[:Ty:]>;
            if constexpr (std::is_class_v<U> || std::is_enum_v<U>) {
                // dealias before parent_of: ^^U reflects the remove_cvref_t
                // alias, whose parent is the alias's scope, not U's owner.
                constexpr std::meta::info ur = std::meta::dealias(^^U);
                if constexpr (std::meta::has_identifier(ur) &&
                              std::meta::is_type(std::meta::parent_of(ur))) {
                    constexpr const char *id =
                        rosetta::static_string(std::meta::identifier_of(ur));
                    out = replace_type_token(std::move(out), id, qualified_class_name<U>());
                }
            }
            return portable_integers(std::move(out));
        }

        // signal_traits<S>::method with {Field} / {field} expanded.
        inline std::string signal_method_name(std::string pattern, const std::string &field) {
            std::string cap = field;
            if (!cap.empty() && cap[0] >= 'a' && cap[0] <= 'z') {
                cap[0] = char(cap[0] - 'a' + 'A');
            }
            for (const auto &[key, value] :
                 {std::pair<std::string, std::string>{"{Field}", cap}, {"{field}", field}}) {
                for (std::string::size_type p = 0;
                     (p = pattern.find(key, p)) != std::string::npos; p += value.size()) {
                    pattern.replace(p, key.size(), value);
                }
            }
            return pattern;
        }

        // The thunk a signal's connect method calls: one per (class, member),
        // in namespace rosetta_sig, named after both so it cannot collide.
        inline std::string signal_thunk_name(const std::string &qualified_class,
                                             const std::string &field) {
            std::string n;
            for (std::size_t i = 0; i < qualified_class.size(); ++i) {
                if (qualified_class.compare(i, 2, "::") == 0) {
                    n += '_';
                    ++i;
                } else {
                    const char ch = qualified_class[i];
                    const bool id = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                                    (ch >= '0' && ch <= '9') || ch == '_';
                    n += id ? ch : '_';
                }
            }
            return "rosetta_sig::" + n + "__" + field;
        }

        // GenSignal for member `field` of type S in class T: the connect method
        // takes signal_traits<S>::function and returns ::connection.
        template <typename T, typename S> inline GenSignal describe_signal(const char *field) {
            using Tr  = rosetta::signal_traits<S>;
            using Fn  = typename Tr::function;
            using Con = typename Tr::connection;
            GenSignal sig;
            sig.field = field;
            constexpr const char *sp =
                std::define_static_string(std::meta::display_string_of(std::meta::dealias(^^S)));
            sig.signal_cpp   = prettify(sp);
            sig.connect_expr = Tr::connect;

            GenMethod &m = sig.connect;
            m.name       = signal_method_name(Tr::method, field);
            GenParam p;
            p.name       = "fn";
            p.type       = type_descriptor<Fn>();
            p.type.spelling = exact_spelling<std::meta::dealias(^^Fn)>();
            m.params.push_back(p);
            m.param_cpp.push_back(p.type.spelling);
            m.ret = type_descriptor<Con>();
            if constexpr (std::is_void_v<Con>) {
                m.ret_cpp = "void";
            } else {
                m.ret_cpp = exact_spelling<std::meta::dealias(^^Con)>();
            }
            m.is_extension  = true;
            m.ext_qualified = signal_thunk_name(qualified_class_name<T>(), field);
            m.doc = std::string("Connect a function to the `") + field + "` signal.";
            return sig;
        }

        template <std::meta::info Fn, std::size_t... Is>
        inline std::vector<std::string> param_cpp_impl(std::index_sequence<Is...>) {
            constexpr auto           ps = std::define_static_array(std::meta::parameters_of(Fn));
            std::vector<std::string> out;
            (out.push_back(exact_spelling<std::meta::type_of(ps[Is])>()), ...);
            return out;
        }

        template <std::meta::info Fn> inline std::vector<std::string> param_cpp_of() {
            constexpr auto n = std::define_static_array(std::meta::parameters_of(Fn)).size();
            return param_cpp_impl<Fn>(std::make_index_sequence<n>{});
        }

        // Is `ty` declared (transitively) inside namespace std? Walks the
        // parent chain and checks the outermost named scope.
        consteval bool in_std_namespace(std::meta::info ty) {
            std::meta::info scope = std::meta::parent_of(ty);
            std::meta::info root  = scope;
            while (std::meta::has_identifier(scope)) {
                root  = scope;
                scope = std::meta::parent_of(scope);
            }
            return std::meta::is_namespace(root) && std::meta::has_identifier(root) &&
                   std::meta::identifier_of(root) == std::string_view("std");
        }

        // Constructor-parameter spelling: like exact_spelling, except a
        // parameter whose decayed type lives in namespace std is spelled BY
        // VALUE. Those types cross the language boundary by conversion — the
        // argument the binding passes is a caster temporary — and the value
        // spelling routes construction to the move overload rather than a
        // const& one that may capture a dangling reference (e.g. a view ctor
        // like Serie(const std::vector<double>&, size_t): with the const&
        // spelling, first-match overload dispatch hands every script call to
        // the view ctor and the object ends up referencing freed memory).
        // Parameters of user class types keep their exact spelling: they
        // arrive as references to live registered objects, and a class may
        // deliberately store that reference (e.g. StressDomain's model).
        template <std::meta::info Ty> inline std::string ctor_param_spelling() {
            using U = std::remove_cvref_t<typename[:Ty:]>;
            if constexpr (std::is_class_v<U>) {
                if constexpr (!in_std_namespace(std::meta::dealias(^^U))) {
                    return exact_spelling<Ty>();
                } else {
                    return exact_spelling<std::meta::remove_cvref(Ty)>();
                }
            } else {
                return exact_spelling<std::meta::remove_cvref(Ty)>();
            }
        }

        template <std::meta::info Fn, std::size_t... Is>
        inline std::vector<std::string> ctor_param_cpp_impl(std::index_sequence<Is...>) {
            constexpr auto           ps = std::define_static_array(std::meta::parameters_of(Fn));
            std::vector<std::string> out;
            (out.push_back(ctor_param_spelling<std::meta::type_of(ps[Is])>()), ...);
            return out;
        }

        template <std::meta::info Fn> inline std::vector<std::string> ctor_param_cpp_of() {
            constexpr auto n = std::define_static_array(std::meta::parameters_of(Fn)).size();
            return ctor_param_cpp_impl<Fn>(std::make_index_sequence<n>{});
        }

        // --- Trampoline signature representability, evaluated at reflection time ---
        // Baked into GenMethod::sig_bindable so a backend (which only sees the
        // string IR) can skip emitting a *trampoline override* it could not compile.
        // This is the conservative common denominator across language backends:
        //   * no raw C arrays (no caster anywhere);
        //   * no pointers — marshalling a raw pointer back across the boundary for a
        //     host-language override is not something every backend supports (pybind
        //     handles a pointer to a *registered* type, but Node-API's to_napi has no
        //     conversion for a bare pointer at all), so an overridable signature must
        //     avoid them. Normal (non-overridable) methods are still bound through
        //     each backend's own per-type gate, which may accept pointers.
        //   * a std::vector recurses into its element (a vector<T*> is thus rejected).
        // Value/reference parameters of complete types are fine for every backend.
        template <class T> struct sig_vector_elem {
            static constexpr bool is = false;
            using type               = void;
        };
        template <class E, class A> struct sig_vector_elem<std::vector<E, A>> {
            static constexpr bool is = true;
            using type               = E;
        };

        template <class T> consteval bool sig_type_bindable() {
            using U = std::remove_cvref_t<T>;
            if constexpr (std::is_array_v<std::remove_reference_t<T>>) {
                return false;
            } else if constexpr (std::is_pointer_v<U>) {
                return false;
            } else if constexpr (rosetta::is_sequence<U>::value || rosetta::is_matrix<U>::value) {
                // A trait-registered foreign container in a VIRTUAL signature:
                // the trampoline override must spell the exact type, but the
                // exact spelling is unqualified (display_string_of) and
                // qualify_std would mis-qualify it to std::vector — the
                // override then would not override. The method itself still
                // binds callable through the sequence adapters; only the
                // script-side override is off the table.
                return false;
            } else if constexpr (sig_vector_elem<U>::is) {
                return sig_type_bindable<typename sig_vector_elem<U>::type>();
            } else {
                return std::is_arithmetic_v<U> || std::is_enum_v<U> || std::is_void_v<U> ||
                       requires { sizeof(U); };
            }
        }

        template <std::meta::info Fn, std::size_t... Is>
        consteval bool sig_params_bindable(std::index_sequence<Is...>) {
            constexpr auto params = std::define_static_array(std::meta::parameters_of(Fn));
            return (sig_type_bindable<typename[:std::meta::type_of(params[Is]):]>() && ...);
        }
        template <std::meta::info Fn> consteval bool sig_fn_bindable() {
            constexpr auto arity = std::meta::parameters_of(Fn).size();
            return sig_type_bindable<typename[:std::meta::return_type_of(Fn):]>() &&
                   sig_params_bindable<Fn>(std::make_index_sequence<arity>{});
        }

        // The names that form an overload SET in the scope of class `start`:
        // every member function (and member function template) named alike
        // across the class and all its bases, at any access, deduplicated by
        // function type so an override does not count twice. Computed ONCE per
        // class — names sorted, then grouped — because a per-method walk of a
        // deep hierarchy (vtkPolyData: ~1500 members across its bases, ~400
        // methods) made the walk quadratic and the generator hours long.
        consteval std::vector<const char *> overloaded_names_of(std::meta::info start) {
            const auto ctx = std::meta::access_context::unchecked();
            // Parallel arrays: std::sort cannot move a std::meta::info (a
            // consteval-only type) inside a constant expression, so only an
            // index array is sorted.
            std::vector<std::string_view> names;
            std::vector<std::meta::info>  keys;
            std::vector<std::meta::info>  todo{start};
            while (!todo.empty()) {
                const std::meta::info cls = todo.back();
                todo.pop_back();
                for (auto m : std::meta::members_of(cls, ctx)) {
                    if (!std::meta::has_identifier(m)) {
                        continue;
                    }
                    if (std::meta::is_function_template(m)) {
                        // No single type: the template itself is the key.
                        names.push_back(std::meta::identifier_of(m));
                        keys.push_back(m);
                    } else if (std::meta::is_function(m)) {
                        names.push_back(std::meta::identifier_of(m));
                        keys.push_back(std::meta::type_of(m));
                    }
                }
                for (auto b : std::meta::bases_of(cls, ctx)) {
                    todo.push_back(std::meta::type_of(b));
                }
            }
            std::vector<std::size_t> order(names.size());
            for (std::size_t i = 0; i < order.size(); ++i) {
                order[i] = i;
            }
            std::sort(order.begin(), order.end(),
                      [&](std::size_t a, std::size_t b) { return names[a] < names[b]; });
            std::vector<const char *> out;
            for (std::size_t i = 0; i < order.size();) {
                std::size_t                  j = i;
                std::vector<std::meta::info> distinct;
                for (; j < order.size() && names[order[j]] == names[order[i]]; ++j) {
                    const std::meta::info k = keys[order[j]];
                    bool                  seen = false;
                    for (const auto &d : distinct) {
                        seen = seen || d == k;
                    }
                    if (!seen) {
                        distinct.push_back(k);
                    }
                }
                if (distinct.size() > 1) {
                    out.push_back(rosetta::static_string(names[order[i]]));
                }
                i = j;
            }
            return out;
        }

        // Is `&T::name` an overload SET in C++ — does spelling the member
        // pointer need a disambiguating cast? Lookup for `&T::f` starts at the
        // BOUND class T and ignores access, so:
        //
        //   - a protected sibling still makes the name ambiguous
        //     (vtkDataSetAlgorithm: public GetInput(), protected GetInput(int));
        //   - a `using Base::f;` beside a local f() brings the base's into the
        //     set, and reflection has no view of the using-declaration itself
        //     (vtkDataSetAttributes::RemoveArray);
        //   - overloads may arrive from several bases (vtkAffineTypeFloat32Array
        //     ::Initialize) or include a member template (vtkPixelExtent::SetData);
        //   - an OVERRIDE has its base's type, so it does not count twice.
        //
        // Over-reporting is safe — the cast names the entry's exact signature,
        // which is valid whether or not it was needed (a base member pointer
        // converts to the derived one implicitly).
        template <class T> inline bool name_is_overloaded(const std::string &name) {
            static constexpr auto names =
                std::define_static_array(overloaded_names_of(std::meta::dealias(^^T)));
            for (const char *n : names) {
                if (name == n) {
                    return true;
                }
            }
            return false;
        }

        inline std::string num_str(double d); // defined below; used by default_value_str
        inline void apply_default_values(GenMethod &m); // defined below; used by the IR walk

        // Render a field's default member initializer (read from a default-built
        // instance) to a string, for the kinds that map to a scalar property.
        template <class F> inline std::string default_value_str(const F &v) {
            if constexpr (std::is_same_v<F, bool>) {
                return v ? "1" : "0";
            } else if constexpr (std::is_enum_v<F>) {
                return std::to_string(static_cast<long long>(v));
            } else if constexpr (std::is_integral_v<F>) {
                return std::to_string(v);
            } else if constexpr (std::is_floating_point_v<F>) {
                return num_str(static_cast<double>(v));
            } else if constexpr (std::is_same_v<F, std::string>) {
                return v;
            } else {
                return {}; // vectors / objects — no scalar default
            }
        }

        // Walk visitor that collects member type info into a GenClass. Templated
        // on T so it can read default member initializers from a default instance.
        template <class T> struct IRVisitor {
            GenClass &out;

            template <std::meta::info Fld, auto... Anns> void field(const char *name) {
                // A signal member (rosetta/signal.h) is not data: it is recorded
                // as a connect method, apart from the fields, for the backends
                // that bind signals.
                if constexpr (rosetta::signal_traits<std::remove_cvref_t<
                                  typename[:std::meta::type_of(Fld):]>>::enabled) {
                    using S = std::remove_cvref_t<typename[:std::meta::type_of(Fld):]>;
                    GenSignal sig = describe_signal<T, S>(name);
                    sig.doc       = ann::get_or<doc>(doc{""}, Anns...).text;
                    if (!sig.doc.empty()) {
                        sig.connect.doc = sig.doc;
                    }
                    sig.declaring_class =
                        qualified_class_name<typename[:std::meta::parent_of(Fld):]>();
                    sig.connect.declaring_class = sig.declaring_class;
                    out.signals.push_back(std::move(sig));
                    return;
                }
                GenField gf;
                gf.name = name;
                gf.type =
                    type_descriptor<std::remove_cvref_t<typename[:std::meta::type_of(Fld):]>>();
                gf.type.is_cstring = false; // signatures only — see GenType::is_cstring
                gf.is_readonly = ann::has<readonly>(Anns...);
                gf.doc         = ann::get_or<doc>(doc{""}, Anns...).text;
                if constexpr (ann::has<range>(Anns...)) {
                    constexpr auto r = ann::get_or<range>(range{0, 0}, Anns...);
                    gf.range         = GenRange{true, r.min, r.max};
                }
                if constexpr (ann::has<combobox>(Anns...)) {
                    constexpr auto cb = ann::get_or<combobox>(combobox{}, Anns...);
                    for (std::size_t i = 0; i < cb.count; ++i) {
                        gf.choices.push_back(cb.choices[i]);
                    }
                }
                // Default value: read the member from a default-built instance —
                // but only for field kinds default_value_str can render (scalars,
                // enums, strings). For anything else the instance would be built
                // for nothing, and `T tmp{}` odr-uses T's constructor: the driver
                // links no user library, so a header-declared ctor (GEO::Mesh)
                // would break the generator link.
                {
                    using F = std::remove_cvref_t<typename[:std::meta::type_of(Fld):]>;
                    if constexpr (std::is_default_constructible_v<T> &&
                                  (std::is_arithmetic_v<F> || std::is_enum_v<F> ||
                                   std::is_same_v<F, std::string>)) {
                        T tmp{};
                        gf.default_value = default_value_str<F>(tmp.[:Fld:]);
                    }
                }
                // Every annotation, type-erased — backends query what they want.
                (gf.annotations.emplace_back(Anns), ...);
                gf.declaring_class = qualified_class_name<typename[:std::meta::parent_of(Fld):]>();
                out.fields.push_back(std::move(gf));
            }

            template <std::meta::info Fn, auto... Anns> void method_instance(const char *name) {
                constexpr auto vs = ann::get_or<virtual_spec>(virtual_spec{}, Anns...);
                push_method<Fn>(name, false, ann::get_or<doc>(doc{""}, Anns...).text,
                                ann::has<virtual_spec>(Anns...), vs);
                (out.methods.back().annotations.emplace_back(Anns), ...);
                apply_default_values(out.methods.back());
            }

            template <std::meta::info Fn, auto... Anns> void method_static(const char *name) {
                // static members are never virtual; pass a default virtual_spec.
                push_method<Fn>(name, true, ann::get_or<doc>(doc{""}, Anns...).text, false,
                                virtual_spec{});
                (out.methods.back().annotations.emplace_back(Anns), ...);
                apply_default_values(out.methods.back());
            }

            template <std::meta::info Ctor, auto... /*Anns*/> void constructor() {
                // Parameter spellings a code-emitting backend can reproduce in
                // `py::init<...>()` without reflection on the target — std
                // types by value, see ctor_param_spelling(). A const&/&& pair
                // (Serie's view/owning vector ctors) collapses to one value
                // spelling: keep the first, the emitted init is identical.
                auto cpp = ctor_param_cpp_of<Ctor>();
                for (const auto &prev : out.ctor_param_cpp) {
                    if (prev == cpp) {
                        return;
                    }
                }
                out.ctors.push_back(params_of<Ctor>());
                out.ctor_param_cpp.push_back(std::move(cpp));
            }

        private:
            template <std::meta::info Fn>
            void push_method(const char *name, bool is_static, const char *docstr, bool is_virtual,
                             virtual_spec vs) {
                GenMethod m;
                m.name      = name;
                m.is_static = is_static;
                m.ret       = type_descriptor<
                    std::remove_cvref_t<typename[:std::meta::return_type_of(Fn):]>>();
                m.params      = params_of<Fn>();
                m.doc         = docstr;
                m.is_virtual  = is_virtual;
                m.is_pure     = vs.pure;
                m.is_const    = std::meta::is_const(Fn);
                m.is_noexcept = std::meta::is_noexcept(Fn);
                m.ret_cpp      = exact_spelling<std::meta::return_type_of(Fn)>();
                m.param_cpp    = param_cpp_of<Fn>();
                m.sig_bindable = sig_fn_bindable<Fn>();
                m.ret_is_ref =
                    std::is_lvalue_reference_v<typename[:std::meta::return_type_of(Fn):]>;
                m.is_overloaded = name_is_overloaded<T>(name);
                m.declaring_class = qualified_class_name<typename[:std::meta::parent_of(Fn):]>();
                out.methods.push_back(std::move(m));
            }
        };

        // Fill GenMethod::overload_index / overload_count across one class's
        // method list. Grouping is by BINDING NAME in declaration order, which is
        // the collision the target language actually sees — so an extension
        // method that lands on a member's name joins that set, and this must be
        // re-run after generate() attaches extensions.
        inline void number_overloads(std::vector<GenMethod> &methods) {
            for (std::size_t i = 0; i < methods.size(); ++i) {
                std::size_t index = 0;
                std::size_t count = 0;
                for (std::size_t j = 0; j < methods.size(); ++j) {
                    if (methods[j].name != methods[i].name) {
                        continue;
                    }
                    index += (j < i) ? 1 : 0;
                    ++count;
                }
                methods[i].overload_index = index;
                methods[i].overload_count = count;
            }
        }

        // A readable type name for human docs: vectors as `element[]`, everything
        // else its prettified C++ spelling (falling back to the neutral kind).
        inline std::string readable_type(const GenType &t) {
            if (t.kind == "vector") {
                return (t.element.empty() ? std::string("any") : readable_type(t.element.front())) +
                       "[]";
            }
            if (!t.spelling.empty()) {
                return t.spelling;
            }
            if (t.kind == "object" || t.kind == "enum") {
                return t.object.empty() ? "any" : t.object;
            }
            return t.kind;
        }

        // Format a range bound as a clean number (drop a trailing ".0…").
        // %g keeps tiny magnitudes exact ("1e-10") — std::to_string would
        // collapse a solver tolerance to "0.000000" and emit a wrong bound.
        inline std::string num_str(double d) {
            if (d == static_cast<long long>(d)) {
                return std::to_string(static_cast<long long>(d));
            }
            char buf[32];
            std::snprintf(buf, sizeof buf, "%g", d);
            return buf;
        }

        // A double as the SHORTEST decimal that reads back to the same value —
        // for text that is re-emitted as C++ (a default argument), where %g's six
        // digits would silently change 1.2345678 into 1.23457.
        inline std::string num_lit(double d) {
            if (d == static_cast<long long>(d) && std::abs(d) < 1e15) {
                return std::to_string(static_cast<long long>(d));
            }
            char buf[40];
            for (int prec = 1; prec <= 17; ++prec) {
                std::snprintf(buf, sizeof buf, "%.*g", prec, d);
                if (std::strtod(buf, nullptr) == d) {
                    break;
                }
            }
            return buf;
        }

        // rosetta::default_value{"param", v} on a method: the parameter becomes
        // defaulted in the IR, exactly as if its C++ default had been harvested
        // from the header — so every backend that renders defaults (keyword
        // arguments, optional TypeScript parameters, OpenAPI `default`, reference
        // signatures, the dynamic model) picks it up. The annotation wins over a
        // harvested spelling: it was written for the binding.
        inline void apply_default_values(GenMethod &m) {
            for (const auto &a : m.annotations) {
                const auto *d = std::any_cast<rosetta::default_value>(&a);
                if (!d) {
                    continue;
                }
                for (auto &p : m.params) {
                    if (p.name != d->param) {
                        continue;
                    }
                    p.has_default = true;
                    if (d->text) {
                        std::string lit = "\"";
                        for (const char *c = d->text; *c; ++c) {
                            if (*c == '"' || *c == '\\') {
                                lit += '\\';
                            }
                            lit += *c;
                        }
                        p.default_text = lit + "\"";
                    } else if (p.type.kind == "boolean") {
                        p.default_text = d->number != 0 ? "true" : "false";
                    } else {
                        p.default_text = num_lit(d->number);
                    }
                }
            }
        }

        // The per-class Markdown fragment (heading + field table + methods),
        // rendered from the erased IR. Used as GenClass::doc (README bodies and
        // the markdown backend) and by rosetta::to_markdown<T>(). Mirrors what the
        // former <rosetta/docgen.h> produced, but from GenClass rather than a walk.
        // One parameter as a reader sees it: `name: type = default`, with the
        // default shown only when its spelling was recovered. A parameter known
        // to be optional but whose default could not be spelled reads
        // `name?: type`, which is true and says less rather than saying wrong.
        inline std::string readable_param(const GenParam &p) {
            std::string s = p.name;
            if (p.has_default && p.default_text.empty()) {
                s += "?";
            }
            s += ": " + readable_type(p.type);
            if (!p.default_text.empty()) {
                s += " = " + p.default_text;
            }
            return s;
        }

        // The annotation-carried facts a reference page states about a member,
        // as (label, text) pairs in a fixed order: unit, constraints (beyond
        // range / choices, which every renderer already shows), behaviour,
        // example, lifecycle. One list, so markdown, HTML and TSDoc agree.
        inline std::vector<std::pair<std::string, std::string>>
        ann_facts(const std::vector<std::any> &anns) {
            std::vector<std::pair<std::string, std::string>> out;
            if (const auto *a = find_annotation<rosetta::unit>(anns)) out.emplace_back("unit", a->text);
            if (const auto *a = find_annotation<rosetta::min>(anns)) out.emplace_back("min", num_str(a->value));
            if (const auto *a = find_annotation<rosetta::max>(anns)) out.emplace_back("max", num_str(a->value));
            if (const auto *a = find_annotation<rosetta::length>(anns)) {
                out.emplace_back("length", std::to_string(a->lo) + ".." + std::to_string(a->hi));
            }
            if (const auto *a = find_annotation<rosetta::regex>(anns)) out.emplace_back("pattern", a->pattern);
            if (const auto *a = find_annotation<rosetta::requires_>(anns)) {
                out.emplace_back("requires", std::string(a->expr) +
                                                 (*a->message ? std::string(" — ") + a->message : ""));
            }
            if (const auto *a = find_annotation<rosetta::confirm>(anns)) {
                out.emplace_back("destructive", a->question);
            } else if (find_annotation<rosetta::destructive>(anns)) {
                out.emplace_back("destructive", "");
            }
            if (find_annotation<rosetta::expensive>(anns)) out.emplace_back("expensive", "");
            if (const auto *a = find_annotation<rosetta::example>(anns)) out.emplace_back("example", a->json);
            if (const auto *a = find_annotation<rosetta::deprecated>(anns)) {
                out.emplace_back("deprecated", *a->use ? std::string("use ") + a->use : std::string());
            }
            if (const auto *a = find_annotation<rosetta::since>(anns)) out.emplace_back("since", a->version);
            return out;
        }

        inline std::string class_markdown(const GenClass &gc) {
            std::string out = "# " + exposed_of(gc) + "\n\n";
            // The class's own documentation, when the header carried one.
            if (!gc.brief.empty()) {
                out += gc.brief + "\n\n";
            }
            for (const auto &[label, text] : ann_facts(gc.annotations)) {
                out += "*" + label + "*" + (text.empty() ? "" : ": " + text) + "\n\n";
            }
            if (!gc.fields.empty()) {
                out +=
                    "## Fields\n\n| Name | Type | Description |\n|------|------|-------------|\n";
                for (const auto &f : gc.fields) {
                    std::string desc = f.doc;
                    auto        add  = [&](const std::string &tag) {
                        if (!desc.empty()) {
                            desc += " ";
                        }
                        desc += tag;
                    };
                    if (f.range.has) {
                        add("(range: " + num_str(f.range.min) + ".." + num_str(f.range.max) + ")");
                    }
                    if (!f.choices.empty()) {
                        std::string c = "(choices: ";
                        for (std::size_t i = 0; i < f.choices.size(); ++i) {
                            c += (i ? ", " : "") + f.choices[i];
                        }
                        add(c + ")");
                    }
                    if (f.is_readonly) {
                        add("_(readonly)_");
                    }
                    for (const auto &[label, text] : ann_facts(f.annotations)) {
                        add("_(" + label + (text.empty() ? "" : ": " + text) + ")_");
                    }
                    out +=
                        "| `" + f.name + "` | `" + readable_type(f.type) + "` | " + desc + " |\n";
                }
            }
            if (!gc.methods.empty()) {
                out += (gc.fields.empty() ? "" : "\n");
                out += "## Methods\n\n";
                for (const auto &m : gc.methods) {
                    out += "### `";
                    out += (m.is_static ? "static " : "");
                    out += m.name + "(";
                    for (std::size_t i = 0; i < m.params.size(); ++i) {
                        out += (i ? ", " : "") + readable_param(m.params[i]);
                    }
                    out += ") → " + readable_type(m.ret) + "`\n\n";
                    if (!m.doc.empty()) {
                        out += m.doc + "\n\n";
                    }
                    // Per-parameter documentation gets its own list rather than
                    // being folded into the prose: it is the part a reader scans
                    // for, and a table of one line per argument is what every
                    // other reference for this API looks like.
                    bool any_param_doc = false;
                    for (const auto &p : m.params) {
                        any_param_doc = any_param_doc || !p.doc.empty();
                    }
                    if (any_param_doc) {
                        for (const auto &p : m.params) {
                            if (!p.doc.empty()) {
                                out += "- `" + p.name + "` — " + p.doc + "\n";
                            }
                        }
                        out += "\n";
                    }
                    if (!m.returns.empty()) {
                        out += "*Returns:* " + m.returns + "\n\n";
                    }
                    for (const auto &[label, text] : ann_facts(m.annotations)) {
                        std::string l = label;
                        l[0]          = static_cast<char>(std::toupper(static_cast<unsigned char>(l[0])));
                        out += "*" + l + ":*" + (text.empty() ? "" : " " + text) + "\n\n";
                    }
                }
            }
            return out;
        }

        // "New*;NewInstance" -> {"New*", "NewInstance"} (holder_policy::owned).
        inline std::vector<std::string> split_globs(const char *text) {
            std::vector<std::string> out;
            std::string              cur;
            for (const char *p = text; p && *p; ++p) {
                if (*p == ';') {
                    if (!cur.empty()) {
                        out.push_back(cur);
                    }
                    cur.clear();
                } else {
                    cur += *p;
                }
            }
            if (!cur.empty()) {
                out.push_back(cur);
            }
            return out;
        }

        // Every public ancestor of `cls`, nearest first (breadth-first), as
        // compilable qualified spellings — see GenClass::ancestors.
        consteval std::vector<const char *> public_ancestors_of(std::meta::info cls) {
            const auto                   ctx = std::meta::access_context::current();
            std::vector<const char *>    out;
            std::vector<std::meta::info> seen;
            std::vector<std::meta::info> level{cls};
            while (!level.empty()) {
                std::vector<std::meta::info> next;
                for (auto c : level) {
                    for (auto b : std::meta::bases_of(c, ctx)) {
                        if (!std::meta::is_public(b)) {
                            continue;
                        }
                        const std::meta::info t = std::meta::dealias(std::meta::type_of(b));
                        bool                  dup = false;
                        for (auto s2 : seen) {
                            dup = dup || s2 == t;
                        }
                        if (dup) {
                            continue;
                        }
                        seen.push_back(t);
                        out.push_back(rosetta::static_string(qualified_type_spelling(t)));
                        next.push_back(t);
                    }
                }
                level = next;
            }
            return out;
        }

        // Erase one class to plain data — the only place reflection runs.
        template <typename T> inline GenClass describe() {
            GenClass gc;
            gc.name       = class_name<T>();
            gc.name_space = class_namespace<T>();
            gc.qualified  = qualified_class_name<T>();
            // The binding name: the trait's `expose` override (manifest
            // "expose") when present, else the reflected identifier.
            gc.expose = gc.name;
            if constexpr (requires { binding_info<T>::expose; }) {
                gc.expose = binding_info<T>::expose;
            }
            // binding_info<T>::header is the #include basename — needed by code
            // backends, but not by render-to-string callers (to_markdown / to_html),
            // which may have no specialization. Use it only when present.
            if constexpr (requires { binding_info<T>::header; }) {
                gc.header = binding_info<T>::header;
            }
            // Carry the out-of-line annotation source so re-walking backends
            // (python / node) can re-emit it into their own TUs — see
            // includes_of(). Empty when the class has no side-car.
            gc.annotations_json = std::string(rosetta::ann_json_source<T>);
            // Every class-level annotation, type-erased — backends query what
            // they want via find_annotation<A>(); the core names none of them.
            template for (constexpr auto a :
                          std::define_static_array(std::meta::annotations_of(^^T))) {
                gc.annotations.emplace_back([:std::meta::constant_of(a):]);
            }
            gc.is_default_constructible = std::is_default_constructible_v<T>;
            gc.is_abstract              = std::is_abstract_v<T>;
            gc.is_destructible          = std::is_destructible_v<T>;
            // Holder policy (manifest "holders" → rosetta::holder_policy<T>,
            // see rosetta/holder.h): the library reference-counts T itself.
            if constexpr (rosetta::holder_policy<T>::enabled) {
                using P             = rosetta::holder_policy<T>;
                gc.holder.holder    = P::holder;
                gc.holder.header    = P::header;
                gc.holder.get       = P::get;
                gc.holder.retain    = P::retain;
                gc.holder.release   = P::release;
                gc.holder.factory   = P::factory;
                gc.holder.creatable = P::creatable;
                gc.holder.owned_returns = split_globs(P::owned);
                if (!gc.holder.factory.empty() &&
                    std::find(gc.holder.owned_returns.begin(), gc.holder.owned_returns.end(),
                              gc.holder.factory) == gc.holder.owned_returns.end()) {
                    gc.holder.owned_returns.push_back(gc.holder.factory);
                }
            }
            gc.copy_or_move_assignable =
                std::is_copy_assignable_v<T> || std::is_move_assignable_v<T>;
            gc.copy_or_move_constructible =
                std::is_copy_constructible_v<T> || std::is_move_constructible_v<T>;
            // Direct public bases as qualified names; the backend filters to the
            // ones actually bound before registering the relationship.
            {
                constexpr auto ctx = std::meta::access_context::current();
                template for (constexpr auto base : std::define_static_array(
                                  std::meta::bases_of(std::meta::dealias(^^T), ctx))) {
                    if constexpr (std::meta::is_public(base)) {
                        using B              = [:std::meta::type_of(base):];
                        const std::string ns = class_namespace<B>();
                        gc.bases.push_back(ns.empty() ? class_name<B>()
                                                      : ns + "::" + class_name<B>());
                    }
                }
            }
            {
                constexpr auto anc =
                    std::define_static_array(public_ancestors_of(std::meta::dealias(^^T)));
                for (const char *a : anc) {
                    gc.ancestors.emplace_back(a);
                }
            }
            IRVisitor<T> v{gc};
            walk<T>(v);
            // Number each overload set now that the walk has filled `methods`:
            // these ordinals describe what reached the IR (see GenMethod), so
            // they can only be computed once it is complete.
            number_overloads(gc.methods);
            // Members the walk itself dropped — operators, member templates,
            // base overloads hidden by a derived declaration. Recorded for the
            // coverage report; no backend reads them.
            constexpr auto drops = std::define_static_array(detail::member_drop_texts(^^T));
            for (const drop_text &d : drops) {
                gc.dropped.push_back(GenDrop{d.member, d.signature, d.reason});
            }
            // Render the doc fragment after the walk has filled fields/methods.
            gc.doc = class_markdown(gc);
            return gc;
        }

        // Render an enum's markdown fragment (heading + value table). Used both
        // as the GenEnum::doc (README body) and by the markdown backend.
        inline std::string render_enum_markdown(const GenEnum &ge) {
            std::string s = "# " + ge.name + "\n\n";
            s += "_enum";
            if (!ge.underlying.empty()) {
                s += " : " + ge.underlying;
            }
            s += "_\n\n";
            s += "| Name | Value |\n|------|-------|\n";
            for (const auto &v : ge.values) {
                s += "| `" + v.name + "` | " + std::to_string(v.value) + " |\n";
            }
            return s;
        }

        // Erase one enum to plain data — collects its enumerators via
        // reflection. The companion to describe() for enum pack elements.
        template <typename T> inline GenEnum describe_enum() {
            GenEnum ge;
            ge.name       = class_name<T>();
            ge.name_space = class_namespace<T>();
            // Namespaces *and* enclosing classes, so a nested enum keeps its
            // owner in every emitted C++ spelling (Modeler3D::SolverMode).
            ge.qualified  = qualified_class_name<T>();
            // The binding name: the trait's `expose` override (manifest
            // "expose") when present, else the reflected identifier.
            ge.expose     = ge.name;
            if constexpr (requires { binding_info<T>::expose; }) {
                ge.expose = binding_info<T>::expose;
            }
            ge.header     = binding_info<T>::header;
            ge.underlying = rosetta::static_string(
                rosetta::display_type(std::meta::underlying_type(^^T)));
            template for (constexpr auto e :
                          std::define_static_array(std::meta::enumerators_of(^^T))) {
                constexpr const char *en = rosetta::static_string(std::meta::identifier_of(e));
                ge.values.push_back(GenEnumerator{en, static_cast<long long>([:e:])});
            }
            ge.doc = render_enum_markdown(ge);
            return ge;
        }

        // --- Foreign-sequence adapter helpers (shared by the runtime backends) ---
        // A trait-registered sequence (GenType::is_sequence) crosses the boundary
        // by COPY through a std::vector<element>: the emitted adapter declares the
        // boundary vector as its parameter, builds the foreign container before
        // the call (seq_decl_stmts) and flattens a returned one after
        // (seq_from_expr). Because the adapter CALLS the method by name with
        // concrete arguments — instead of spelling the ambiguous `&T::name`
        // member pointer — an overload set whose surviving IR entry is the
        // sequence one binds too (overload resolution happens in the adapter).

        // Adapter-marshalable? Element must round-trip a script array cheaply.
        inline bool seq_ok(const GenType &t) {
            if (!t.is_sequence || t.element.empty() || t.seq_cpp.empty()) {
                return false;
            }
            const GenType &e = t.element.front();
            return e.kind == "number" || e.kind == "boolean" || e.kind == "string" ||
                   e.kind == "enum";
        }

        // The boundary element / vector spellings ("double" / "std::vector<double>").
        inline std::string seq_elem_cpp(const GenType &t) {
            const GenType &e = t.element.front();
            if (e.kind == "string") {
                return "std::string";
            }
            if (e.kind == "boolean") {
                return "bool";
            }
            if (e.kind == "enum") {
                return e.object;
            }
            return e.spelling.empty() ? "double" : e.spelling; // number
        }
        inline std::string seq_boundary_cpp(const GenType &t) {
            return "std::vector<" + seq_elem_cpp(t) + ">";
        }

        // Statements building the foreign container `sn` from boundary vector `an`.
        inline std::string seq_decl_stmts(const GenType &t, const std::string &an,
                                          const std::string &sn, const std::string &ind) {
            return ind + t.seq_cpp + " " + sn + ";\n" +
                   ind + sn + ".resize(" + an + ".size());\n" +
                   ind + "std::copy(" + an + ".begin(), " + an + ".end(), " + sn +
                   ".begin());\n";
        }

        // Expression flattening a foreign container value/reference `expr`.
        inline std::string seq_from_expr(const GenType &t, const std::string &expr) {
            return seq_boundary_cpp(t) + "(" + expr + ".begin(), " + expr + ".end())";
        }

        // --- Foreign matrices (rosetta::is_matrix) ------------------------------
        // The same adapter, one dimension up: the boundary is a
        // std::vector<std::vector<element>> — an array of rows — and the
        // conversions are loops over operator()(i, j), the only access the
        // registration promises. Every backend reaches these through the
        // adapt_* pair below, so a method mixing a sequence and a matrix
        // parameter needs no special case anywhere.

        // Adapter-marshalable? Numbers only: a grid of strings or enums has no
        // natural script shape, and no library asks for one.
        inline bool mat_ok(const GenType &t) {
            return t.is_matrix && !t.element.empty() && !t.mat_cpp.empty() &&
                   t.element.front().kind == "number";
        }

        inline std::string mat_elem_cpp(const GenType &t) {
            const GenType &e = t.element.front();
            return e.spelling.empty() ? "double" : e.spelling;
        }
        inline std::string mat_boundary_cpp(const GenType &t) {
            return "std::vector<std::vector<" + mat_elem_cpp(t) + ">>";
        }

        // Statements building the foreign matrix `mn` from boundary array `an`.
        // The row count is the outer size and the column count the FIRST row's,
        // so a ragged array is squared off rather than read out of bounds.
        inline std::string mat_decl_stmts(const GenType &t, const std::string &an,
                                          const std::string &mn, const std::string &ind) {
            return ind + "const std::size_t " + mn + "_r = " + an + ".size();\n" + ind +
                   "const std::size_t " + mn + "_c = " + mn + "_r ? " + an +
                   ".front().size() : 0;\n" + ind + t.mat_cpp + " " + mn + ";\n" + ind + mn +
                   ".resize(" + mn + "_r, " + mn + "_c);\n" + ind + "for (std::size_t i = 0; i < " +
                   mn + "_r; ++i) {\n" + ind + "    for (std::size_t j = 0; j < " + mn +
                   "_c && j < " + an + "[i].size(); ++j) {\n" + ind + "        " + mn +
                   "(i, j) = " + an + "[i][j];\n" + ind + "    }\n" + ind + "}\n";
        }

        // Expression flattening a foreign matrix value/reference `expr`. An
        // immediately-invoked lambda, so every backend keeps its plain
        // `return <expr>;` shape for a two-loop conversion.
        inline std::string mat_from_expr(const GenType &t, const std::string &expr) {
            const std::string v = mat_boundary_cpp(t);
            return "[&] { " + v + " o(static_cast<std::size_t>(" + expr +
                   ".rows())); for (std::size_t i = 0; i < o.size(); ++i) { "
                   "o[i].resize(static_cast<std::size_t>(" +
                   expr + ".cols())); for (std::size_t j = 0; j < o[i].size(); ++j) { o[i][j] = " +
                   expr + "(i, j); } } return o; }()";
        }

        // --- std::filesystem::path ---------------------------------------------
        // The third adapted shape, and the simplest: the boundary is a plain
        // std::string, and both conversions are one expression. It rides the
        // adapter rather than getting its own path through each backend because
        // the conversion has to happen in EMITTED C++ — a `const path&`
        // parameter cannot be declared at a boundary that speaks strings.
        inline std::string path_boundary_cpp() { return "std::string"; }
        inline std::string path_decl_stmts(const std::string &an, const std::string &pn,
                                           const std::string &ind) {
            return ind + "std::filesystem::path " + pn + "(" + an + ");\n";
        }
        // `.string()` rather than `.native()`: on Windows native() is a
        // std::wstring, which no backend's string boundary accepts.
        inline std::string path_from_expr(const std::string &expr) {
            return "(" + expr + ").string()";
        }

        // --- The three shapes, as one ------------------------------------------
        // Everything below this point in the backends asks "does this type go
        // through the copy adapter, and what does its boundary look like?"
        // rather than which trait (or the path branch) put it there.
        // --- C strings (const char * / char *) --------------------------------
        // The fourth shape: a std::string boundary, the pointer handed to the
        // callee as the boundary string's data() (non-const, so a `char *`
        // parameter binds too), and a returned pointer copied into a
        // std::string — empty for nullptr, which every host language can hold.
        inline std::string cstr_decl_stmts(const std::string &an, const std::string &pn,
                                           const std::string &ind) {
            return ind + "char *" + pn + " = " + an + ".data();\n";
        }
        inline std::string cstr_from_expr(const std::string &expr) {
            return "[&]() -> std::string { const char *s = " + expr +
                   "; return s ? std::string(s) : std::string(); }()";
        }

        inline bool is_adapted(const GenType &t) {
            return t.is_sequence || t.is_matrix || t.is_path || t.is_cstring;
        }
        inline bool adapt_ok(const GenType &t) {
            if (t.is_path || t.is_cstring) {
                return true; // nothing inside a path can make it unmarshalable
            }
            return t.is_sequence ? seq_ok(t) : mat_ok(t);
        }
        inline std::string adapt_boundary_cpp(const GenType &t) {
            if (t.is_path || t.is_cstring) {
                return path_boundary_cpp(); // std::string
            }
            return t.is_sequence ? seq_boundary_cpp(t) : mat_boundary_cpp(t);
        }
        inline std::string adapt_decl_stmts(const GenType &t, const std::string &an,
                                            const std::string &sn, const std::string &ind) {
            if (t.is_path) {
                return path_decl_stmts(an, sn, ind);
            }
            if (t.is_cstring) {
                return cstr_decl_stmts(an, sn, ind);
            }
            return t.is_sequence ? seq_decl_stmts(t, an, sn, ind) : mat_decl_stmts(t, an, sn, ind);
        }
        inline std::string adapt_from_expr(const GenType &t, const std::string &expr) {
            if (t.is_path) {
                return path_from_expr(expr);
            }
            if (t.is_cstring) {
                return cstr_from_expr(expr);
            }
            return t.is_sequence ? seq_from_expr(t, expr) : mat_from_expr(t, expr);
        }
        // The adapter's local for parameter `j` — `seq0` / `mat0` / `pth0`, so
        // the generated code says which shape it is converting.
        inline std::string adapt_local(const GenType &t, std::size_t j) {
            const char *stem =
                t.is_path ? "pth" : t.is_cstring ? "str" : (t.is_sequence ? "seq" : "mat");
            return stem + std::to_string(j);
        }

        // Can this member's EXACT signature be spelled in emitted C++? A type
        // with no name of its own — a lambda's closure type, an unnamed struct,
        // a local type — comes out of display_string_of as "(anonymous type)" /
        // "(lambda at …)", which is documentation, not C++. GEO::MeshFacets has
        // one: `adjacent()` returns a `transformed_range` whose second template
        // argument is a lambda type.
        //
        // It only matters for a member that needs the DISAMBIGUATING CAST (one
        // whose class overloads the name) — everything else is spelled with a
        // bare `&T::name`, which needs no type at all. So the gates ask both
        // questions together, and such a method is skipped rather than emitted
        // as a cast that cannot compile.
        inline bool spelling_nameable(const std::string &t) {
            return t.find("(anonymous") == std::string::npos &&
                   t.find("(lambda") == std::string::npos &&
                   t.find("(unnamed") == std::string::npos;
        }
        inline bool sig_spellable(const GenMethod &m) {
            if (!spelling_nameable(m.ret_cpp)) {
                return false;
            }
            for (const auto &p : m.param_cpp) {
                if (!spelling_nameable(p)) {
                    return false;
                }
            }
            return true;
        }

        // --- std::shared_ptr ----------------------------------------------------
        // The class a type ultimately denotes for BINDING purposes: the pointee
        // for a shared_ptr, the type itself otherwise. A backend's "is this a
        // bound class?" gate asks about the pointee — `object` on a shared_ptr
        // descriptor is the literal identifier "shared_ptr", which is bound
        // nowhere — while the C++ spelling it emits stays the shared_ptr.
        inline const GenType &shared_pointee(const GenType &t) {
            return (t.is_shared_ptr && !t.element.empty()) ? t.element.front() : t;
        }

        // Accumulate the qualified names of every class this type hands across
        // the boundary inside a shared_ptr — recursing into container elements
        // and callback signatures, where one can hide.
        inline void collect_shared_pointees(const GenType &t, std::vector<std::string> &out) {
            if (t.is_shared_ptr && !t.element.empty() && !t.element[0].object_qualified.empty()) {
                const std::string &q = t.element[0].object_qualified;
                if (std::find(out.begin(), out.end(), q) == out.end()) {
                    out.push_back(q);
                }
            }
            for (const auto &e : t.element) {
                collect_shared_pointees(e, out);
            }
            for (const auto &e : t.callback_sig) {
                collect_shared_pointees(e, out);
            }
        }

        // The same, over a whole module: every pointee that appears in a field,
        // a method return or parameter, a constructor parameter or a free
        // function. Backends that must register something PER POINTEE start
        // here — pybind11's `py::class_<T, std::shared_ptr<T>>` holder and
        // embind's `.smart_ptr<std::shared_ptr<T>>` are the same question asked
        // by two frameworks.
        inline std::vector<std::string> shared_pointees(const GenContext &c) {
            std::vector<std::string> need;
            for (const auto &k : c.classes) {
                for (const auto &f : k.fields) {
                    collect_shared_pointees(f.type, need);
                }
                for (const auto &m : k.methods) {
                    collect_shared_pointees(m.ret, need);
                    for (const auto &p : m.params) {
                        collect_shared_pointees(p.type, need);
                    }
                }
                for (const auto &ct : k.ctors) {
                    for (const auto &p : ct) {
                        collect_shared_pointees(p.type, need);
                    }
                }
            }
            for (const auto &f : c.functions) {
                collect_shared_pointees(f.ret, need);
                for (const auto &p : f.params) {
                    collect_shared_pointees(p.type, need);
                }
            }
            return need;
        }

        // First occurrence of `from` replaced (a CMake template line the split
        // sources extend); unchanged when absent.
        inline std::string replace_once(std::string s, const std::string &from,
                                        const std::string &to) {
            const auto at = s.find(from);
            if (at != std::string::npos) {
                s.replace(at, from.size(), to);
            }
            return s;
        }

        // Remove `<prefix><K>.cpp` for K >= keep — parts left from an earlier,
        // more finely split generation would otherwise linger beside the new.
        inline void remove_stale_parts(const std::filesystem::path &dir, const std::string &prefix,
                                       std::size_t keep) {
            for (std::size_t k = keep;; ++k) {
                std::error_code ec;
                if (!std::filesystem::remove(dir / (prefix + std::to_string(k) + ".cpp"), ec)) {
                    break;
                }
            }
        }

        // --- Split binding sources (GenContext::binding_shards) ----------------
        // The class list cut into contiguous [begin, end) slices of near-equal
        // size — one per emitted source part. Contiguous, so registering the
        // parts in order keeps the manifest's base-before-derived order. A
        // single slice means "emit one file, as always".
        inline std::vector<std::pair<std::size_t, std::size_t>> class_slices(const GenContext &c) {
            const std::size_t n      = c.classes.size();
            std::size_t       shards = c.binding_shards;
            if (shards == 0) {
                shards = n <= 30 ? 1 : (n + 24) / 25;
            }
            shards = std::max<std::size_t>(1, std::min(shards, std::max<std::size_t>(n, 1)));
            std::vector<std::pair<std::size_t, std::size_t>> out;
            for (std::size_t k = 0; k < shards; ++k) {
                out.emplace_back(n * k / shards, n * (k + 1) / shards);
            }
            return out;
        }

        // --- Holder policies (manifest "holders", rosetta/holder.h) -----------
        // Shared by the three backends that bind reference-counted classes
        // (python, wasm, julia); everything else keeps skipping them as
        // non-destructible.

        inline bool has_holder(const GenClass &k) { return !k.holder.holder.empty(); }

        // The bound class an IR type names, by qualified spelling when known.
        inline const GenClass *bound_class_of(const GenType &t, const GenContext &c) {
            for (const auto &k : c.classes) {
                if (t.object_qualified.empty() ? k.name == t.object
                                               : qualified_of(k) == t.object_qualified) {
                    return &k;
                }
            }
            return nullptr;
        }

        // The bound class a RAW POINTER points at, when that class has a holder
        // policy — nullptr for anything else (a value, an unbound pointee, an
        // ordinarily-owned class).
        inline const GenClass *held_pointee(const GenType &t, const GenContext &c) {
            if (!t.is_pointer) {
                return nullptr;
            }
            const GenClass *k = bound_class_of(t, c);
            return k != nullptr && has_holder(*k) ? k : nullptr;
        }

        // Shell-style match of a method name against an owned_returns glob
        // ('*' any run, '?' one character).
        inline bool name_glob_match(const std::string &pat, const std::string &s,
                                    std::size_t pi = 0, std::size_t si = 0) {
            while (pi < pat.size()) {
                if (pat[pi] == '*') {
                    for (std::size_t k = si; k <= s.size(); ++k) {
                        if (name_glob_match(pat, s, pi + 1, k)) {
                            return true;
                        }
                    }
                    return false;
                }
                if (si >= s.size() || (pat[pi] != '?' && pat[pi] != s[si])) {
                    return false;
                }
                ++pi;
                ++si;
            }
            return si == s.size();
        }

        // Does `name` return a pointer that ALREADY carries a reference (a
        // factory: New, NewInstance)? Every binding of a held pointer takes a
        // reference of its own, so wrapping such a result would leak the
        // factory's — these are skipped, with the constructor covering creation.
        // The pointee's policy decides: it is the one that knows its factories.
        inline bool owned_pointer_return(const std::string &name, const GenType &ret,
                                         const GenContext &c) {
            const GenClass *p = held_pointee(ret, c);
            if (p == nullptr) {
                return false;
            }
            for (const auto &g : p->holder.owned_returns) {
                if (name_glob_match(g, name)) {
                    return true;
                }
            }
            return false;
        }

        // `vtkSmartPointer<vtkPolyData>` — the holder spelled for one class.
        inline std::string holder_spelling(const GenClass &k) {
            return k.holder.holder + "<" + qualified_of(k) + ">";
        }

        // The statements of a factory lambda: create through the policy's
        // factory, adopt that reference into a holder, return the holder. The
        // holder takes a reference of its own when built from the raw pointer,
        // so the factory's is dropped right after — net: one reference, owned
        // by the returned holder.
        inline std::string holder_create_stmts(const GenClass &k, const std::string &indent) {
            const std::string kq = qualified_of(k);
            return indent + kq + " *raw = " + kq + "::" + k.holder.factory + "();\n" + indent +
                   holder_spelling(k) + " held(raw);\n" + indent + "raw->" + k.holder.release +
                   ";\n" + indent + "return held;\n";
        }

        // One bound class per distinct holder TEMPLATE — what a backend needs
        // to emit the per-template glue (pybind's holder declaration, embind's
        // smart_ptr_trait, the header) exactly once.
        inline std::vector<const GenClass *> distinct_holders(const GenContext &c) {
            std::vector<const GenClass *> out;
            for (const auto &k : c.classes) {
                if (!has_holder(k)) {
                    continue;
                }
                bool seen = false;
                for (const GenClass *o : out) {
                    seen = seen || o->holder.holder == k.holder.holder;
                }
                if (!seen) {
                    out.push_back(&k);
                }
            }
            return out;
        }

        // Number of bound ancestors of `k` (0 for a root) — sorting the held
        // classes deepest-first lets a downcast chain test the most-derived
        // candidate before its bases.
        inline std::size_t bound_depth(const GenClass &k, const GenContext &c,
                                       std::size_t guard = 0) {
            std::size_t best = 0;
            if (guard > 64) {
                return best;
            }
            for (const auto &b : k.bases) {
                for (const auto &g : c.classes) {
                    if (qualified_of(g) == b) {
                        best = std::max(best, 1 + bound_depth(g, c, guard + 1));
                    }
                }
            }
            return best;
        }

        // Join with a separator — the adapters build their declaration and
        // argument lists as vectors now that an out-parameter contributes to one
        // but not the other.
        inline std::string join(const std::vector<std::string> &parts, const char *sep) {
            std::string s;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                s += (i ? sep : "") + parts[i];
            }
            return s;
        }

        // --- Out-parameters ------------------------------------------------------
        // A mutable reference to a NON-class type is C++'s way of returning a
        // second value: `bool get_doubles(const string&, vector<double>& out,
        // index_t& dim)`. No host language has that shape, and every backend
        // used to skip such a member outright — its converted argument is a
        // temporary, which cannot bind to a non-const reference. The adapter
        // that already exists for foreign containers is exactly the place to
        // fix it: declare a LOCAL, pass that, and hand the value back with the
        // return value afterwards, as a tuple (multiple returns in Lua, a tuple
        // in Python, an array in JS).
        //
        // A mutable reference to a bound CLASS is deliberately not one of
        // these: it is already bound by reference — the object crosses as a
        // handle and the callee writes through it, which is the more faithful
        // reading and needs no adapter.
        inline bool is_out_param(const GenParam &p) {
            if (!p.is_out || !p.is_mutable_ref) {
                return false; // never inferred — see GenParam::is_out
            }
            if (is_adapted(p.type)) {
                return adapt_ok(p.type);
            }
            const std::string &k = p.type.kind;
            return k == "number" || k == "boolean" || k == "string" || k == "enum";
        }

        inline bool has_out_params(const GenMethod &m) {
            for (const auto &p : m.params) {
                if (is_out_param(p)) {
                    return true;
                }
            }
            return false;
        }

        // ---- harvested doc comments -> the IR ---------------------------------
        //
        // rosetta_gen reads the bound headers as TEXT (tools/rosetta_gen/
        // doccomments.cpp) and hands the result over as GenerateOptions::
        // doc_comments. That text was never type-checked, so nothing below trusts
        // it: every entry has to be matched to a reflected signature first, and
        // whatever cannot be matched confidently is dropped rather than guessed.
        //
        // The rule throughout is FILL, NEVER OVERWRITE. An annotation the author
        // wrote for rosetta — inline or through the JSON side-car — is a
        // deliberate statement about the binding; a comment in the header is the
        // library's own prose. Where both exist the annotation wins, so harvested
        // text only ever lands in a field that is still empty.

        // Is `name` the positional fallback params_of assigns to an unnamed
        // parameter at this index? Only such a name may be replaced by a
        // harvested one — a name reflection actually read always wins.
        inline bool is_positional_name(const std::string &name, std::size_t index) {
            return name == "arg" + std::to_string(index);
        }

        // Do a harvested entry's parameter names agree with the reflected ones?
        // Positions where either side has no name of its own abstain rather than
        // disagree: an unnamed parameter is information neither side has.
        inline bool doc_params_match(const DocEntry &e, const std::vector<GenParam> &params) {
            if (e.params.size() != params.size()) {
                return false;
            }
            for (std::size_t i = 0; i < params.size(); ++i) {
                if (e.params[i].name.empty() || is_positional_name(params[i].name, i)) {
                    continue;
                }
                if (e.params[i].name != params[i].name) {
                    return false;
                }
            }
            return true;
        }

        // Pick the harvested entry describing this signature, out of everything
        // recorded under the name. Returns nullptr when the choice is not clear.
        //
        // Overloads are the whole difficulty: "Grid::at" may hold two entries and
        // attaching the wrong one puts a real, plausible, WRONG sentence on a
        // binding — worse than leaving it undocumented. So the arity has to
        // match, the names have to agree, and if two entries still both fit,
        // neither is chosen.
        inline const DocEntry *pick_doc_entry(const std::vector<DocEntry> &entries,
                                              const std::vector<GenParam> &params,
                                              bool                         want_function) {
            const DocEntry *found = nullptr;
            for (const DocEntry &e : entries) {
                if (e.is_function != want_function) {
                    continue;
                }
                if (want_function && !doc_params_match(e, params)) {
                    continue;
                }
                if (found != nullptr) {
                    return nullptr; // ambiguous — say nothing
                }
                found = &e;
            }
            return found;
        }

        // The harvested entries recorded under any of `keys`, most qualified
        // first. Mirrors how "out_params" and "final" accept either spelling.
        inline const std::vector<DocEntry> *
        find_docs(const std::map<std::string, std::vector<DocEntry>> &docs,
                  const std::vector<std::string>                     &keys) {
            for (const std::string &k : keys) {
                if (k.empty()) {
                    continue;
                }
                const auto it = docs.find(k);
                if (it != docs.end() && !it->second.empty()) {
                    return &it->second;
                }
            }
            return nullptr;
        }

        // Move one entry's text onto a reflected signature.
        inline void fill_from_doc(const DocEntry &e, std::string &doc, std::string &returns,
                                  std::vector<GenParam> &params) {
            if (doc.empty()) {
                doc = e.doc;
            }
            if (returns.empty()) {
                returns = e.returns;
            }
            if (e.params.size() != params.size()) {
                return; // a field, or a signature that did not match after all
            }
            for (std::size_t i = 0; i < params.size(); ++i) {
                if (params[i].doc.empty()) {
                    params[i].doc = e.params[i].doc;
                }
                // A name the header spells is better than "argN" — this is what
                // gives the overload-selection path (a function TYPE, with no
                // declaration behind it) real parameter names.
                if (!e.params[i].name.empty() && is_positional_name(params[i].name, i)) {
                    params[i].name = e.params[i].name;
                }
                // The default's SPELLING is only taken where reflection
                // independently confirmed there is a default to spell. The two
                // readings are of the same declaration, so a disagreement means
                // the text was misread — and this one ends up in generated C++,
                // where a wrong answer does not compile.
                if (params[i].has_default && params[i].default_text.empty()) {
                    params[i].default_text = e.params[i].default_text;
                }
            }
        }

        // Append the "Owner::member" keys of the class that DECLARES an
        // inherited member (qualified, then bare), after the bound class's own.
        // The walk flattens bases into every derived class, but the harvest
        // records a member once, under the class whose header declares it — so
        // without these a derived class's copy of a base method lost both its
        // doc comment and its default arguments. Most-derived keys stay first:
        // a redeclaration in the derived class is the one that binds, and its
        // own comment is the one that describes it.
        inline void append_declaring_keys(std::vector<std::string> &keys,
                                          const std::string        &declaring,
                                          const std::string        &member) {
            if (declaring.empty()) {
                return;
            }
            keys.push_back(declaring + "::" + member);
            const auto pos = declaring.rfind("::");
            if (pos != std::string::npos) {
                keys.push_back(declaring.substr(pos + 2) + "::" + member);
            }
        }

        // Apply the whole harvest. Called by generate() after the walk and after
        // extensions are attached, so every method that will exist is present.
        inline void apply_doc_comments(std::vector<GenClass>                              &classes,
                                       std::vector<GenFunction>                           &functions,
                                       const std::map<std::string, std::vector<DocEntry>> &docs) {
            if (docs.empty()) {
                return;
            }
            for (GenClass &k : classes) {
                const std::string kq = qualified_of(k);
                // The class's own comment.
                if (k.brief.empty()) {
                    if (const std::vector<DocEntry> *e = find_docs(docs, {kq, k.name})) {
                        if (const DocEntry *pick = pick_doc_entry(*e, {}, /*want_function=*/false)) {
                            k.brief = pick->doc;
                        }
                    }
                }
                for (GenField &f : k.fields) {
                    if (!f.doc.empty()) {
                        continue;
                    }
                    std::vector<std::string> fkeys{kq + "::" + f.name, k.name + "::" + f.name};
                    append_declaring_keys(fkeys, f.declaring_class, f.name);
                    const std::vector<DocEntry> *e = find_docs(docs, fkeys);
                    if (e == nullptr) {
                        continue;
                    }
                    if (const DocEntry *pick = pick_doc_entry(*e, {}, /*want_function=*/false)) {
                        f.doc = pick->doc;
                    }
                }
                for (GenMethod &m : k.methods) {
                    // An extension method is a free function wearing a method's
                    // name, so it is documented where it is DECLARED.
                    std::vector<std::string> keys;
                    if (m.is_extension && !m.ext_qualified.empty()) {
                        keys.push_back(m.ext_qualified);
                        const auto pos = m.ext_qualified.rfind("::");
                        keys.push_back(pos == std::string::npos ? m.ext_qualified
                                                                : m.ext_qualified.substr(pos + 2));
                    } else {
                        keys.push_back(kq + "::" + m.name);
                        keys.push_back(k.name + "::" + m.name);
                        append_declaring_keys(keys, m.declaring_class, m.name);
                    }
                    const std::vector<DocEntry> *e = find_docs(docs, keys);
                    if (e == nullptr) {
                        continue;
                    }
                    if (const DocEntry *pick =
                            pick_doc_entry(*e, m.params, /*want_function=*/true)) {
                        fill_from_doc(*pick, m.doc, m.returns, m.params);
                    }
                }
            }
            for (GenFunction &f : functions) {
                std::vector<std::string> keys{f.qualified};
                const auto               pos = f.qualified.rfind("::");
                if (pos != std::string::npos) {
                    keys.push_back(f.qualified.substr(pos + 2));
                }
                const std::vector<DocEntry> *e = find_docs(docs, keys);
                if (e == nullptr) {
                    continue;
                }
                if (const DocEntry *pick = pick_doc_entry(*e, f.params, /*want_function=*/true)) {
                    fill_from_doc(*pick, f.doc, f.returns, f.params);
                }
            }
        }

        // The C++ type of the local the adapter declares for an out-parameter:
        // the callee's own type, since it is what the reference binds to. For a
        // foreign container that is the container (GEO::vector<double>), not the
        // boundary vector.
        inline std::string out_local_cpp(const GenType &t) {
            if (t.is_sequence) {
                return t.seq_cpp;
            }
            if (t.is_matrix) {
                return t.mat_cpp;
            }
            if (t.is_path) {
                return "std::filesystem::path";
            }
            if (t.kind == "string") {
                return "std::string";
            }
            if (t.kind == "boolean") {
                return "bool";
            }
            if (t.kind == "object" || t.kind == "enum") {
                return t.object_qualified.empty() ? t.object : t.object_qualified;
            }
            return t.spelling.empty() ? "double" : t.spelling;
        }

        // What that local looks like once it crosses.
        inline std::string out_boundary_cpp(const GenType &t) {
            return is_adapted(t) ? adapt_boundary_cpp(t) : out_local_cpp(t);
        }
        inline std::string out_expr(const GenType &t, const std::string &local) {
            return is_adapted(t) ? adapt_from_expr(t, local) : local;
        }

        // One out-parameter, resolved: the local the call receives and the
        // expression that yields its boundary value afterwards.
        struct OutParam {
            std::string local;
            std::string expr;
        };

        // The adapter's tail once the call is built: run it, then return the
        // out values — alone when the function returns void, and after the
        // return value when it does not. `make_tuple` is the shape pybind11,
        // nanobind and sol2 all already marshal (a Python tuple, and Lua's
        // multiple returns); `val_array` is for embind, which marshals no tuple
        // and gets an emscripten::val array instead.
        enum class OutStyle { tuple, val_array };

        inline std::string out_return_stmts(const GenMethod &m, const std::vector<OutParam> &outs,
                                            const std::string &call, const std::string &ind,
                                            OutStyle style = OutStyle::tuple) {
            std::vector<std::string> vals;
            std::string              s;
            if (m.ret.kind == "void") {
                s += ind + call + ";\n";
            } else {
                s += ind + "auto &&r = " + call + ";\n";
                vals.push_back(is_adapted(m.ret) ? adapt_from_expr(m.ret, "r") : std::string("r"));
            }
            for (const OutParam &o : outs) {
                vals.push_back(o.expr);
            }
            if (style == OutStyle::val_array) {
                s += ind + "emscripten::val out = emscripten::val::array();\n";
                for (std::size_t i = 0; i < vals.size(); ++i) {
                    s += ind + "out.set(" + std::to_string(i) + ", rosetta_wx::to_val(" + vals[i] +
                         "));\n";
                }
                return s + ind + "return out;\n";
            }
            s += ind + "return std::make_tuple(";
            for (std::size_t i = 0; i < vals.size(); ++i) {
                s += (i ? ", " : "") + vals[i];
            }
            return s + ");\n";
        }

        // Does this signature touch an adapted container at all / only

        // marshalable ones? (touches && !adaptable ⇒ leave the method to the
        // backend's ordinary gates — for most that means skipping it.)
        inline bool seq_touches(const GenMethod &m) {
            if (is_adapted(m.ret)) {
                return true;
            }
            for (const auto &p : m.params) {
                // An out-parameter needs the same adapter (a local to pass, and
                // its value folded into the return), so it takes the same road.
                if (is_adapted(p.type) || is_out_param(p)) {
                    return true;
                }
            }
            return false;
        }
        inline bool seq_adaptable(const GenMethod &m) {
            if (!seq_touches(m)) {
                return false;
            }
            if (is_adapted(m.ret) && !adapt_ok(m.ret)) {
                return false;
            }
            for (const auto &p : m.params) {
                if (is_adapted(p.type) && !adapt_ok(p.type)) {
                    return false;
                }
            }
            return true;
        }

        // --- Foreign-library interop (rosetta/interop.h) ------------------------
        // The interops actually REACHED by the bound API, gathered from the
        // finished IR rather than from the traits directly. Two reasons: the
        // traits can only be queried from a template (see interop_detail),
        // and a caster header nothing in the signature needs is compile time
        // spent for nothing — an opt-in whose types never surface emits no
        // include at all.
        inline void collect_interop_type(const GenType &t, std::vector<std::string> &out) {
            if (!t.interop.empty() &&
                std::find(out.begin(), out.end(), t.interop) == out.end()) {
                out.push_back(t.interop);
            }
            for (const auto &e : t.element) {
                collect_interop_type(e, out);
            }
            for (const auto &cb : t.callback_sig) {
                collect_interop_type(cb, out);
            }
        }

        inline std::vector<std::string> collect_interop(const std::vector<GenClass>    &classes,
                                                        const std::vector<GenFunction> &functions) {
            std::vector<std::string> out;
            const auto               params = [&](const std::vector<GenParam> &ps) {
                for (const auto &p : ps) {
                    collect_interop_type(p.type, out);
                }
            };
            for (const auto &k : classes) {
                for (const auto &f : k.fields) {
                    collect_interop_type(f.type, out);
                }
                for (const auto &m : k.methods) {
                    collect_interop_type(m.ret, out);
                    params(m.params);
                }
                for (const auto &ct : k.ctors) {
                    params(ct);
                }
            }
            for (const auto &f : functions) {
                collect_interop_type(f.ret, out);
                params(f.params);
            }
            return out;
        }

        // --- Dual-marked types: the caster wins --------------------------------
        // A type can be BOTH a registered sequence and owned by an interop
        // library: Eigen::VectorXd listed under "sequences" while
        // "interop": ["eigen"] is on — the escape hatch that gets node / wasm /
        // lua a flat array out of a signature the Python family would rather
        // marshal as numpy. Where the framework HAS the caster, the caster wins:
        // a numpy view beats a copied list, in both directions.
        //
        // Rather than have every gate in those backends ask the question, the
        // backend drops the sequence marks from its OWN copy of the context,
        // once, at the top of its source funnel — after which the type reads
        // exactly like a plain interop-marked one and no other line changes.
        inline void interop_wins_type(GenType &t, bool (*has_caster)(const std::string &)) {
            if (is_adapted(t) && !t.interop.empty() && has_caster(t.interop)) {
                t.is_sequence = false;
                t.is_matrix   = false;
                t.seq_cpp.clear();
                t.mat_cpp.clear();
                t.element.clear(); // the container's element; a caster type carries none
            }
            for (auto &e : t.element) {
                interop_wins_type(e, has_caster);
            }
            for (auto &cb : t.callback_sig) {
                interop_wins_type(cb, has_caster);
            }
        }

        inline GenContext interop_wins(GenContext c, bool (*has_caster)(const std::string &)) {
            const auto params = [&](std::vector<GenParam> &ps) {
                for (auto &p : ps) {
                    interop_wins_type(p.type, has_caster);
                }
            };
            for (auto &k : c.classes) {
                for (auto &f : k.fields) {
                    interop_wins_type(f.type, has_caster);
                }
                for (auto &m : k.methods) {
                    interop_wins_type(m.ret, has_caster);
                    params(m.params);
                }
                for (auto &ct : k.ctors) {
                    params(ct);
                }
            }
            for (auto &f : c.functions) {
                interop_wins_type(f.ret, has_caster);
                params(f.params);
            }
            return c;
        }

        // Build a GenContext from a type pack (no files, no targets) — the same
        // class/enum split generate() does, for the render-to-string helpers.
        template <typename... Ts> inline GenContext make_context(std::string lib) {
            GenContext c;
            c.lib = std::move(lib);
            (
                [&] {
                    if constexpr (std::is_enum_v<Ts>) {
                        c.enums.push_back(describe_enum<Ts>());
                    } else {
                        c.classes.push_back(describe<Ts>());
                    }
                }(),
                ...);
            c.interop = collect_interop(c.classes, c.functions);
            return c;
        }

    } // namespace gen_detail

} // namespace rosetta

// -------- built-in backends (one file each) --------
// Each defines its templates + a rosetta::backend::* implementation of the
// Backend interface, using the shared render helpers above. New backends
// register the same way (see docs/EXTENDING_BACKEND.md) without touching
// generate().
//
// Why backend:: and not gen_detail:: — the implementations are what the
// directory, the file and the namespace all name once (backends/python.h ->
// backend::Python), where gen_detail::PythonBackend said "backend" twice and
// "detail" about something that is not. gen_detail keeps what it is actually
// the detail namespace OF: the consteval walk helpers and the cross-backend
// render/marshal ones, which every backend file pulls in with a
// `using namespace gen_detail;` so no body had to change when they split.
// The order of the binding backends is a real dependency, not alphabetical
// taste: backends/python.h defines qualify_std() and the pybind11 trampoline
// helpers that csharp / java / nanobind / node reuse, and backends/csharp.h
// defines csx_double_lit() that backends/java.h reuses. The documentation and
// GUI backends below depend on none of them.
#include <rosetta/backends/python.h>
#include <rosetta/backends/inline/signals.hxx>
#include <rosetta/backends/python_wasm.h>
#include <rosetta/backends/csharp.h>
#include <rosetta/backends/dynamic.h>
#include <rosetta/backends/java.h>
#include <rosetta/backends/julia.h>
#include <rosetta/backends/lua.h>
#include <rosetta/backends/nanobind.h>
#include <rosetta/backends/node.h>
#include <rosetta/backends/wasm.h>
#include <rosetta/backends/qt.h>
#include <rosetta/backends/imgui.h>
#include <rosetta/backends/qml.h>
#include <rosetta/backends/html.h>
#include <rosetta/backends/json.h>
#include <rosetta/backends/markdown.h>
#include <rosetta/backends/mcp.h>
#include <rosetta/backends/agents.h>
#include <rosetta/backends/openapi.h>
#include <rosetta/backends/paraview.h>
#include <rosetta/backends/rest.h>
#include <rosetta/backends/typescript.h>

namespace rosetta {

    // -------- backend registry --------

    inline std::map<std::string, std::shared_ptr<Backend>> &backend_registry() {
        static std::map<std::string, std::shared_ptr<Backend>> reg = [] {
            std::map<std::string, std::shared_ptr<Backend>> m;
            m["python"]         = std::make_shared<backend::Python>();
            m["python-wasm"]    = std::make_shared<backend::PythonWasm>();
            m["nanobind"]       = std::make_shared<backend::Nanobind>();
            m["node"]           = std::make_shared<backend::Node>();
            m["wasm"]           = std::make_shared<backend::Wasm>();
            m["julia"]          = std::make_shared<backend::Julia>();
            m["csharp"]         = std::make_shared<backend::CSharp>();
            m["java"]           = std::make_shared<backend::Java>();
            m["lua"]            = std::make_shared<backend::Lua>();
            m["qt"]             = std::make_shared<backend::Qt>();
            m["imgui"]          = std::make_shared<backend::ImGui>();
            m["qml"]            = std::make_shared<backend::Qml>();
            m["rest"]           = std::make_shared<backend::Rest>();
            m["typescript"]     = std::make_shared<backend::TypeScript>();
            m["markdown"]       = std::make_shared<backend::Markdown>();
            m["html"]           = std::make_shared<backend::Html>();
            m["json"]           = std::make_shared<backend::Json>();
            m["openapi"]        = std::make_shared<backend::OpenApi>();
            m["paraview"]       = std::make_shared<backend::ParaView>();
            m["dynamic"]        = std::make_shared<backend::Dynamic>();
            m["mcp"]            = std::make_shared<backend::Mcp>();
            m["agents"]         = std::make_shared<backend::Agents>();

            // DEPRECATED spellings. The first seven languages used to ship TWO
            // backends — a reflection-driven "thin" one whose generated code
            // called back into rosetta's visitors at the target's compile time,
            // and an "-expanded" one that wrote every call out so the bindings
            // build with a stock compiler. Only the expanded half survives, so
            // the suffix no longer distinguishes anything and the short name IS
            // the expanded backend. The last four never had a thin twin at all —
            // they were born reflection-free and only wore the suffix because
            // their siblings did. Either way the suffix names nothing. The old
            // keys stay as aliases — sharing the instance, not a second copy —
            // so manifests written against them keep generating, and resolve to
            // what they already resolved to.
            for (const char *lang : {"python", "nanobind", "node", "wasm", "julia", "csharp",
                                     "java", "lua", "qt", "qml", "imgui"}) {
                m[std::string(lang) + "-expanded"] = m[lang];
            }
            return m;
        }();
        return reg;
    }

    inline void register_backend(std::string lang, std::shared_ptr<Backend> backend) {
        backend_registry()[std::move(lang)] = std::move(backend);
    }

    // Erase one free function (named by its reflection F) to plain data. Called
    // from the generated driver, which splices `^^name` for each manifest-listed
    // function. `qualified` is the C++ spelling backends emit for `&fn`; `doc`
    // comes from the manifest (free functions carry no in-source annotation, so
    // user headers stay untouched). `expose` (manifest "expose") replaces the
    // reflected identifier as the binding name — the C++ spelling stays
    // `qualified`, so only what scripts see changes.
    namespace gen_detail {
        // Return type of free function F. GCC 16.2 cannot give the type of a
        // function whose FIRST declaration is a friend (rosetta::script::
        // classes): return_type_of / type_of throw "reflection does not have a
        // type", while decltype of the splice is right. clang-p2996 keeps the
        // direct query.
        template <class> struct fn_return;
        template <class R, class... A> struct fn_return<R(A...)> { using type = R; };
        template <class R, class... A> struct fn_return<R(A...) noexcept> { using type = R; };
        template <std::meta::info F> consteval std::meta::info free_function_return() {
#if ROSETTA_REFLECTION_GCC
            return ^^typename fn_return<decltype([:F:])>::type;
#else
            return std::meta::return_type_of(F);
#endif
        }
    } // namespace gen_detail

    template <std::meta::info F>
    inline GenFunction make_function(const char *qualified, const char *header, const char *doc,
                                     const char *expose) {
        GenFunction gf;
        gf.name      = (expose && *expose) ? std::string(expose)
                                           : std::string(rosetta::static_string(
                                                 std::meta::identifier_of(F)));
        gf.qualified = qualified;
        gf.header    = header;
        gf.ret       = gen_detail::type_descriptor<
            std::remove_cvref_t<typename[:gen_detail::free_function_return<F>():]>>();
        gf.ret_is_ref =
            std::is_lvalue_reference_v<typename[:gen_detail::free_function_return<F>():]>;
        gf.params = gen_detail::params_of<F>();
        gf.doc    = doc;
        return gf;
    }

    // Erase ONE overload of an overloaded free function, selected by the manifest
    // through its signature. No reflection of the function is involved — there
    // could not be one — so the exposed name comes from `expose` or from the tail
    // of `qualified`, and the shape from decomposing the function type `Sig`.
    template <typename Sig>
    inline GenFunction make_function_sig(const char *qualified, const char *header,
                                         const char *doc, const char *expose,
                                         const char *sig_cpp) {
        GenFunction gf;
        gf.qualified = qualified;
        if (expose && *expose) {
            gf.name = expose;
        } else {
            const std::string q   = gf.qualified;
            const auto        pos = q.rfind("::");
            gf.name               = pos == std::string::npos ? q : q.substr(pos + 2);
        }
        gf.header  = header;
        gf.ret     = gen_detail::fn_sig_of<Sig>::ret();
        gf.ret_is_ref = gen_detail::fn_sig_of<Sig>::ret_is_ref;
        gf.params  = gen_detail::fn_sig_of<Sig>::params();
        gf.doc     = doc;
        gf.sig_cpp = sig_cpp;
        return gf;
    }

    template <typename... Ts>
    inline void describe_into(std::vector<GenClass> &classes, std::vector<GenEnum> &enums) {
        // Erase the type pack into plain data; backends do no reflection.
        // Enum pack elements go to `enums`, everything else to `classes`.
        (
            [&] {
                if constexpr (std::is_enum_v<Ts>)
                    enums.push_back(gen_detail::describe_enum<Ts>());
                else {
                    classes.push_back(gen_detail::describe<Ts>());
                }
            }(),
            ...);
    }

    template <typename... Ts> inline void generate(const GenerateOptions &opt) {
        std::vector<GenClass> classes;
        std::vector<GenEnum>  enums;
        describe_into<Ts...>(classes, enums);
        generate_described(std::move(classes), std::move(enums), opt);
    }

    inline void generate_described(std::vector<GenClass> classes, std::vector<GenEnum> enums,
                                   const GenerateOptions &opt) {

        // A class none of whose DIRECT bases is bound inherits from its nearest
        // BOUND ancestor instead (GenClass::ancestors): VTK's typed arrays derive
        // from an unbound template chain, and without this vtkFloatArray would
        // bind as a root class — not accepted where a vtkDataArray is expected,
        // and without vtkDataArray's extension methods. Done here, once, so
        // every backend's "bound bases" logic just sees it.
        {
            std::vector<std::string> bound;
            for (const auto &k : classes) {
                bound.push_back(qualified_of(k));
            }
            const auto is_bound = [&](const std::string &q) {
                return std::find(bound.begin(), bound.end(), q) != bound.end();
            };
            for (auto &k : classes) {
                if (std::any_of(k.bases.begin(), k.bases.end(), is_bound)) {
                    continue;
                }
                for (const auto &a : k.ancestors) {
                    if (is_bound(a)) {
                        k.bases = {a};
                        break;
                    }
                }
            }
        }

        // Mark the manifest's "final" classes: no trampoline even with public
        // virtuals (see GenClass::is_final). Matched like extensions —
        // qualified or unqualified spelling.
        // The free functions are marked up below (out_params), so the IR the
        // backends see is a local copy rather than the caller's options.
        std::vector<GenFunction> functions = opt.functions;

        // Manifest "out_params": mark the parameters the manifest says are
        // outputs. Matched by "Class::method" against the qualified or
        // unqualified class spelling, and by "ns::fn" against a free function's
        // qualified or exposed name. A key that matches nothing is reported —
        // the same treatment "final" gets, and for the same reason: a silently
        // ignored key looks exactly like a feature that does not work.
        for (const auto &[key, indices] : opt.out_params) {
            bool             found = false;
            const auto       dot   = key.rfind("::");
            const std::string owner = dot == std::string::npos ? std::string() : key.substr(0, dot);
            const std::string mname = dot == std::string::npos ? key : key.substr(dot + 2);
            auto mark = [&](std::vector<GenParam> &params) {
                for (std::size_t i : indices) {
                    if (i < params.size()) {
                        params[i].is_out = true;
                    } else {
                        std::fprintf(stderr,
                                     "rosetta::generate: \"out_params\" for '%s' names "
                                     "parameter %zu, which it does not have — ignored\n",
                                     key.c_str(), i);
                    }
                }
                found = true;
            };
            for (auto &k : classes) {
                const std::string kq =
                    k.name_space.empty() ? k.name : k.name_space + "::" + k.name;
                if (owner != kq && owner != k.name) {
                    continue;
                }
                for (auto &m : k.methods) {
                    if (m.name == mname) {
                        mark(m.params);
                    }
                }
            }
            for (auto &f : functions) {
                if (f.qualified == key || f.name == mname) {
                    mark(f.params);
                }
            }
            if (!found) {
                std::fprintf(stderr,
                             "rosetta::generate: \"out_params\" names '%s', which is not a "
                             "bound method or function — ignored\n",
                             key.c_str());
            }
        }

        for (const std::string &fc : opt.final_classes) {
            bool found = false;
            for (auto &k : classes) {
                const std::string qualified =
                    k.name_space.empty() ? k.name : k.name_space + "::" + k.name;
                if (fc == qualified || fc == k.name) {
                    k.is_final = true;
                    found      = true;
                    break;
                }
            }
            if (!found) {
                std::fprintf(stderr,
                             "rosetta::generate: \"final\" names unbound class '%s' — "
                             "ignored\n",
                             fc.c_str());
            }
        }

        // Attach the extension methods (manifest class "extensions") to their
        // classes: a free function whose first parameter is `Cls&` becomes an
        // instance method of Cls in the IR, with the receiver dropped from the
        // parameter list. Backends emit it as a method backed by the free
        // function (ext_qualified) instead of a member pointer.
        for (const GenExtension &ext : opt.extensions) {
            GenClass *target = nullptr;
            for (auto &k : classes) {
                const std::string qualified =
                    k.name_space.empty() ? k.name : k.name_space + "::" + k.name;
                if (ext.cls == qualified || ext.cls == k.name) {
                    target = &k;
                    break;
                }
            }
            if (target == nullptr) {
                std::fprintf(stderr,
                             "rosetta::generate: extension '%s' names unbound class '%s' — "
                             "skipped\n",
                             ext.fn.qualified.c_str(), ext.cls.c_str());
                continue;
            }
            const bool self_ok = !ext.fn.params.empty() &&
                                 ext.fn.params.front().type.kind == "object" &&
                                 ext.fn.params.front().type.object == target->name &&
                                 ext.fn.params.front().is_ref;
            if (!self_ok) {
                std::fprintf(stderr,
                             "rosetta::generate: extension '%s' must take '%s&' as its first "
                             "parameter — skipped\n",
                             ext.fn.qualified.c_str(), ext.cls.c_str());
                continue;
            }
            GenMethod m;
            m.name          = ext.fn.name;
            m.doc           = ext.fn.doc;
            m.ret           = ext.fn.ret;
            // Carried over for a unique_ptr return only, which is gated on it.
            // Every other extension keeps the ret_is_ref it always had (false):
            // the python family reads the flag to pick a return policy, so a
            // wider change would alter what existing fluent extensions return.
            m.ret_is_ref    = ext.fn.ret.is_unique_ptr && ext.fn.ret_is_ref;
            m.params        = {ext.fn.params.begin() + 1, ext.fn.params.end()};
            m.is_extension  = true;
            m.ext_qualified = ext.fn.qualified;
            m.ext_header    = ext.fn.header;
            target->methods.push_back(std::move(m));
            // An extension can land on a member's name, which makes it part of
            // that overload set as far as the target language is concerned — so
            // the ordinals have to be recomputed now rather than left at what
            // describe<T>() saw.
            gen_detail::number_overloads(target->methods);
            // Refresh the class doc fragment so extension methods show up in
            // the markdown/html output like any other method.
            target->doc = gen_detail::class_markdown(*target);
        }

        // Doc comments harvested from the headers (manifest "doc_comments").
        // Applied HERE — after extensions have joined the method lists — so an
        // extension method is documented from its own declaration like anything
        // else, and before the markdown fragments are refreshed below so the
        // rendered docs carry the harvested text.
        gen_detail::apply_doc_comments(classes, functions, opt.doc_comments);
        for (GenClass &k : classes) {
            k.doc = gen_detail::class_markdown(k);
        }

        // Headers the bound library's own build system would have generated
        // (manifest "generated_headers"): write them into <out_dir>/include and
        // put that directory FIRST on the include path, ahead of the library's
        // source tree — a stale copy of the same header sitting in the sources
        // must not win the lookup. Written before any backend runs, since every
        // one of them compiles against it.
        std::vector<std::filesystem::path> include_dirs;
        if (!opt.generated_headers.empty()) {
            const std::filesystem::path dir = opt.out_dir / "include";
            for (const GeneratedHeader &h : opt.generated_headers) {
                const std::filesystem::path file = dir / h.path;
                std::error_code             ec;
                std::filesystem::create_directories(file.parent_path(), ec);
                std::ofstream out(file);
                if (!out) {
                    std::fprintf(stderr,
                                 "rosetta::generate: cannot write generated header '%s'\n",
                                 file.string().c_str());
                    continue;
                }
                out << h.content;
            }
            include_dirs.push_back(std::filesystem::absolute(dir));
        }
        include_dirs.insert(include_dirs.end(), opt.user_include.begin(), opt.user_include.end());

        // Join the (possibly several) user include dirs into one string that
        // drops straight into each backend's target_include_directories(... PRIVATE)
        // list: subsequent paths align under the first via the template's indent.
        std::string user_include;
        for (std::size_t i = 0; i < include_dirs.size(); ++i) {
            if (i) {
                user_include += "\n    ";
            }
            user_include += include_dirs[i].string();
        }

        // User .cpp sources as plain strings for the GenContext (backends compile
        // them into their binding target — see user_lib_block / {{USER_SOURCES}}).
        std::vector<std::string> user_sources;
        for (const auto &src : opt.user_sources) {
            user_sources.push_back(src.string());
        }

        // External user libraries. `user_libs` is the general form; the older
        // single-library shorthand (user_lib_name / _dir / _link) folds into one
        // entry when it is the only thing set, so hand-written drivers predating
        // the list keep working.
        std::vector<UserLib> user_libs = opt.user_libs;
        if (user_libs.empty() && !opt.user_lib_name.empty()) {
            user_libs.push_back({opt.user_lib_name, opt.user_lib_dir, opt.user_lib_link});
        }

        // "agents" describes the other targets (what each one skipped, how to
        // load it), so it runs after all of them — see the second pass below.
        auto emit_target = [&](const TargetSpec &t) {
            auto &reg = backend_registry();
            auto  it  = reg.find(t.lang);
            if (it == reg.end() || !it->second) {
                std::fprintf(stderr,
                             "rosetta::generate: no backend registered for target '%s' — skipped\n",
                             t.lang.c_str());
                return;
            }
            // Per-target overrides (TargetSpec::user_include / user_libs): this
            // target's include dirs go FIRST so its copy of a per-platform
            // header wins, and its library list replaces the shared one.
            std::string target_include = user_include;
            if (!t.user_include.empty()) {
                std::string own;
                for (const auto &d : t.user_include) {
                    own += (own.empty() ? "" : "\n    ") + d.string();
                }
                target_include = own + (user_include.empty() ? "" : "\n    " + user_include);
            }
            const std::vector<UserLib> &target_libs =
                t.user_libs.empty() ? user_libs : t.user_libs;
            it->second->emit(GenContext{opt.out_dir, t.name, classes, enums, functions,
                                        target_include, opt.rosetta_include.string(),
                                        opt.cpp26_root, opt.cpp26_cxx, opt.cpp26_cc,
                                        opt.cpp26_lib, opt.qt_dir, target_libs, user_sources,
                                        opt.compile_definitions, t.link_options,
                                        opt.build_type, opt.optimization,
                                        opt.cxx_standard, opt.version,
                                        gen_detail::collect_interop(classes, functions),
                                        t.artifact_dir, t.python, t.requires_python,
                                        t.napi_version, t.node_engine,
                                        opt.init_headers, opt.init_statements,
                                        t.wheel_files, t.wheel_dependencies,
                                        t.wheel_scripts, t.compile_options, t.exceptions,
                                        opt.binding_shards, &opt.targets, opt.manifest});
        };
        for (const TargetSpec &t : opt.targets) {
            if (t.lang != "agents") {
                emit_target(t);
            }
        }

        // The coverage report, once every target has emitted and had its say.
        // Written unconditionally: the value of the file is that it is always
        // there to diff, and an empty skip list is itself the useful answer.
        // A failure to write is a warning — nothing about the generated bindings
        // depends on this file, and losing the report must not fail a build.
        {
            const std::filesystem::path path = opt.out_dir / "coverage.json";
            std::error_code             ec;
            std::filesystem::create_directories(opt.out_dir, ec);
            std::ofstream out(path);
            if (out) {
                out << coverage::to_json(classes);
            } else {
                std::fprintf(stderr, "rosetta::generate: could not write %s — skipped\n",
                             path.string().c_str());
            }
        }

        // The public-API snapshot, for `rosetta_gen --api-diff` between two
        // releases. Same policy as the coverage report: always written, and a
        // failure to write it is a warning, never an error.
        {
            const std::filesystem::path path = opt.out_dir / "api.json";
            std::ofstream               out(path);
            if (out) {
                out << api::to_json(classes, enums, functions, opt.version);
            } else {
                std::fprintf(stderr, "rosetta::generate: could not write %s — skipped\n",
                             path.string().c_str());
            }
        }

        // Second pass: the agent context, now that every other target has
        // emitted (its README is on disk) and reported its skips.
        for (const TargetSpec &t : opt.targets) {
            if (t.lang == "agents") {
                emit_target(t);
            }
        }
    }

} // namespace rosetta
