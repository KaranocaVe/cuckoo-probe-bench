#!/bin/sh
set -eu

figures_dir=$(CDPATH='' cd "$(dirname "$0")" && pwd)
results_dir=$(dirname "$figures_dir")
scratch=$(mktemp -d "${TMPDIR:-/tmp}/cuckoo-figures.XXXXXX")
trap 'rm -rf "$scratch"' 0
trap 'exit 1' HUP INT TERM

download() {
  url=$1
  output=$2
  digest=$3
  curl --fail --location --silent --show-error --retry 2 --max-time 45 "$url" --output "$output"
  if command -v sha256sum >/dev/null 2>&1; then
    printf '%s  %s\n' "$digest" "$output" | sha256sum -c -
  else
    printf '%s  %s\n' "$digest" "$output" | shasum -a 256 -c -
  fi
}

version=0.1.0
package_dir="$scratch/packages/local/liquidglass"
mkdir -p "$package_dir" "$scratch/fonts"
download "https://github.com/KaranocaVe/liquid-glass-typst/releases/download/v$version/liquidglass-$version.tar.gz" \
  "$scratch/liquidglass.tar.gz" aac4f8681cb393ba605827dca452b204550adfa127d106d4fbcff5f8f9ce4e10
tar -xzf "$scratch/liquidglass.tar.gz" -C "$package_dir"

font_revision=e1d6480102fed30739fead0faee463101f892c8f
download "https://raw.githubusercontent.com/google/fonts/$font_revision/ofl/inter/Inter%5Bopsz%2Cwght%5D.ttf" \
  "$scratch/fonts/Inter.ttf" 29160a80ff49ddcab2c97711247e08b1fab27a484a329ce8b813d820dc559031

typst compile --root "$results_dir" --package-path "$scratch/packages" \
  --ignore-system-fonts --font-path "$scratch/fonts" --ppi 144 \
  "$figures_dir/benchmarks.typ" "$scratch/chart-{p}.png"

set -- "$scratch"/chart-*.png
if [ "$#" -ne 3 ]; then
  printf 'Expected three Typst pages, got %s.\n' "$#" >&2
  exit 1
fi

mv "$scratch/chart-1.png" "$figures_dir/simd-throughput.png"
mv "$scratch/chart-2.png" "$figures_dir/software-prefetch.png"
mv "$scratch/chart-3.png" "$figures_dir/address-dependency.png"
