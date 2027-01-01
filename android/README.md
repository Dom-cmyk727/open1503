# Open1503 for Android

An Android app around the Open1503 engine. It contains no original game files: the setup screen
copies them from your own Anno 1503 installation (GOG, or Steam History Edition).

Status: builds and packages; not yet tried on a device.

## Build

Needs JDK 17+ (`JAVA_HOME`), CMake, Ninja and the Android SDK (`ANDROID_HOME`) with
`platforms/android-35`, `build-tools/35.0.0` and `ndk/28.2.13676358`.

    ./android/build.sh                 # arm64-v8a
    ABI=x86_64 ./android/build.sh      # emulator
    JOBS=2 ./android/build.sh          # fewer parallel compilers

The APK is written to `android/app/build/outputs/apk/debug/app-debug.apk`. It needs Android 10.

## Controls

| Touch | Action |
|---|---|
| Tap | Click; while placing a building, move its preview |
| Drag | Pan the map; draw roads, fields and houses; move a building preview |
| Long press on the map | Right click: order, cancel |
| Long press on the interface | Explain the icon under the finger |
| Two fingers | Zoom and pan |
| Back | Esc |

Buttons on the left: turn the map, select units with a box, next ship, land/board, market house.
Top left, in one row: statistics, pause, the playing time with the speed (a tap changes it: 1x, 2x,
4x, 8x in turn), and the frame rate, which opens the graphics options. While a building is dragged, its preview
stays above the finger.

While a tool is active: cancel, rotate, place. Demolition is only marked by a tap or a drag; the
place button carries it out, cancel removes the mark.

## Saving and battery

"Continue" in the main menu loads the newest save.

Menus and panels are enlarged to finger size, as far as the screen has room for their layout
(`view_zoom` in `src/ui/src/screens.cpp`). Long lists of saves scroll by dragging.

Single-player games are saved as `Autosave` when leaving the app and after every five minutes of
play; `Autosave 2` and `Autosave 3` are the two five-minute saves before.

The controls page of the in-game menu begins with the gestures; it opens by itself over the first game.
The finger feels a long press, a building placed or refused and a demolition; the audio page switches
this off (it is not offered on devices that cannot vibrate, and follows Android's own touch feedback
setting). A call silences the game, a spoken message lowers it, and while another app plays music the
game leaves out its own until one returns to it without that music (`AudioFocus` in
`src/app/include/anno/app/audio.hpp`).

While typing, Android moves the picture up until the text field is above the keyboard: the engine names
the place with `SDL_SetTextInputArea`.

"Manage saves" on the start screen copies saves out of the app and into it: Android hides the
app's folder from file managers, and removing the app deletes it. One save is exported to a file,
several to a folder; "Share" hands them to another app. An import never replaces a save: a taken name
gets a number, and `Autosave` or `QuickSave`, which the game overwrites, becomes `Import_...`. Saves
hold the full paths of their map files; the engine looks these up in its own installation
(`installed_map_file`), so saves also move between a PC and Android. Deleting asks first, for several saves twice.

Options, page Water / Gfx: frame limit (off, 60, battery saver: 60 and 30 after ten seconds without a touch, 30) and resolution (100, 75, 60, 50 %). At first start
the limit is 60, the resolution 75 % on tablets with more than 1200 lines and phones with more
than 1080, and the coastal wave simulation is off on phones. The enhanced water is off (10 instead of 33 frames on a
Maleoon 920C); the choice is saved. The interface keeps its size at every resolution, as far as its
layout fits; the map shows a smaller part at a lower one.
The limits follow the display: while it runs at 90 Hz (on Huawei tablets with every touch), 60 becomes 90,
and 45 with the battery saver, as 60 pictures a second come unevenly there.

With "Log Drawing Times" on (off by default), the log (`files/logs/game.log`) has a line `gpu passes:` with the GPU time of each drawing step, once
for every resolution and zoom; the interface counts to `objects`, or to `resample` where there is one, and
`ground` is 0 when it is drawn together with the sea.
Every 20 seconds a line `[perf]` has the CPU side: frame times, `work` (without waiting for the
display or the frame limit), and each stage as average/longest in ms.

Paused and without input for a second, the game draws ten frames a second (not in multiplayer).

## How it fits together

- `app/src/main/java/org/open1503/android/SetupActivity.java` imports the game files.
- `SavesActivity.java` imports and exports saves; `SharedFiles.java` hands them and the error report to
  other apps.
- `GameActivity.java` starts the engine and shows the buttons. The engine sends it a bit mask
  (`SDL_SendAndroidMessage`); each button sends a key the engine handles.
- `src/app/src/touch_input.hpp` turns fingers into mouse events; tests in
  `src/app/tests/touch_input_test.cpp`.
- Finger test with real game files, on a PC: `OPEN1503_TOUCH_SMOKE=1 OPEN1503_GAME_DIR=<game>
  XDG_DATA_HOME=<empty folder> open1503 --headless --interactive-smoke <output folder>`.
  A higher `OPEN1503_TOUCH_SMOKE`, such as 2.75, stands for the pixel density of a phone.
- Logs: `adb logcat -s open1503`. The start screen can also share them as an error report; after a
  crash it says so. `src/app/src/crash_log.hpp` writes the log and, on a crash, the call stack. To
  name its `libmain.so+0x...` entries, use the library `build.sh` keeps for each version:
  `llvm-symbolizer --obj=build/libmain-arm64-v8a-<versionCode>.so 0x...`.

`app/src/main/java/org/libsdl/app/` is copied unchanged from SDL 3.4.18 and must match the SDL
version in the top-level `CMakeLists.txt`.
