#!/usr/bin/env bash
# Portable adaptation of Emile Belanger's engine-render-target capture harness.
# Usage: OPENPR06_BASEPATH=/path/to/Prey render_shot.sh arb2|glesd3|vulkan [--mode mp ...]
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
case "${1:-}" in
    arb2) API=gl ;;
    glesd3) API=gles ;;
    vulkan) API=vk ;;
    *) echo "usage: $0 arb2|glesd3|vulkan [smoke options]" >&2; exit 2 ;;
esac
shift
BASEPATH="${OPENPR06_BASEPATH:-${OPENQ4_BASEPATH:-}}"
exec python3 "$REPO_ROOT/tools/debug/render_smoke.py" \
    --runtime "${OPENPR06_RUNTIME:-${OPENQ4_RUNTIME:-$REPO_ROOT/.install}}" \
    --basepath "${BASEPATH:?set OPENPR06_BASEPATH to the retail Prey installation}" \
    --render-api "$API" "$@"
