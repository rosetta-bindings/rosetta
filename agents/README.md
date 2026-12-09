# Agent context for rosetta

Context files that teach a coding agent how to bind a C++ library with rosetta: `AGENTS.md`, `CLAUDE.md` and the `rosetta` skill (`.claude/skills/rosetta/SKILL.md`).

To install them in your project and use them, see **[rosetta-bindings/agents](https://github.com/rosetta-bindings/agents)**: it ships these files with an installer and explains what to ask your agent.

## Regenerating them

These files are generated, not hand-written: the text lives in [`include/rosetta/agents_guide.h`](../include/rosetta/agents_guide.h), which the `agents` target shares. Edit it there, then:

```sh
bin/rosetta_gen --agents-guide agents          # rewrite this folder
bin/rosetta_gen --agents-guide agents --check  # exit 1 if it is out of date
```

`tests/agents_gen.cpp` (`CheckedInGuideIsUpToDate`) fails while this folder is stale. Copy the regenerated files to [rosetta-bindings/agents](https://github.com/rosetta-bindings/agents) as well.
