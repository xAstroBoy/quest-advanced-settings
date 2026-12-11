# Quest Advanced Settings

OpenVR Advanced Settings for Meta Quest, plus a root-powered system control panel, as a Vector
(LSPosed-API) module with its own in-headset app. It is separate from
[VrShell AIO](https://github.com/xAstroBoy/vrshell-aio-patcher): this module is about every
OpenXR game and the whole headset; VrShell AIO is only the Quest Home patcher and the SystemUX
dock fixes.

Package `com.xastroboy.questadvancedsettings`, native library `libquest_as.so`.
Website: <https://xastroboy.github.io/quest-advanced-settings/>

## Install

1. Root (Magisk) and the [Vector](https://github.com/JingMatrix/Vector) framework on the headset.
2. Install `QuestAdvancedSettings.apk` from [Releases](../../releases).
3. In Vector, enable the module and scope it to `com.oculus.vrshell` and every game you want it in
   (or run `scope_all.sh` as root, which scopes the shell plus every installed third-party app).
4. Allow the app in Magisk the first time it asks for root (the System pages need it).
5. Restart Quest Home (`am force-stop com.oculus.vrshell`); a game picks the module up at its next launch.

## What it does

| Page | Features |
| --- | --- |
| Height & offset | master switch, **live real height** and **height in game** (type the height you want, or step it), height offset with − / + steps, fix floor, height toggle (button + offset), play-space offset X / Z, rotation |
| Drag & turn | space drag (two bindings, scale), space turn (two bindings), snap turn left / right and angle, reset position |
| Fling & gravity | fling on drag release, fling strength, friction, gravity, gravity strength |
| Video | brightness and red / green / blue gain (live), render size, refresh rate, swap interval, foveation, CPU / GPU level |
| Audio | headset volume, microphone mute, push-to-talk button |
| Chaperone | proximity warning distance (beep), boundary pause |
| Memory | RAM / swap use, biggest apps with Kill, **RAM optimizer** (now or automatically below a free-RAM limit, also after a reboot), **Block background apps**, per-app Auto-stop and Keep |
| Apps | every installed app, system ones included: stop, disable / enable, clear cache, clear data |
| Device | **battery health** per gauge (capacity vs design, cycles, voltage, current, temperature), charger wattage, temperatures, CPU / GPU clocks, storage, uptime |
| Power | restart Quest Home or the system menu, reboot, recovery, bootloader, power off |
| Profiles | five slots that save and load every space setting |
| Statistics | per running app: hook state, head distance moved, turns, fastest hand speed |

Bindings are one controller input each: trigger, grip, X/A, Y/B or stick click, per hand.
Numbers are typed into plain numeric boxes; the app imposes no range. Anything that cannot be
undone in one tap (clear data, disabling a system app, reboot, power off) asks for a second tap.

The space pages apply in games. Quest Home itself is never moved: its pointer hit-test does not
follow the transformed poses, so its panels would be drawn in one place and clickable in another.

Not available on Quest: the SteamVR-only pages of OpenVR Advanced Settings (SteamVR chaperone
profiles, desktop keyboard and media utilities). Apps that use the old VrApi instead of
OpenXR are not affected by the space pages.

## How it works

- `Entry.java` is loaded by the Vector framework into every scoped process. It loads the
  native library, applies the saved `xr.*` settings and listens for live changes
  (`…questadvancedsettings.XR` broadcast).
- `jni/xrspace.cpp` hooks the OpenXR loader: its exported functions (native apps such as the
  shell), the pointers `xrGetInstanceProcAddr` hands out (Unity, Unreal), and the runtime's own
  lookup. Poses the app reads are transformed by `game = Ry(yaw) * real + offset`, the layers
  it submits are transformed back, and a small action set is added next to the app's own to
  read the bound buttons.
- Video properties (`debug.oculus.*`) and the microphone can only be switched from the home
  shell's process, so the copy of the module running there does it on request
  (`…SYS` and `…MIC` broadcasts) and re-applies saved properties at each shell start.
- Colour gain uses `XR_KHR_composition_layer_color_scale_bias`, which the module adds to the
  extension list when the app creates its OpenXR instance.

No socket, no network permission; nothing on disk is patched.

## Build and install

Requires the Android SDK (build-tools 37, platform 34), NDK 27 and a JDK. Paths are taken
from `ANDROID_SDK_ROOT` / `ANDROID_NDK_HOME` (default `C:/Android`).

```sh
bash build.sh            # build QuestAdvancedSettings.apk
bash build.sh install    # build, install, enable in Vector, set the scope, restart the shell
```

Do not export `MSYS_NO_PATHCONV` before running the script. Check that the install step prints
`Success`; if it does not, run `adb install -r QuestAdvancedSettings.apk` and then
`scope_all.sh` on the headset as root.

The scope is the home shell plus every third-party package. Run `build.sh install` (or
`scope_all.sh`) again after installing a new game. A game picks the module up at its next
launch; the shell picks it up when it restarts.

## Checking it without wearing the headset

```sh
A=com.xastroboy.questadvancedsettings
am broadcast -a $A.XR --ez status true          # every hooked app logs its state
logcat -d | grep "QuestAS:"                     # … session=1 offset=x,y,z yaw=… colour=1
am broadcast -a $A.XR --es name height --ef value 0.3
am broadcast -a $A.XR --es name sim --ef value 3   # self-test, see below
```

`sim` is a bitmask for the self-test: 1 a synthetic left hand moving along +X at 0.5 m/s,
2 drag held, 4 snap-left held, 8 turn held, 16 height toggle held, 32 push-to-talk held,
64 pretend the head is at the boundary. Set it back to 0 and send `reset 1` afterwards.

The panel also accepts scripted launches: `am start -n $A/.Panel --es xr_name height --ef
xr_value 0.25`, `--ei profile_save 2`, `--ei profile_load 2` (force-stop the panel between
launches so the extras are delivered).
