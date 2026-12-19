# wp81Beacon

Windows Phone 8.1 DirectX app started by wp81Agent for the `beacon` command (see `..\README.md`, phase 5).

At the start of every minute, from its launch or its resume: 3 s of black/white flashes (2.5 per second), two-tone siren (1900 / 2700 Hz, XAudio2) and
vibration (`VibrationDevice`). In between, a black screen that says how to stop it: close the app in the task switcher. It keeps the
screen on (`DisplayRequest`) and has no button. It never ends by itself: wp81Agent closes it at the end of the window.

The app doesn't set the volume or the brightness of the phone; wp81Agent does.

## Build

```
cd wp81Beacon
cmake --preset arm32-windows
cmake --build build        # build/wp81Beacon_1.0.0.0_ARM.appx (unsigned), validated with checkappx.py
```

Same toolchain as wp81LlvmDxTest (clang-cl + lld-link, plain C++ + WRL, packaging with `tools/makeappx.py`); its README explains the
build flags and the differences from a Visual Studio project. This app has no shader: it only clears the screen and draws text.

Package identity: `bbde7f34-9d27-4c2e-a5b2-44887ea436c3` (also in `wp81Agent/src/beacon.cpp`).
Log: `C:\Data\Users\DefApps\APPDATA\Local\Packages\bbde7f34-..._fkkem3zpb3x42\LocalState\log.txt`.

## Install

```
gette_fr/tools/send-install.sh <id> appx wp81Beacon_1.0.0.0_ARM.appx wp81Beacon
```
