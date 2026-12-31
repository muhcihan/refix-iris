#!/usr/bin/env bash
# Ana makine testleri (Arduino gerekmez). Gereken: g++, node ≥ 18, libssl-dev.
set -euo pipefail
cd "$(dirname "$0")"
OUT="${TMPDIR:-/tmp}/maker_loader_test"
mkdir -p "$OUT"
g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -o "$OUT/test_core" test_core.cpp ../maker_core.cpp
"$OUT/test_core"
if command -v node >/dev/null; then
  node gen_vector.mjs > "$OUT/vector.json"
  g++ -std=c++17 -Wall -Wextra -Wno-deprecated-declarations -o "$OUT/test_sig" test_sig.cpp ../maker_core.cpp -lcrypto
  "$OUT/test_sig" "$OUT/vector.json"
  # refix-site'ın ürettiği ortak vektör (şartname §4; yalnızca test anahtarı)
  "$OUT/test_sig" site-test-vectors.json
else
  echo "node yok: imza testi atlandı"
fi
