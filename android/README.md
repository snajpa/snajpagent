<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent on Android

Use **snajpagent.apk** for a window with tabs, voice and a background
service. Use **snajpagent-android-arm64** for a shell. Both contain the same
Android executable and keep separate state. These development builds target
Android 9 or later on ARM64 (`arm64-v8a`). The Linux AArch64 download can print
its version on Android and still fail to start a workspace.

## Start the app

1. Verify the checksums in the build directory. On your development device,
   install the test APK with `adb install -r snajpagent.apk`. Open **snajpagent**
   and allow notifications so you can return to the terminal or stop it.
2. Tap **Set up a provider** and choose a trusted `config.ini` in the Android
   picker. The app copies it into private storage as `~/.snajpagent/config.ini`.
   See the example below. To change it later, use **⋮ → Import config.ini…**
   and run `/configure` in open sessions.
3. Choose **⋮ → New session**, or tap the terminal and enter `:new orbit`.
   Type a prompt and press **Enter**. Use **Esc** to leave INSERT mode.

Example for a Responses-compatible provider. Replace the URL, model and key
with your own values. The app has its own environment, independent of the
ADB or terminal shell. Keep the original file private. Imported settings can
run commands and select the endpoint that receives your data.

```ini
[agent]
provider = example
model = your-model

[provider example]
base_url = https://provider.example/v1
api_key = "your-key"
```

### Work with tabs and files

- Tap **+** for another session picker. Tap a tab to switch windows. Use
  `:sp` or `:vsp` for splits. The app displays one window at a time until
  the terminal is at least 600 dp wide and 12 rows high. Resize or hide the
  keyboard to see the split layout. **Close tab** keeps the agent running.
- Tap to focus, swipe to scroll, and hold and drag to copy visible text
  unless `[terminal] clipboard = off`. Use **⋮ → Paste** for text. **Ctrl**
  applies to the next key. The shortcut row scrolls on narrow screens.
- Choose **⋮ → Import file…** to copy a document into `~/work` with an
  `import-` prefix. Ask the agent to read the copy and write its result
  directly in `~/work`. Choose **⋮ → Export file…**, select a regular file,
  then choose its destination. Changes to a copy leave the original intact.
- For a browser mirror, use `:web on 0`, then `:web link`. Protect the link
  like a password. Use `:web off` to stop sharing. The app starts with the
  listener off. Use the CLI for `:classic` and interactive provider login.

### Keep a session running

Press **Home**. The foreground service owns the workspace while the window
is hidden. Tap the notification to return. Android can suspend networking or
kill the process. The service does not start at boot or after a force stop.

For voice, configure a realtime provider in `[audio]`. While the app is visible,
choose **⋮ → Microphone…** and grant access. Start `/voice on` in a session.
Capture can continue after Home. Use `/voice mute`, `/voice unmute` and
`/voice off`. The notification's microphone label indicates that the service
can use the microphone. Check `/voice` for the session state. Enable the
microphone again after restarting the service.

Use `:wqa` to save and stop when idle. **Save & stop** in the menu or
notification interrupts active work (`:wqa!`). `:qa` detaches and ends the
foreground service. Choose **Start terminal** to reopen the saved workspace.

## Run the CLI

Use private storage where your Android shell can execute programs. Set `HOME`
and `TMPDIR` to writable private directories. For a disposable ARM64 emulator
with ADB, run these commands from the directory containing the executable:

```sh
adb shell 'mkdir -m 700 /data/local/tmp/snajpagent-home'
adb push snajpagent-android-arm64 /data/local/tmp/snajpagent-home/snajpagent
adb shell -t 'cd /data/local/tmp/snajpagent-home && chmod 700 snajpagent && export HOME=$PWD TMPDIR=$PWD TERM=xterm-256color && ./snajpagent vm'
```

Use `:qa` to exit. Replace `./snajpagent vm` with `./snajpagent` for a
single session and terminal setup. Other ADB clients share the shell UID;
keep personal credentials out of this example. The CLI inherits its host's
permissions and lifetime. For microphone permission and background execution,
use the app.

## Troubleshooting

- **No model or missing key:** check the imported provider name, model and
  credential. A reference such as `${OPENAI_API_KEY}` needs that variable in
  the app process. Import the corrected settings and start a new session.
- **A command is missing:** the shell is `/system/bin/sh`. Tools run with
  the caller's permissions, installed programs and accessible paths. The APK
  cannot use another app's private tools or home directory. Use the picker to
  transfer files. Export important results before uninstalling.
- **Office rendering:** the builds include images, PDF and FFmpeg media
  support. They retain the Office command interface but supply no LibreOffice
  runtime. Convert Office documents to PDF before importing them. Use a
  provider for speech recognition; the local Rust recognizer is absent.

## Build from source

From a clean Git checkout with tags, use Nix on x86-64 Linux. Review the
Android SDK terms first. Set the license variable only if you accept them:

```sh
NIXPKGS_ACCEPT_ANDROID_SDK_LICENSE=1 make android-arm64
cp build/matrix/android-arm64/bin/snajpagent snajpagent-android-arm64
```

For the APK, install a JDK (tested with 21), `zip`, Android SDK Platform 36
and Build Tools 36.0.0. Set `ANDROID_HOME` to the SDK root. From the same
revision on Linux or macOS, run:

```sh
android/build.sh ./snajpagent-android-arm64
```

Alternatively run `NIXPKGS_ACCEPT_ANDROID_SDK_LICENSE=1 make android-apk` on
Linux for both steps. The script verifies `build/android/snajpagent.apk` and
uses a local **test** key at `${ANDROID_USER_HOME:-$HOME/.android}/snajpagent-test.p12`.
Keep that key private and reuse it for test upgrades. These builds have no
self-updater or production signing identity.

## Test on an emulator

Use an empty, disposable Pixel 6 AVD with the ARM64 Google APIs Android 16
image, English keyboard, 1080 × 2400 pixels and density 420. Start it with
`-no-audio` to exclude host audio. For example, on an ARM64 Mac:

```sh
avdmanager create avd -n Agent -k 'system-images;android-36;google_apis;arm64-v8a' -d pixel_6
emulator -avd Agent -port 5582 -no-window -no-snapshot -no-audio -gpu swiftshader
```

After boot, run this from another shell with `adb` on `PATH`:

```sh
python3 -B tests/test_android.py --disposable-avd-no-audio emulator-5582 \
    --cli ./snajpagent-android-arm64 --apk build/android/snajpagent.apk
```

The test uses local Responses and realtime fixtures, renders a PDF with
system fonts, grants test permissions,
resizes the display, captures screenshots under `build/android/screens`, then
removes its files and APK and resets the display. It checks audio transport
and controls with silent input. Listening quality, echo and power behavior
need separate checks on hardware.
