// Copyright (c) fmaerten@gmail.com
// License: MIT

// --agents-guide: write the generic rosetta guide for coding agents (AGENTS.md,
// CLAUDE.md, .claude/skills/rosetta/SKILL.md) — the text the "agents" target
// writes per project, about rosetta rather than one library. See
// <rosetta/agents_guide.h> and docs/AGENT_CONTEXT.md.

#pragma once

// Parse `rosetta_gen --agents-guide [out_dir] [--force] [--check]` and write
// (or, with --check, compare) the files. Exit status: 0 = written / up to
// date, 1 = --check found a difference, 2 = usage or I/O error.
int agents_guide_main(int argc, char **argv);
