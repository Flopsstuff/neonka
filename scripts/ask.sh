#!/usr/bin/env bash
set -euo pipefail

# Ask the "heuristic machine": local LLM stand, see host/ask.py.
# Usage: ./scripts/ask.sh [--stats] ["question" ...]
#   no questions — interactive mode (Ctrl-D to quit)
#   --stats      — show generation speed after each answer

exec python3 "$(cd "$(dirname "$0")/.." && pwd)/host/ask.py" "$@"
