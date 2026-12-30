<!-- SPDX-License-Identifier: GPL-2.0-only -->

# snajpagent on iPhone and iPad

This experimental app runs the session engine on the device. It needs iOS or
iPadOS 16 or later and a network connection to your provider. Use the Simulator
build on an Apple Silicon Mac. A physical device requires a signed build.

[Start a conversation](#start-a-conversation) · [iPad layout](#work-on-ipad) ·
[Files](#work-with-files) · [Build and install](#build-and-install)

Use the app controls below for the on-device session. For a terminal session
running on a computer, use the [terminal guide](../DOCUMENTATION.md) instead.

## Start a conversation

1. Open **snajpagent** and tap **Set up a provider**. Enter the HTTPS base URL
   for your Responses-compatible provider (including `/v1` where required).
   Enter the full model ID and API key. Tap **Save**. Correct any errors in the same form. The app writes a private
   `~/.snajpagent/config.ini` with the key. Use **… → Import config.ini…**
   instead for a trusted UTF-8 configuration up to 64 KiB. Provider settings
   determine who receives prompts, tool results and context.
2. Tap **+**, enter an optional session name and tap **Create**. Once
   connected, tap **Edit**, type your prompt and press **Enter**. Press **Esc**
   to return to NORMAL mode. For example, tap **Esc**, then **:**, type
   `help` and tap **Enter**. Swipe the row beside **Ctrl** for **Tab**, arrows,
   **Home**, **End**, **Del**, **PgUp**, **PgDn** and **⇧Tab**. **Esc** and
   **Ctrl** stay in reach. Tap **Esc** to cancel and reset the row.
   Tap **Ctrl**, then **c** to interrupt. Use the keyboard button to hide or
   show the software keyboard.
3. Tap a tab to focus it or use the list at top left to switch tabs.
   A mint outline marks the active pane in a split layout. Open
   **… → All sessions** to browse sessions. Select with the arrows and
   **Enter**. Swipe the terminal to scroll. Where copying is enabled,
   press and hold, drag across text and release to copy. **… → Paste**
   sends text as a bracketed paste. **Larger text** and **Smaller text**
   change the cell size.
4. Use **… → Save & stop** before leaving. This interrupts active work,
   even in a hidden tab. Open **Start terminal** or relaunch the app to
   restore the workspace. Select the saved transcript and choose
   **… → Resume session** to continue it. The app omits desktop shell commands
   for resuming sessions. To change to a different live
   session, save and stop first. A fresh workspace keeps saved sessions.

The app runs one live session at a time. iOS can suspend networking or end the
process when you switch apps. Keep it open for work that needs to finish.
The iOS build supports text conversations, history and file tools. It omits
local subprocesses, shell commands, PTYs, helper-based remote commands,
voice, PDF rendering, video and office conversion. Use a desktop build for
those workflows. The setup form accepts API keys; it has no device-code login.

## Work on iPad

Wide windows show a **Workspace** sidebar with each open window and its
status. Tap a row to focus it, or **All sessions** to browse saved work.
The sidebar button switches between the list and a strip of tabs. When the
window narrows, tabs appear automatically.

With multiple windows, choose **Expand pane** in the top bar to read one
pane at full width. Switch to another row to read it in the same space.
**Show splits** brings back the layout. The terminal needs at least 600
points of width and 12 rows to show splits. Dismiss the keyboard for more
room. Expanding a pane leaves the live session running.

## Work with files

- **… → Import file…** copies a regular file to `~/work/import-NAME`.
  Sessions start at the app's home directory. For example, after importing
  `notes.txt`, ask the agent to read `work/import-notes.txt` and save a summary
  as `work/summary.txt`. Choose a different name if the destination exists.
- **… → Export file…** lists visible regular files directly under `~/work`.
  Tap the file and choose its destination in Files. Export important work
  before uninstalling. The app excludes its workspace from device backups.
- **… → Provider…** replaces the entire configuration. Save and stop to
  import another configuration or **Remove config.ini**. Removing it leaves
  conversations and work files in place. Keep your original file private.
  The engine and its file tools share the app's filesystem permissions.

If the workspace fails to open, check the URL, model and configuration, or
use **… → Fresh workspace**. A saved session may still select its previous
provider and model. Keep the matching provider definition or start a new
session to use different defaults.

## Build and install

Use a full Git checkout with tags, Xcode with the iOS SDK, CMake, Make and
Python 3 on an Apple Silicon Mac. Run from the repository root. The build
verifies downloads, compiles static libraries and generates
`ios/snajpagent.xcodeproj` for the selected SDK. Regenerate it when changing
SDKs or updating the engine. Keep signing settings outside the repository.

```sh
ios/build.sh iphonesimulator
python3 -B tests/ios_simulator.py
```

The UI test creates and deletes fresh iPhone and iPad simulators. It uses a synthetic
key and a local provider on `127.0.0.1:28463`. It checks setup, a prompt,
Save & stop, a relaunch and a streamed reply during a keyboard resize. The Xcode test result is under
`build/ios/iphonesimulator/`. Move the previous `Phone.xcresult` and `Pad.xcresult` before
repeating the test.

The **iOS development** workflow builds both SDKs without private credentials.
Unpack the workflow artifact, then verify the inner zip with
`shasum -a 256 -c SHA256SUMS`. To try the Simulator build on a booted
simulator of your choice, run these commands from the extracted directory:

```sh
ditto -x -k snajpagent-iphonesimulator.zip .
xcrun simctl install booted snajpagent.app
xcrun simctl launch booted org.snajpagent.terminal
```

`ios/build.sh iphoneos` builds the **unsigned** ARM64 device bundle.
For a development install, sign into Xcode with your Apple Developer account,
run that build, then open the generated project. In **Signing & Capabilities**
choose your development team and automatic signing. Select your registered
device and run the **snajpagent** scheme. Use an available bundle identifier
if your team cannot register the default. Changing the identifier creates a
separate app container. For a team with provisioning already set up, run
`IOS_TEAM=YOUR_TEAM_ID ios/build.sh iphoneos` locally. This allows Xcode to
update provisioning and checks the resulting signature. Keep the resulting
signed bundle and embedded profile private. The unsigned zip cannot be
installed on a phone. These are development builds; there is no store upload.
