// Copyright (c) fmaerten@gmail.com
// License: MIT

// Google Test suite for the "agents" backend (backends/inline/agents.hxx): the
// AGENTS.md / CLAUDE.md / skill / rules / .mcp.json a coding agent reads about
// a bound library.
//
// The IR is built by hand (as generate() would erase it), the coverage log is
// filled with note_skip() as the other backends would, and a backend README is
// put on disk where the python target would have written it — so each test
// states exactly what the backend is fed.
//
// What must hold: the always-loaded files stay a summary and send the reader
// to the reference; docs AND annotations reach the reference; what a target
// could NOT bind reaches both AGENTS.md and that language's rule; the MCP
// server is registered where it will be built; the "agents" target's out_dir
// decides where the files land; and rerunning over a user's own CLAUDE.md /
// .mcp.json never destroys what they wrote.

#include <rosetta/generate.h>

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using nlohmann::json;
using namespace rosetta;

namespace {

    struct Tree {
        fs::path root;

        explicit Tree(const std::string &tag) {
            static int n = 0;
            root = fs::temp_directory_path() / ("rosetta_agents_" + tag + "_" + std::to_string(++n));
            fs::remove_all(root);
            fs::create_directories(root / "bindings" / "python");
            std::ofstream(root / "bindings" / "python" / "README.md")
                << "# `geom` (python)\n\n## Build\n\ncmake ...\n\n## Use\n\n"
                   "```sh\npython3 -c \"import geom\"\n```\n\n# Point\n\n## Fields\n";
        }
        ~Tree() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
    };

    GenParam param(std::string name, std::string type, std::string doc = {}) {
        GenParam p;
        p.name          = std::move(name);
        p.type.spelling = std::move(type);
        p.doc           = std::move(doc);
        return p;
    }

    GenClass point() {
        GenClass k;
        k.name                     = "Point";
        k.qualified                = "geo::Point";
        k.expose                   = "Point";
        k.brief                    = "A point in the plane. Immutable once built.";
        k.is_default_constructible = true;

        auto y         = param("y", "double");
        y.has_default  = true;
        y.default_text = "0";
        k.ctors        = {{param("x", "double", "abscissa"), y}};

        GenField x;
        x.name          = "x";
        x.type.spelling = "double";
        x.is_readonly   = true;
        x.doc           = "abscissa";
        x.annotations   = {std::any(rosetta::unit("m")), std::any(rosetta::since("1.1"))};
        GenField w;
        w.name          = "w";
        w.type.spelling = "std::vector<double, std::allocator<double>>";
        w.range         = {true, 0, 1};
        k.fields        = {x, w};

        GenMethod norm;
        norm.name         = "norm";
        norm.ret.spelling = "double";
        norm.is_const     = true;
        norm.doc          = "Euclidean length.";
        norm.returns      = "the length";
        norm.annotations  = {std::any(rosetta::deprecated("length()"))};
        GenMethod each;
        each.name         = "each";
        each.ret.spelling = "void";
        each.params       = {param("fn", "const std::function<void(double)> &")};
        k.methods         = {norm, each};
        return k;
    }

    // What generate() hands the backend once the others have run.
    struct Fixture {
        std::vector<TargetSpec> targets;
        GenContext              c;

        Fixture(const Tree &t, std::vector<TargetSpec> ts) : targets(std::move(ts)) {
            c.out_dir  = t.root / "bindings";
            c.lib      = "geom";
            c.version  = "1.2";
            c.classes  = {point()};
            c.manifest = (t.root / "manifest.json").string();
            c.targets  = &targets;

            GenEnum e;
            e.name = e.expose = "Kind";
            e.qualified       = "geo::Kind";
            e.values          = {{"Open", 0}, {"Closed", 1}};
            c.enums           = {e};

            GenFunction f;
            f.name         = "dist";
            f.qualified    = "geo::dist";
            f.ret.spelling = "double";
            f.params       = {param("a", "const Point &"), param("b", "const Point &")};
            f.doc          = "Distance between two points.";
            c.functions    = {f};

            coverage::reset();
            coverage::note_skip("julia", c.classes[0], c.classes[0].methods[1],
                                "unmarshalable_signature",
                                "jlcxx has no conversion for a type in this signature");
        }
    };

    std::vector<TargetSpec> standard() {
        return {{.lang = "python", .name = "geom"},
                {.lang = "julia", .name = "Geom"},
                {.lang = "mcp", .name = "geom_mcp"},
                {.lang = "markdown", .name = "geom"},
                {.lang = "agents", .name = "geom"}};
    }

    bool has(const std::string &hay, const std::string &needle) {
        return hay.find(needle) != std::string::npos;
    }

    std::string slurp(const fs::path &p) {
        std::ifstream      in(p);
        std::ostringstream s;
        s << in.rdbuf();
        return s.str();
    }

} // namespace

TEST(Agents, IsARegisteredTarget) {
    EXPECT_TRUE(backend_registry().count("agents"));
}

TEST(Agents, WritesTheClaudeCodeTree) {
    Tree       t("tree");
    Fixture    f(t, standard());
    const auto files = backend::Agents{}.files(f.c);
    for (const char *p : {"AGENTS.md", "CLAUDE.md", ".claude/skills/geom-api/SKILL.md",
                          ".claude/skills/geom-api/reference.md", ".claude/skills/rosetta/SKILL.md",
                          ".claude/rules/geom-python.md",
                          ".claude/rules/geom-julia.md", ".mcp.json"}) {
        EXPECT_TRUE(files.count(p)) << p;
    }
    // No rule for a documentation target or for itself.
    EXPECT_FALSE(files.count(".claude/rules/geom-markdown.md"));
    EXPECT_FALSE(files.count(".claude/rules/geom-agents.md"));
    EXPECT_TRUE(has(files.at("CLAUDE.md"), "@AGENTS.md"));
}

TEST(Agents, AgentsMdIsAGlanceNotTheReference) {
    Tree              t("glance");
    Fixture           f(t, standard());
    const std::string md = backend::Agents{}.files(f.c).at("AGENTS.md");
    EXPECT_TRUE(has(md, "Generated by rosetta::generate (agents)"));
    EXPECT_TRUE(has(md, "**`Point`** (`geo::Point`) — A point in the plane."));
    EXPECT_FALSE(has(md, "Immutable once built")); // first sentence only
    EXPECT_TRUE(has(md, "**`Kind`** — Open, Closed"));
    EXPECT_TRUE(has(md, "1 class, 1 enum, 1 free function."));
    // Default location <out>/agents: bindings and manifest one level up.
    EXPECT_TRUE(has(md, "| julia | `Geom` | `../julia/` |"));
    EXPECT_TRUE(has(md, "rosetta_gen --build ../../manifest.json --only <target>"));
    EXPECT_FALSE(has(md, "| agents |"));
}

TEST(Agents, CoverageGapsReachAgentsMdAndTheRule) {
    Tree       t("gaps");
    Fixture    f(t, standard());
    const auto files = backend::Agents{}.files(f.c);
    EXPECT_TRUE(has(files.at("AGENTS.md"), "**julia** (1): `Point.each` — jlcxx has no conversion"));
    EXPECT_TRUE(has(files.at(".claude/rules/geom-julia.md"), "## Not available in julia"));
    EXPECT_FALSE(has(files.at(".claude/rules/geom-python.md"), "Not available"));
}

TEST(Agents, RuleIsPathScopedAndCarriesTheReadmeUsage) {
    Tree              t("rule");
    Fixture           f(t, standard());
    const std::string rule = backend::Agents{}.files(f.c).at(".claude/rules/geom-python.md");
    EXPECT_EQ(rule.rfind("---\npaths:\n  - \"**/*.py\"", 0), 0u); // frontmatter first
    EXPECT_TRUE(has(rule, "python3 -c \"import geom\""));
    EXPECT_FALSE(has(rule, "cmake ...")); // Build is not a usage section
}

TEST(Agents, ReferenceHasSignaturesDocsAndAnnotations) {
    Tree              t("ref");
    Fixture           f(t, standard());
    const auto        files = backend::Agents{}.files(f.c);
    const std::string ref   = files.at(".claude/skills/geom-api/reference.md");
    EXPECT_TRUE(has(ref, "`Point(double x, double y = 0)`"));
    EXPECT_TRUE(has(ref, "- `x` — abscissa"));
    EXPECT_TRUE(has(ref, "`norm() const → double` — Euclidean length."));
    EXPECT_TRUE(has(ref, "returns: the length"));
    EXPECT_TRUE(has(ref, "| `x` | `double` | readonly, unit: m, since: 1.1 | abscissa |"));
    EXPECT_TRUE(has(ref, "  - *deprecated: use length()*"));
    EXPECT_TRUE(has(ref, "`std::vector<double>` | range 0..1")); // allocator tidied away
    EXPECT_TRUE(has(ref, "Closed = 1"));
    EXPECT_TRUE(has(ref, "`dist(const Point & a, const Point & b) → double`"));
    EXPECT_EQ(files.at(".claude/skills/geom-api/SKILL.md").rfind("---\nname: geom-api\ndescription: ", 0),
              0u);
}

TEST(Agents, McpServerPointsAtItsBuildOrArtifactDir) {
    Tree       t("mcp");
    Fixture    f(t, standard());
    const json cfg = json::parse(backend::Agents{}.files(f.c).at(".mcp.json"));
    EXPECT_EQ(fs::path(cfg["mcpServers"]["geom_mcp"]["command"].get<std::string>()).parent_path(),
              (t.root / "bindings" / "mcp" / "build").lexically_normal());

    Fixture    f2(t, {{.lang = "mcp", .name = "geom_mcp", .artifact_dir = (t.root / "bin").string()},
                      {.lang = "agents", .name = "geom"}});
    const json cfg2 = json::parse(backend::Agents{}.files(f2.c).at(".mcp.json"));
    EXPECT_EQ(fs::path(cfg2["mcpServers"]["geom_mcp"]["command"].get<std::string>()).parent_path(),
              t.root / "bin");
}

TEST(Agents, OutDirIsWhereTheFilesLand) {
    Tree    t("outdir");
    Fixture f(t, {{.lang = "python", .name = "geom"},
                  {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    backend::Agents{}.emit(f.c);
    EXPECT_TRUE(fs::exists(t.root / "AGENTS.md"));
    EXPECT_TRUE(fs::exists(t.root / ".claude" / "rules" / "geom-python.md"));
    // From the project root, paths are the short relative ones.
    EXPECT_TRUE(has(slurp(t.root / "AGENTS.md"), "rosetta_gen --build manifest.json "));
    EXPECT_TRUE(has(slurp(t.root / "AGENTS.md"), "| python | `geom` | `bindings/python/` |"));
}

TEST(Agents, NeverClobbersTheUsersOwnFiles) {
    Tree    t("write");
    Fixture f(t, {{.lang = "mcp", .name = "geom_mcp"},
                  {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    std::ofstream(t.root / "CLAUDE.md") << "# my notes\n";
    std::ofstream(t.root / ".mcp.json") << R"({"mcpServers": {"other": {"command": "x", "args": [1, true]}}})";

    backend::Agents{}.emit(f.c);
    EXPECT_EQ(slurp(t.root / "CLAUDE.md"), "# my notes\n");                  // hand-written: kept
    EXPECT_TRUE(has(slurp(t.root / "AGENTS.md"), "A point in the plane.")); // generated
    const json cfg = json::parse(slurp(t.root / ".mcp.json"));
    EXPECT_EQ(cfg["mcpServers"]["other"]["args"], json::parse("[1, true]")); // merged, kept intact
    EXPECT_TRUE(cfg["mcpServers"].contains("geom_mcp"));

    // A second run changes nothing.
    const std::string before = slurp(t.root / ".mcp.json");
    backend::Agents{}.emit(f.c);
    EXPECT_EQ(slurp(t.root / ".mcp.json"), before);
}

TEST(Agents, InvalidJsonIsLeftAlone) {
    Tree    t("badjson");
    Fixture f(t, {{.lang = "mcp", .name = "geom_mcp"},
                  {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    std::ofstream(t.root / ".mcp.json") << "{ not json";
    backend::Agents{}.emit(f.c);
    EXPECT_EQ(slurp(t.root / ".mcp.json"), "{ not json");
}

TEST(Agents, WheelTargetsSayHowToInstall) {
    Tree       t("wheel");
    Fixture    f(t, {{.lang = "nanobind", .name = "geom", .wheel = true,
                      .wheel_dir = (t.root / "dist").string()},
                     {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    const auto files = backend::Agents{}.files(f.c);
    const auto rule  = files.at(".claude/rules/geom-nanobind.md");
    EXPECT_TRUE(has(rule, "python3 -m pip install --force-reinstall dist/geom-*.whl"));
    EXPECT_FALSE(has(rule, "Commands below run from that folder"));
    EXPECT_TRUE(has(files.at("AGENTS.md"), "Python wheel, built into `dist/`"));
    EXPECT_TRUE(has(files.at("CLAUDE.md"),
                    "Before writing Python code (the nanobind binding), read "
                    "`.claude/rules/geom-nanobind.md`: how to install and import"));
}

TEST(Agents, ClaudeMdNamesEveryRule) {
    Tree              t("names");
    Fixture           f(t, standard());
    const std::string md = backend::Agents{}.files(f.c).at("CLAUDE.md");
    EXPECT_TRUE(has(md, "Before writing Python code (the python binding), read "
                        "`.claude/rules/geom-python.md`: how to load"));
    EXPECT_TRUE(has(md, "read `.claude/rules/geom-julia.md`"));
    EXPECT_FALSE(has(md, "geom-markdown.md"));
}

TEST(Agents, RosettaSkillSaysHowTheBindingsAreMade) {
    Tree t("rosetta");
    std::ofstream(t.root / "manifest.json") << R"({
        "//": "a comment key",
        "user_include": ".", "rosetta_include": "rosetta/include",
        "targets": ["python"],
        "classes": [ { "name": "geo::Point", "header": "point.h", "annotations": "Point.ann.json" },
                     { "header": "kind.h", "expose": "Kind" } ],
        "functions": [ { "name": "geo::dist", "header": "point.h" } ]
    })";
    Fixture f(t, {{.lang = "python", .name = "geom"},
                  {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    f.c.rosetta_include = (t.root / "rosetta" / "include").string();
    const auto        files = backend::Agents{}.files(f.c);
    const std::string md    = files.at(".claude/skills/rosetta/SKILL.md");
    EXPECT_EQ(md.rfind("---\nname: rosetta\ndescription: How the geom bindings", 0), 0u);
    EXPECT_TRUE(has(md, "Generated by rosetta::generate (agents)"));
    // This project's files, as the agent reads them from the project root.
    EXPECT_TRUE(has(md, "- Manifest: `manifest.json`"));
    EXPECT_TRUE(has(md, "- Tool: `rosetta/bin/rosetta_gen`"));
    EXPECT_TRUE(has(md, "Generator project: `gen/` — generated bindings: `bindings/`"));
    EXPECT_TRUE(has(md, "| python | `geom` | `bindings/python/` |"));
    // The manifest's entries, as written.
    EXPECT_TRUE(has(md, "| class | `geo::Point` | `point.h` | `Point.ann.json` |"));
    EXPECT_TRUE(has(md, "| class | *(header stem)* as `Kind` | `kind.h` | — |"));
    EXPECT_TRUE(has(md, "| function | `geo::dist` | `point.h` | — |"));
    // The commands use that tool; no rosetta docs on disk ⇒ the GitHub ones.
    EXPECT_TRUE(has(md, "rosetta/bin/rosetta_gen --build manifest.json --only a,b"));
    EXPECT_TRUE(has(md, "(https://github.com/rosetta-bindings/rosetta/blob/main/docs/MANIFEST.md)"));
    // The always-loaded files send the reader there.
    EXPECT_TRUE(has(files.at("AGENTS.md"), "use the `rosetta` skill (`.claude/skills/rosetta/SKILL.md`)"));
    EXPECT_TRUE(has(files.at("AGENTS.md"), "rosetta/bin/rosetta_gen --build manifest.json "));
    EXPECT_TRUE(has(files.at("CLAUDE.md"), "use the `rosetta` skill"));
}

TEST(Agents, RosettaSkillWithoutAManifestOnDisk) {
    Tree              t("nomanifest");
    Fixture           f(t, standard());
    const std::string md = backend::Agents{}.files(f.c).at(".claude/skills/rosetta/SKILL.md");
    EXPECT_FALSE(has(md, "| Kind | C++ name |")); // nothing to list
    EXPECT_TRUE(has(md, "- Tool: `rosetta_gen`")); // no rosetta_include ⇒ on PATH
}

TEST(Agents, GenericGuideIsAboutRosettaNotALibrary) {
    const auto files = agents_guide::generic_files();
    ASSERT_EQ(files.size(), 3u);
    const std::string skill = files.at(".claude/skills/rosetta/SKILL.md");
    EXPECT_EQ(skill.rfind("---\nname: rosetta\ndescription: How to bind a C++ library with rosetta", 0), 0u);
    EXPECT_TRUE(has(skill, "## Getting the tool"));
    EXPECT_FALSE(has(skill, "## This project"));
    EXPECT_TRUE(has(skill, "rosetta_gen --init [manifest.json] [src/]"));
    EXPECT_TRUE(has(skill, "(https://github.com/rosetta-bindings/rosetta/blob/main/docs/MANIFEST.md)"));
    // Stamped, so the "agents" target may later replace every file.
    for (const auto &[path, content] : files) {
        EXPECT_TRUE(has(content, "Generated by rosetta")) << path;
    }
    EXPECT_TRUE(has(files.at("CLAUDE.md"), "@AGENTS.md"));
}

TEST(Agents, ProjectSkillIsTheSharedGuide) {
    Tree    t("shared");
    Fixture f(t, {{.lang = "python", .name = "geom"},
                  {.lang = "agents", .name = "geom", .artifact_dir = t.root.string()}});
    const std::string md = backend::Agents{}.files(f.c).at(".claude/skills/rosetta/SKILL.md");
    EXPECT_TRUE(has(md, "# Maintaining the geom bindings with rosetta"));
    EXPECT_FALSE(has(md, "## Getting the tool"));
    EXPECT_FALSE(has(md, "--init")); // a project already has its manifest
    EXPECT_TRUE(has(md, "## When something fails"));
}

// agents/ is `rosetta_gen --agents-guide agents` output, committed: it must
// match what the header renders now.
TEST(Agents, CheckedInGuideIsUpToDate) {
    for (const auto &[path, content] : agents_guide::generic_files()) {
        const fs::path p = fs::path(ROSETTA_AGENTS_DIR) / path;
        ASSERT_TRUE(fs::exists(p)) << p << " — run: bin/rosetta_gen --agents-guide agents";
        EXPECT_EQ(slurp(p), content) << p << " is stale — run: bin/rosetta_gen --agents-guide agents";
    }
}
