// Copyright (c) fmaerten@gmail.com
// License: MIT

// Google Test suite for `rosetta_gen --agents` (tools/rosetta_gen/agents.cpp):
// the AGENTS.md / CLAUDE.md / skill / rules / .mcp.json a coding agent reads
// about a bound library, and the manifest's "agents" key that asks for them.
//
// Like the manifest suites, this tests the TOOL: plain C++, no reflection. The
// inputs generation would have written (api.json, coverage.json, a backend
// README) are built by hand, so each test states exactly what it feeds in.
//
// What must hold: the always-loaded files stay a summary and send the reader
// to the reference; what a target could NOT bind reaches both AGENTS.md and
// that language's rule; the MCP server is registered where it will be built;
// "claude": false leaves only AGENTS.md; tool approval is never granted unless
// asked for; and rerunning over a user's own CLAUDE.md / .mcp.json never
// destroys what they wrote.

#include <agents.h>

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <manifest.h>
#include <stdexcept>
#include <string>

using nlohmann::json;

namespace {

    json api();      // the api.json / coverage.json a generation would write,
    json coverage(); // defined below the fixture

    struct Tree {
        fs::path root;

        explicit Tree(const std::string &tag) {
            static int n = 0;
            root = fs::temp_directory_path() / ("rosetta_agents_" + tag + "_" + std::to_string(++n));
            fs::remove_all(root);
            fs::create_directories(root);
            std::ofstream(root / "Point.h") << "struct Point {};\n";
        }
        ~Tree() {
            std::error_code ec;
            fs::remove_all(root, ec);
        }

        fs::path manifest(const std::string &body) const {
            const fs::path p = root / "manifest.json";
            std::ofstream(p) << "{\n"
                             << "  \"user_include\": \".\",\n"
                             << "  \"rosetta_include\": \".\",\n"
                             << "  \"module_name\": \"geom\",\n"
                             << body << "  \"classes\": [{\"header\": \"Point.h\"}]\n}\n";
            return p;
        }

        // What a generation run leaves in <root>/bindings.
        void bindings() const {
            const fs::path b = root / "bindings";
            fs::create_directories(b / "python");
            std::ofstream(b / "api.json") << api().dump(2);
            std::ofstream(b / "coverage.json") << coverage().dump(2);
            std::ofstream(b / "python" / "README.md")
                << "# `geom` (python)\n\n## Build\n\ncmake ...\n\n## Use\n\n"
                   "```sh\npython3 -c \"import geom\"\n```\n\n# Point\n\n## Fields\n";
        }
    };

    json api() {
        return json::parse(R"json({
          "rosetta_api": 1, "version": "1.2",
          "classes": [{
            "name": "geo::Point", "expose": "Point", "bases": [],
            "abstract": false, "final": false, "default_constructible": true,
            "doc": "A point in the plane. Immutable once built.",
            "constructors": [{"params": [
              {"name": "x", "type": "double", "out": false, "doc": "abscissa"},
              {"name": "y", "type": "double", "default": "0", "out": false}]}],
            "fields": [
              {"name": "x", "type": "double", "readonly": true, "doc": "abscissa"},
              {"name": "w", "type": "std::vector<double, std::allocator<double>>",
               "readonly": false, "range": {"min": 0, "max": 1}}],
            "methods": [
              {"name": "norm", "returns": "double", "params": [], "static": false,
               "const": true, "virtual": false, "pure": false, "extension": false,
               "doc": "Euclidean length.", "returns_doc": "the length"},
              {"name": "each", "returns": "void", "params": [
                {"name": "fn", "type": "const std::function<void(double)> &", "out": false}],
               "static": false, "const": true, "virtual": false, "pure": false,
               "extension": false}]
          }],
          "enums": [{"name": "geo::Kind", "expose": "Kind", "underlying": "int",
                     "values": [{"name": "Open", "value": 0}, {"name": "Closed", "value": 1}]}],
          "functions": [{"name": "dist", "qualified": "geo::dist", "returns": "double",
                         "params": [{"name": "a", "type": "const Point &", "out": false},
                                    {"name": "b", "type": "const Point &", "out": false}],
                         "doc": "Distance between two points."}]
        })json");
    }

    json coverage() {
        return json::parse(R"json({
          "rosetta_coverage": 1, "reflection": [],
          "targets": [
            {"target": "python", "bound": 2, "skipped": 0,
             "classes": [{"class": "geo::Point", "bound": [], "skipped": []}],
             "functions": {"bound": [], "skipped": []}},
            {"target": "julia", "bound": 1, "skipped": 1,
             "classes": [{"class": "geo::Point", "bound": [], "skipped": [
               {"member": "each", "signature": "void (const function<void(double)> &) const",
                "reason": "unmarshalable_signature",
                "detail": "jlcxx has no conversion for a type in this signature"}]}],
             "functions": {"bound": [], "skipped": []}}
          ]
        })json");
    }

    AgentInputs inputs(const Tree &t) {
        AgentInputs in;
        in.manifest_path = t.root / "manifest.json";
        in.bindings_dir  = t.root / "bindings";
        in.out_dir       = t.root;
        in.api           = api();
        in.coverage      = coverage();
        in.usage["python"] = "## Use\n\n```sh\npython3 -c \"import geom\"\n```\n";
        return in;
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

    const char *kTargets = R"json(
  "targets": [
    { "lang": "python", "name": "geom" },
    { "lang": "julia",  "name": "Geom" },
    { "lang": "mcp",    "name": "geom_mcp" },
    { "lang": "markdown" }
  ],
)json";

} // namespace

TEST(AgentsManifest, AbsentMeansOff) {
    Tree t("off");
    EXPECT_FALSE(load(t.manifest(kTargets)).agents.enabled);
}

TEST(AgentsManifest, TrueTurnsOnWithDefaults) {
    Tree           t("true");
    const Manifest m = load(t.manifest(std::string(kTargets) + "  \"agents\": true,\n"));
    EXPECT_TRUE(m.agents.enabled);
    EXPECT_TRUE(m.agents.claude);
    EXPECT_FALSE(m.agents.allow_mcp_tools);
    EXPECT_TRUE(m.agents.out_dir.empty());
}

TEST(AgentsManifest, ObjectResolvesOutDirAgainstTheManifest) {
    Tree           t("object");
    const Manifest m = load(t.manifest(std::string(kTargets) +
                                       "  \"agents\": {\"out_dir\": \"ctx\", \"claude\": false},\n"));
    EXPECT_TRUE(m.agents.enabled);
    EXPECT_FALSE(m.agents.claude);
    EXPECT_EQ(fs::path(m.agents.out_dir), fs::weakly_canonical(t.root / "ctx"));
}

TEST(AgentsManifest, UnknownKeyIsAnError) {
    Tree t("unknown");
    EXPECT_THROW(load(t.manifest(std::string(kTargets) +
                                 "  \"agents\": {\"allow_mcp_tool\": true},\n")),
                 std::runtime_error);
}

TEST(AgentsRender, WritesTheClaudeCodeTree) {
    Tree           t("tree");
    const Manifest m     = load(t.manifest(std::string(kTargets) + "  \"agents\": true,\n"));
    const auto     files = render_agent_files(m, inputs(t));
    for (const char *p : {"AGENTS.md", "CLAUDE.md", ".claude/skills/geom-api/SKILL.md",
                          ".claude/skills/geom-api/reference.md", ".claude/rules/geom-python.md",
                          ".claude/rules/geom-julia.md", ".mcp.json"}) {
        EXPECT_TRUE(files.count(p)) << p;
    }
    // No rule for a documentation target, and no approval unless asked for.
    EXPECT_FALSE(files.count(".claude/rules/geom-markdown.md"));
    EXPECT_FALSE(files.count(".claude/settings.json"));
    EXPECT_TRUE(has(files.at("CLAUDE.md"), "@AGENTS.md"));
}

TEST(AgentsRender, ClaudeFalseLeavesOnlyAgentsMd) {
    Tree           t("noclaude");
    const Manifest m = load(t.manifest(std::string(kTargets) + "  \"agents\": {\"claude\": false},\n"));
    const auto     files = render_agent_files(m, inputs(t));
    ASSERT_EQ(files.size(), 1u);
    EXPECT_TRUE(files.count("AGENTS.md"));
}

TEST(AgentsRender, AgentsMdIsAGlanceNotTheReference) {
    Tree           t("glance");
    const Manifest m  = load(t.manifest(kTargets));
    const auto     md = render_agent_files(m, inputs(t)).at("AGENTS.md");
    EXPECT_TRUE(has(md, "Generated by rosetta_gen --agents"));
    EXPECT_TRUE(has(md, "**`Point`** (`geo::Point`) — A point in the plane."));
    EXPECT_FALSE(has(md, "Immutable once built")); // first sentence only
    EXPECT_TRUE(has(md, "**`Kind`** — Open, Closed"));
    EXPECT_TRUE(has(md, "1 class, 1 enum, 1 free function."));
    EXPECT_TRUE(has(md, "| julia | `Geom` | `bindings/julia/` |"));
    EXPECT_TRUE(has(md, "rosetta_gen --build manifest.json --only <target>"));
}

TEST(AgentsRender, CoverageGapsReachAgentsMdAndTheRule) {
    Tree           t("gaps");
    const Manifest m     = load(t.manifest(kTargets));
    const auto     files = render_agent_files(m, inputs(t));
    EXPECT_TRUE(has(files.at("AGENTS.md"), "**julia** (1): `Point.each` — jlcxx has no conversion"));
    EXPECT_TRUE(has(files.at(".claude/rules/geom-julia.md"), "## Not available in julia"));
    EXPECT_FALSE(has(files.at(".claude/rules/geom-python.md"), "Not available"));
}

TEST(AgentsRender, RuleIsPathScopedAndCarriesTheReadmeUsage) {
    Tree           t("rule");
    const Manifest m    = load(t.manifest(kTargets));
    const auto     rule = render_agent_files(m, inputs(t)).at(".claude/rules/geom-python.md");
    EXPECT_EQ(rule.rfind("---\npaths:\n  - \"**/*.py\"", 0), 0u); // frontmatter first
    EXPECT_TRUE(has(rule, "python3 -c \"import geom\""));
}

TEST(AgentsRender, ReferenceHasSignaturesDocsAndConstraints) {
    Tree           t("ref");
    const Manifest m   = load(t.manifest(kTargets));
    const auto     ref = render_agent_files(m, inputs(t)).at(".claude/skills/geom-api/reference.md");
    EXPECT_TRUE(has(ref, "`Point(double x, double y = 0)`"));
    EXPECT_TRUE(has(ref, "- `x` — abscissa"));
    EXPECT_TRUE(has(ref, "`norm() const → double` — Euclidean length."));
    EXPECT_TRUE(has(ref, "returns: the length"));
    EXPECT_TRUE(has(ref, "| `x` | `double` | readonly | abscissa |"));
    EXPECT_TRUE(has(ref, "`std::vector<double>` | range 0..1")); // allocator tidied away
    EXPECT_TRUE(has(ref, "Closed = 1"));
    EXPECT_TRUE(has(ref, "`dist(const Point & a, const Point & b) → double`"));

    const auto skill = render_agent_files(m, inputs(t)).at(".claude/skills/geom-api/SKILL.md");
    EXPECT_EQ(skill.rfind("---\nname: geom-api\ndescription: ", 0), 0u);
}

TEST(AgentsRender, McpServerPointsAtItsBuildOrArtifactDir) {
    Tree           t("mcp");
    const Manifest m   = load(t.manifest(kTargets));
    const json     cfg = json::parse(render_agent_files(m, inputs(t)).at(".mcp.json"));
    const auto     cmd = fs::path(cfg["mcpServers"]["geom_mcp"]["command"].get<std::string>());
    EXPECT_EQ(cmd.parent_path(), t.root / "bindings" / "mcp" / "build");

    const Manifest m2 = load(t.manifest(R"json(
  "targets": [ { "lang": "mcp", "name": "geom_mcp", "out_dir": "bin" } ],
  "agents": { "allow_mcp_tools": true },
)json"));
    const auto     files = render_agent_files(m2, inputs(t));
    const json     cfg2  = json::parse(files.at(".mcp.json"));
    EXPECT_EQ(fs::path(cfg2["mcpServers"]["geom_mcp"]["command"].get<std::string>()).parent_path(),
              fs::weakly_canonical(t.root / "bin"));
    const json settings = json::parse(files.at(".claude/settings.json"));
    EXPECT_EQ(settings["permissions"]["allow"][0], "mcp__geom_mcp");
    EXPECT_EQ(settings["enabledMcpjsonServers"][0], "geom_mcp");
}

TEST(AgentsWrite, NeverClobbersTheUsersOwnFiles) {
    Tree t("write");
    t.bindings();
    const fs::path manifest = t.manifest(std::string(kTargets) + "  \"agents\": {\"out_dir\": \".\"},\n");
    std::ofstream(t.root / "CLAUDE.md") << "# my notes\n";
    std::ofstream(t.root / ".mcp.json") << R"({"mcpServers": {"other": {"command": "x"}}})";

    const Manifest m = load(manifest);
    ASSERT_EQ(write_agent_context(m, manifest, t.root / "bindings"), 0);

    EXPECT_EQ(slurp(t.root / "CLAUDE.md"), "# my notes\n");                  // hand-written: kept
    EXPECT_TRUE(has(slurp(t.root / "AGENTS.md"), "A point in the plane.")); // generated
    const json cfg = json::parse(slurp(t.root / ".mcp.json"));
    EXPECT_TRUE(cfg["mcpServers"].contains("other")); // merged, not replaced
    EXPECT_TRUE(cfg["mcpServers"].contains("geom_mcp"));
    EXPECT_TRUE(has(slurp(t.root / ".claude/rules/geom-python.md"), "import geom"));

    // A second run changes nothing (idempotent merge, stamped files rewritten).
    const std::string before = slurp(t.root / ".mcp.json");
    ASSERT_EQ(write_agent_context(m, manifest, t.root / "bindings"), 0);
    EXPECT_EQ(slurp(t.root / ".mcp.json"), before);
}

TEST(AgentsWrite, MissingApiJsonIsAnError) {
    Tree           t("noapi");
    const fs::path manifest = t.manifest(kTargets);
    EXPECT_NE(write_agent_context(load(manifest), manifest, t.root / "bindings"), 0);
}
