# Agent context for rosetta

Context files that teach a coding agent how to bind a C++ library with rosetta: the manifest, the annotations, `rosetta_gen` and the toolchain.

```
AGENTS.md                         read by most coding agents
CLAUDE.md                         "@AGENTS.md" + Claude Code notes
.claude/skills/rosetta/SKILL.md   the full guide, loaded only when a task needs it
```

Copy them into the root of the project that will hold the manifest:

```sh
cp -R agents/AGENTS.md agents/CLAUDE.md agents/.claude /path/to/my_lib/
```

If the project already has a `CLAUDE.md`, add a line `@AGENTS.md` to it rather than replacing it. Then ask the agent for the binding, e.g. *"Bind the classes of `include/` to Python and WebAssembly with rosetta."*

These files are generic: they describe rosetta, not your library. Once the project has a manifest, add the `agents` target to it:

```json
{ "lang": "agents", "out_dir": "." }
```

Each generation then rewrites `AGENTS.md`, `CLAUDE.md` and the `rosetta` skill for that project (its manifest, its `rosetta_gen` path, its classes and side-cars), and adds the library's API reference and per-language rules. These files carry rosetta's stamp, so the `agents` target replaces them. See [docs/AGENT_CONTEXT.md](../docs/AGENT_CONTEXT.md).

## Regenerating them

These files are generated, not hand-written: the text lives in [`include/rosetta/agents_guide.h`](../include/rosetta/agents_guide.h), which the `agents` target shares. Edit it there, then:

```sh
bin/rosetta_gen --agents-guide agents          # rewrite this folder
bin/rosetta_gen --agents-guide agents --check  # exit 1 if it is out of date
```

`tests/agents_gen.cpp` (`CheckedInGuideIsUpToDate`) fails while this folder is stale. In your own project, `rosetta_gen --agents-guide` (no folder: the current directory) writes the same files in place of the `cp` above.
