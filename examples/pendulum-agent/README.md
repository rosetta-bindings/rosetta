# Pendulum for an agent — a Python wheel and the context to use it

The pendulum of [`../pendulum`](../pendulum), bound for one audience: a coding
agent asked to *write Python* against it. Two targets, nothing else:

```json
"targets": [
  { "lang": "nanobind", "name": "pendulum", "wheel": true, "wheel_dir": "./dist" },
  { "lang": "agents",   "name": "pendulum", "out_dir": "." }
]
```

- `nanobind` compiles the module and packages it as a wheel in `dist/`.
- `agents` writes, next to the manifest, everything the agent reads: `CLAUDE.md`
  (which imports `AGENTS.md`), the `pendulum-api` skill holding the full
  reference (fields with range, unit, length, pattern; methods with their docs,
  `requires`, `example`, `deprecated`, `destructive`), and the Python rule
  saying how to install the wheel.

The goal is that the agent learns the library from that context **alone**. Two
things make that hold:

- the generated `AGENTS.md` says so ("this context is the complete reference —
  do not read the C++ headers or the generated binding sources"), and
  `CLAUDE.md` names the rule to read before writing Python;
- `.claude/settings.json` (hand-written, committed) enforces it: it denies reads
  of `pendulum.h` and the annotations in `../pendulum`, of `bindings/`, `gen/`,
  `manifest.json` and rosetta's `include/`, and turns auto memory off, since
  that memory is shared by the whole rosetta repository.

## Run it

```sh
./run.sh                               # generate, build the wheel, write the context, install into .venv
source .venv/bin/activate && claude    # then ask for code
```

Generation needs clang-p2996, like every example; the wheel builds with a stock
compiler.

## Ask for code, not for the API

- *Write `period_vs_angle.py`: for release angles 5, 15, …, 85 degrees, measure
  the real period by simulation and print it next to the small-angle
  `period()`. Run it.*
- *Write a script that finds the damping for which the amplitude halves in 20
  seconds, starting from 30 degrees.*
- *Plot the angle over 10 s for both integrators and save it as a PNG.*

A headless run of the first prompt (`claude -p … --output-format stream-json`)
made exactly these calls before writing the script: the `pendulum-api` skill,
`.claude/rules/pendulum-nanobind.md`, the skill's `reference.md`, then
`python3 -c "import pendulum"` and the script itself. It never opened a header
or a binding source, and its numbers are the book's (2.00702 s at 5 degrees,
+15.8 % at 85).

## What stays outside the project's control

`.claude/settings.json` governs this project. Your user-level settings, skills
and `~/.claude/CLAUDE.md` still load; start with
`claude --setting-sources project` to leave them out too. Deny rules cover
Claude's file tools and Bash commands that name the file; a script that opens a
file itself is not covered. See the
[permissions docs](https://code.claude.com/docs/en/permissions).

Everything generated is git-ignored, except `.claude/settings.json`. See
[docs/AGENT_CONTEXT.md](../../docs/AGENT_CONTEXT.md) and section 16.10 of the
book.
