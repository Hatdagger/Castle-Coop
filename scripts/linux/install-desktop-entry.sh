#!/bin/sh
# Adds Castle Coop to the desktop's application menu, so Steam's "Add a Non-Steam Game" lists it.
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
mkdir -p "$apps"
cat > "$apps/castlecoop.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Castle Coop
Comment=Harmony of Despair port (builds from your own copy of the game)
Exec="$here/castlecoop"
Path=$here
Icon=applications-games
Terminal=false
Categories=Game;
DESKTOP
chmod +x "$apps/castlecoop.desktop"
command -v update-desktop-database >/dev/null && update-desktop-database "$apps" >/dev/null 2>&1
echo "Added Castle Coop to the application menu ($apps/castlecoop.desktop)."
echo "In Steam: Games > Add a Non-Steam Game to My Library > tick Castle Coop > Add Selected Programs."
