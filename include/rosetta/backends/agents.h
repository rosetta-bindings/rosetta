// Copyright (c) fmaerten@gmail.com
// License: MIT

// Agent-context backend — declaration. Writes the files a coding agent reads
// about the bound library: AGENTS.md, CLAUDE.md, a Claude Code skill holding
// the full API reference, a "rosetta" skill saying how the bindings are made
// (manifest, annotations, rosetta_gen), one path-scoped rule per binding
// language, and
// .mcp.json when an "mcp" target exists. Part of the generate pipeline
// (included by inline/generate.hxx after the other backends); the
// implementation lives in inline/agents.hxx.
//
// Unlike every other backend it describes the OTHER targets, so generate()
// runs it after all of them and hands it the target list (GenContext::targets)
// and the coverage log. Registered under the "agents" target. Not a standalone
// header — it relies on Backend / GenContext from <rosetta/generate.h>.

#pragma once

#include <rosetta/agents_guide.h>

#include <map>
#include <string>

namespace rosetta {
    namespace backend {
        using namespace gen_detail; // shared render / IR helpers

        struct Agents : Backend {
            // Writes into the target's artifact_dir (manifest target "out_dir")
            // when set, else <out>/agents. Never overwrites a markdown file
            // without its stamp; merges .mcp.json / .claude/settings.json.
            void emit(const GenContext &c) const override;

            // Pure rendering: path relative to the output dir -> content. The
            // JSON entries are the fragment to merge into what is there.
            std::map<std::string, std::string> files(const GenContext &c) const;
        };

    } // namespace backend
} // namespace rosetta

#include "inline/agents.hxx"
