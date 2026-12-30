<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent on Android

Use **snajpagent.apk** for a window with tabs, voice and a background
service. Use **snajpagent-android-arm64** for a shell. Both contain the same
Android executable and keep separate state. These development builds target
Android 9 or later on ARM64 (`arm64-v8a`). The Linux AArch64 download can print
its version on Android and still fail to start a workspace.

- **App:** [start](#start-the-app), [settings](#settings), [tabs and files](#work-with-tabs-and-files),
  [tablet layouts](#work-on-a-tablet), [background sessions](#keep-a-session-running).
- **Shell:** [run the CLI](#run-the-cli), then try the [session controls](../DOCUMENTATION.md#where-do-i-type).
- **Development:** [troubleshoot](#troubleshooting), [build](#build-from-source),
  [test on an emulator](#test-on-an-emulator).

## Start the app

1. Verify the checksums in the build directory. On your development device,
   install the test APK with `adb install -r snajpagent.apk`. Open **snajpagent**
   and allow notifications so you can return to the terminal or stop it.
2. Tap **Set up a provider**. Choose a provider and enter the model ID for
   new sessions. Use the complete ID, including any `vendor/` prefix. Log in
   with an API key, a Codex access token or a device code. For device login,
   open the browser from the code screen, approve the code, then return to
   the app. **Cancel** stops the pending request.
3. Tap **Done**, then **+**. Give the session an optional name and tap
   **Create**. Tap the terminal, type a prompt and press **Enter**. Use **Esc**
   to leave INSERT mode.

### Settings

Open **⋮ → Settings**. **Text size** changes the terminal font immediately.

- **Providers** lists each provider and the default model. Tap a provider
  to set its default model for new sessions, log in or log out. **Log out**
  removes the stored login on this device. Stop existing sessions that may
  retain access. Manage credentials marked `config.ini` in the source file.
- **Voice settings** selects a separate realtime provider or uses the session
  provider. Leave the model and voice blank for the provider defaults.
- **Import config.ini…** replaces the private `~/.snajpagent/config.ini`
  with a trusted UTF-8 file (up to 64 KiB). Use this for advanced settings
  or as an alternative to first login.
- **Reload configuration** runs `/configure` in the current attached session.
  Stop voice before reloading. Use `/model` to change the current model.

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

### Work on a tablet

Wide windows show a **Workspace** sidebar. Tap a row to focus a window.
The row shows its connection, work or voice status. **All sessions** opens
the session picker. Hide the sidebar to use tabs and give the terminal
more space. Narrow windows switch to tabs automatically.

With more than one window, use **Expand pane** in the top bar to see one
pane at full width. If a new pane would have fewer than 25 columns, it
opens at full width automatically. Switch between windows, then choose
**Show splits** to return to the layout. The split tree stays intact and
voice stays with its original session. Dismiss the keyboard for more rows.

### Work with tabs and files

- Scroll the tab strip and tap a tab to switch windows. Tap the list at
  top left to switch between open sessions. In larger lists, type any part
  of a name in **Find session**. Tap a match or press Enter when only one remains.
  **All sessions** opens the workspace picker for saved sessions. **New tab**
  in the menu opens another picker. **+** starts a new session (`:new`).
- Use `:sp` or `:vsp` for splits. The app displays one window at a time until
  the terminal is at least 600 dp wide and 12 rows high. Resize or hide the
  keyboard to see the split layout. **Close tab** hides a session. The agent
  keeps running until you stop it. Use **All sessions** to reopen it.
- Tap **Edit** to start typing a prompt, even from NORMAL mode. Tap **Enter**
  to send or **Esc** to return to NORMAL. The keyboard button shows or hides
  the keyboard without changing modes. **Esc** and **Ctrl** stay in reach.
- To run a Vim command, tap **Esc**, then **:**, type `help` and tap **Enter**.
  Swipe the row beside **Ctrl** for **Tab**, arrows, **Home**, **End**, **Del**,
  **PgUp**, **PgDn** and **⇧Tab**. Tap **Esc** to cancel and reset the row.
- Tap to focus, swipe to scroll, and hold and drag to copy visible text
  unless `[terminal] clipboard = off`. Use **⋮ → Paste** for text. **Ctrl**
  applies to the next key in this window. The shortcut row scrolls on narrow
  screens. Screen readers can read visible terminal text when copying is on.
- Choose **⋮ → Import file…** to copy a document into `~/work` with an
  `import-` prefix. Ask the agent to read the copy and write its result
  directly in `~/work`. Choose **⋮ → Export file…**, select a regular file,
  then choose its destination. Changes to a copy leave the original intact.
- For a browser mirror, use `:web on 0`, then `:web link`. Protect the link
  like a password. Use `:web off` to stop sharing. The app starts with the
  listener off. Use the CLI for `:classic`.

### Keep a session running

Press **Home**. The foreground service owns the workspace while the window
is hidden. Tap the notification to return. Android can suspend networking or
kill the process. The service does not start at boot or after a force stop.

In an attached session, tap the microphone icon in the top bar.
Grant microphone permission when prompted. Voice sends microphone audio and
coding context to the configured provider. The bar shows the session name
and the microphone state. Switch tabs to inspect other sessions. Tap the
name to return. **Mute**, **Unmute** and **Voice off** act on the voice
session and leave drafts intact. Capture can continue after Home; use
**Voice off** in the notification to stop it. These controls use the same
`/voice on`, `/voice mute`, `/voice unmute` and `/voice off` commands as the CLI.

Use `:wqa` to save and stop when idle. **Save & stop** in the menu or
notification interrupts active work (`:wqa!`), including sessions hidden
with **Close tab**. `:qa` detaches and ends the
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

- **Microphone denied:** allow microphone access for snajpagent in Android
  settings, return to the session and tap the microphone icon.
- **No model or missing key:** check **Settings → Providers** and the model ID. A reference such as `${OPENAI_API_KEY}` needs that variable in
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

The test uses local Responses and realtime fixtures and a synthetic key.
It checks login, logout, settings, PDF rendering, shortcut sizes, streamed output,
the keyboard, file transfers,
background commands, voice controls and session switching. It grants test
permissions, resizes the display, forces Doze and force-stops the app. It
captures screenshots under `build/android/screens`, then resets the display
and removes its files and APK. The provider screen blocks screenshots.

Silent emulator input tests audio transport. Check echo, routing, listening
quality and extended background operation on hardware.
