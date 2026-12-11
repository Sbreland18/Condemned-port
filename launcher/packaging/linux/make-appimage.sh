#!/bin/sh
# Builds dist/CondemnedLauncher-x86_64.AppImage from a Linux release build of the launcher.
#
# Needs appimagetool (https://github.com/AppImage/appimagetool), which this script does not
# download: put it on PATH or point APPIMAGETOOL at it. Run from launcher/:
#     cargo build --release --locked
#     APPIMAGETOOL=/path/to/appimagetool-x86_64.AppImage sh packaging/linux/make-appimage.sh
# APPIMAGETOOL may also be a small wrapper script, for example one that adds
# --runtime-file <type2 runtime> when appimagetool cannot download the runtime itself.
# Inside the AppImage the launcher uses $APPIMAGE as its own file (setup::launcher_exe), so
# Install copies the AppImage and Run Portable keeps its data beside it.
# The launcher links against the system's fontconfig, X11/xkbcommon and (at run time, through
# the loader) libvulkan.so.1; those come from the user's distribution, not the AppImage.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
launcher=$(cd "$here/../.." && pwd)
bin="$launcher/target/release/CondemnedLauncher"
tool=${APPIMAGETOOL:-$(command -v appimagetool || command -v appimagetool-x86_64.AppImage || true)}

[ -x "$bin" ] || { echo "no $bin: run 'cargo build --release --locked' first" >&2; exit 1; }
[ -n "$tool" ] && [ -x "$tool" ] || { echo "appimagetool not found: put it on PATH or set APPIMAGETOOL" >&2; exit 1; }

app="$launcher/dist/AppDir"
rm -rf "$app"
mkdir -p "$app/usr/bin" "$app/usr/share/icons/hicolor/256x256/apps"
cp "$bin" "$app/usr/bin/CondemnedLauncher"
cp "$launcher/../tools/icon/condemned-256.png" "$app/usr/share/icons/hicolor/256x256/apps/condemned-launcher.png"
cp "$launcher/../tools/icon/condemned-256.png" "$app/condemned-launcher.png"
cat > "$app/condemned-launcher.desktop" <<'DESKTOP'
[Desktop Entry]
Type=Application
Name=Condemned Launcher
Comment=Condemned: launcher, builder and mod manager
Exec=CondemnedLauncher
Icon=condemned-launcher
Terminal=false
Categories=Game;
StartupWMClass=CondemnedLauncher
DESKTOP
cat > "$app/AppRun" <<'APPRUN'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
exec "$here/usr/bin/CondemnedLauncher" "$@"
APPRUN
chmod +x "$app/AppRun"

out="$launcher/dist/CondemnedLauncher-x86_64.AppImage"
ARCH=x86_64 "$tool" "$app" "$out"
( cd "$launcher/dist" && sha256sum "$(basename "$out")" > "$(basename "$out").sha256" )
echo "built $out"
