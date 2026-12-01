#!/usr/bin/env bash
# The pendulum as a Python wheel, plus the context an agent needs to write
# Python against it — see README.md.
#
#   ./run.sh     generate + build the wheel into dist/, write AGENTS.md /
#                CLAUDE.md / .claude/, install the wheel into .venv/
#
# Generation needs clang-p2996; the wheel builds with a stock compiler.
set -euo pipefail
cd "$(dirname "$0")"

# Both targets in one go: nanobind (compiled, then packaged — "wheel": true in
# the manifest) and agents (written next to the manifest).
../../bin/rosetta_gen --build manifest.json

python3 -m venv .venv
.venv/bin/python -m pip install -q --upgrade pip
.venv/bin/python -m pip install -q --force-reinstall dist/pendulum-*.whl
.venv/bin/python -c "import pendulum; print('>> pendulum', pendulum.__file__)"

echo
echo ">> now start an agent here, with the wheel's Python on PATH:"
echo "     source .venv/bin/activate && claude"
echo "   and ask for code, e.g.:"
echo "     \"Write period_vs_angle.py: simulate the real period for release angles"
echo "      from 5 to 85 degrees and print it next to the small-angle period().\""
