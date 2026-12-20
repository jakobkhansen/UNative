#!/usr/bin/env bash
# Builds every game's IL patches (games/<name>/il-patches/) into
# tools/unity/bundle-surgery/bin/games/<id>/IlPatches.dll, one assembly per game.
# Run by `make surgery` after bundle-surgery itself.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../../.." && pwd)"
for dir in "$repo"/games/*/; do
    [[ -d "$dir/il-patches" && -f "$dir/game.json" ]] || continue
    id=$(sed -n 's/^[[:space:]]*"id"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$dir/game.json" | head -1)
    [[ -n "$id" ]] || { echo "no id in $dir/game.json" >&2; exit 1; }
    echo "[surgery] IL patches: $id"
    # Each game restores and builds in its own obj/, so builds do not share
    # an assets file that names another game's sources.
    dotnet build -c Release --nologo -v q "$here/GamePatches.csproj" \
        "-p:GameDir=$dir" "-p:GameId=$id" "-p:BaseIntermediateOutputPath=$here/obj/$id/"
done