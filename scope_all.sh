#!/system/bin/sh
# Enable Quest Advanced Settings in Vector and scope it to the home shell and every
# third-party package (so any OpenXR game gets the space tools; the library is inert in a
# process that never loads an OpenXR loader). Run as root on the headset; run again after
# installing a new game.
PKG=com.xastroboy.questadvancedsettings
CLI=/data/adb/lspd/cli
SCOPE="com.oculus.vrshell/0"
for p in $(pm list packages -3 | sed 's/^package://'); do
  [ "$p" = "$PKG" ] && continue
  [ "$p" = "com.xastroboy.vrshellaio" ] && continue
  SCOPE="$SCOPE $p/0"
done
$CLI modules enable $PKG
# shellcheck disable=SC2086
$CLI scope set $PKG $SCOPE | tail -1
