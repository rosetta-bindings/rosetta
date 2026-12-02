# Agent context: the `agents` target

A coding agent working on code that *uses* a bound library needs to know what
the library offers, how to load each binding, and what a given binding could not
bind. A generation already knows all of that, so the `agents` target writes the
agent's context files like any other target writes its project, and rewrites
them on every run so they never drift from the API.

```json
"targets": [
  { "lang": "nanobind", "name": "geom" },
  { "lang": "mcp",      "name": "geom_mcp" },
  { "lang": "agents",   "name": "geom", "out_dir": "." }
]
```

Without `out_dir` the files land in `bindings/agents/`, like any target's tree.
With it they land where the agent looks: `"."` is the manifest's folder, usually
the project root. (A top-level `"out_dir"`, the default artifact folder for the
other targets, does not apply to this one.) `--build` has nothing to compile for
it, and `rosetta_gen --build manifest.json --only agents` regenerates just the
context.

Worked examples: `examples/pendulum` (every target, `./run.sh agents`) and
`examples/pendulum-agent` (a nanobind wheel plus the context, with a
`.claude/settings.json` that keeps the agent out of the C++ sources, so it
writes Python from the generated context alone).

## What is written

```
AGENTS.md                              read by most coding agents
CLAUDE.md                              "@AGENTS.md" + Claude Code notes
.claude/skills/<lib>-api/SKILL.md      the API reference, as a skill …
.claude/skills/<lib>-api/reference.md  … whose body is loaded only on demand
.claude/skills/rosetta/SKILL.md        how the bindings are made: manifest, annotations, rosetta_gen
.claude/rules/<lib>-<lang>.md          one per binding language, `paths:`-scoped
.mcp.json                              the `mcp` target's server, if there is one
```

The split follows how [Claude Code loads memory](https://code.claude.com/docs/en/memory):

- **`AGENTS.md` / `CLAUDE.md`** are read at the start of every session, so they
  stay short: what the library is, the ground rules (never edit the generated
  bindings; fix docs in the headers), how to regenerate, a table of the
  bindings, **one line per class**, and the members each target could not bind.
  Claude Code reads `CLAUDE.md`, not `AGENTS.md`, so the generated `CLAUDE.md`
  imports it with `@AGENTS.md`. Other agents read `AGENTS.md` directly.
- **The skill** holds the full reference: constructors, fields with their
  ranges / choices / readonly flag / unit / length / pattern, methods with
  parameter and return docs and their `requires` / `example` / `deprecated` /
  `destructive` / `since` notes, enums, free functions. Its description is
  always visible to the agent, but the body loads only when a task needs it,
  so a 300-class library costs nothing up front.
- **The `rosetta` skill** is for maintaining the bindings rather than using
  them: how the pipeline runs (manifest → generator built with clang-p2996 →
  one project per target), this project's files (the manifest, the
  `rosetta_gen` binary found from `rosetta_include`, `gen/`, `bindings/`, the
  targets, and the manifest's classes / functions with their headers and
  side-cars), the commands, the manifest keys, doc comments and annotations
  (inline and side-car keys), recipes (bind a class, an overload, rename,
  add a target, check an API change) and what to do when a generation or a
  build fails. `AGENTS.md` summarizes the pipeline in a paragraph and sends
  the agent there; like the API skill, its body loads only when a task needs
  it. Its references point at rosetta's `docs/` when the checkout has them,
  else at GitHub. Its text lives in `include/rosetta/agents_guide.h`, which
  needs no reflection, so `rosetta_gen --agents-guide [dir]` writes the same
  guide, without the project parts, for a project with no manifest yet
  (rosetta's `agents/` folder is that output; see
  [ROSETTA_GEN.md](ROSETTA_GEN.md#--agents-guide-the-rosetta-guide-for-coding-agents)).
- **The rules** say how to load and call each binding. They are the README's
  *Use* / *Run* section of that backend, plus what that target skipped, with
  `paths:` frontmatter (`**/*.py` for python / nanobind, `**/*.lua` for lua, …)
  so a rule enters the context only while the agent works on files of that
  language. Because that can be too late for the first file written,
  `CLAUDE.md` also names each rule by the language a user asks for ("Before
  writing Python code (the nanobind binding), read …"). For a python / nanobind
  target with `"wheel": true`, the rule's usage is an **Install** section
  instead — `pip install <wheel_dir>/<name>-*.whl` — since that is how scripts
  anywhere get the module. Documentation and schema targets (markdown, html,
  openapi, …) get no rule.
- **`.mcp.json`** registers the `mcp` target's server (stdio) at the path its
  build produces (`<bindings>/mcp/build/<name>`, or that target's `out_dir`).
  The agent can then run the library live instead of guessing at its behaviour.
  Claude Code asks once before starting a project MCP server; the target never
  writes `.claude/settings.json`, so it never pre-approves a tool.

## A backend that describes the other backends

Every other backend describes one target; this one describes all of them. So
`generate()` runs it **last**, after the others have written their READMEs and
reported their skips to the coverage log, and hands it the full target list
(`GenContext::targets`) and the manifest path (`GenContext::manifest`, filled in
by `rosetta_gen`; empty for a hand-written driver).

| Source | Gives |
|---|---|
| the IR | classes, members, signatures, ranges, the docs, and every other annotation (`gen_detail::ann_facts`, the list the markdown / html references show) |
| the coverage log | per target, the members it skipped and why |
| `<bindings>/<lang>/README.md` | how to load and call that binding |
| `GenContext::targets` | the targets, module names and folders, the MCP server's name |

Implementation: `include/rosetta/backends/inline/agents.hxx`. Tests:
`tests/agents_gen.cpp` (hand-built IR, no reflection needed).

## Re-running over your own files

- A markdown file without rosetta's `Generated by` stamp is **never
  overwritten**. A hand-written `CLAUDE.md` is left alone, with a note to add
  `@AGENTS.md` to it.
- `.mcp.json` is **merged**: your other servers stay, and a second run changes
  nothing. A file that is not valid JSON is left alone.
- The command in `.mcp.json` is an absolute path on the machine that generated
  it. If you commit the file, regenerate it on each machine, or edit the path.
- `rosetta_gen --clean` removes `bindings/agents/` like any target folder; files
  written to an `out_dir` elsewhere are yours to delete, as artifact copies are.
