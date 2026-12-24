#!/usr/bin/env bash
# Make the dark brown "Brand styles" theme (Fox Dark) the default.
# Usage: patch-default-theme-brand-dark.sh <bootable/recovery>
set -euo pipefail
themes="$1/gui/theme/portrait_hdpi/themes"

cp "$themes/styles/Dark.xml" "$themes/style.xml"
# same accent values as tapping that swatch in Settings > Theme
sed -e 's/#ACCENT_NAME#/Black/g' -e 's/#COLOR#/#D86100/g' \
    -e 's/#COLOR_LIGHT#/#D86100/g' -e 's/#COLOR_DARK#/#ED6F02/g' \
    "$themes/sed/accent.xml" > "$themes/accent.xml"

grep -q 'name="theme_style" value="Dark"' "$themes/style.xml" ||
  { echo "::error::default theme was not changed"; exit 1; }
