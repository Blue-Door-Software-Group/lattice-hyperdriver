# Hyperdriver client on macOS

Status: design, not started. This document covers the second client platform (PRD FR-C-02, release R5; ADR 0001 D12). It assumes the Linux client as it is on `main`.

## Goal

The same app on a Mac: the same panel, voice, safety and session behaviour, and the same protocol to the backend. Only the platform services differ. The Mac client is done when the desktop task set, ported to Mac apps, runs on it with the same checks as on Linux.

Target: macOS 14 (Sonoma) or later, Apple Silicon first. Every API below is available there, including the ScreenCaptureKit pieces this design relies on: app and window exclusion filters, `SCStreamConfiguration.showsCursor`, and per-frame dirty rects. Intel Macs need no separate code, only a second build.

## What is shared and what is new

Unchanged and portable today: the QUIC transport (OpenSSL 3.5), the session logic (`ClientSession`: confirmations, hand-back, reconnect, focus restore), the safety policy, the recorder, frame scaling and JPEG encoding, the microphone level decision (`MicLevel`), and the Qt panel.

New for macOS, one back end per platform service:

| Service | Linux today | macOS back end | Permission |
|---|---|---|---|
| Screen capture (`ScreenSource`) | ext-image-copy-capture, or the desktop portal | ScreenCaptureKit `SCStream` of the display, BGRA frames, cursor included. The filter excludes Hyperdriver's own windows, so the panel and overlay never reach the model and need no masks. | Screen Recording |
| Input injection (`InputSink`) | uinput virtual tablet and keyboard | `CGEventPost` from a private `CGEventSource`. Every event carries a marker in `kCGEventSourceUserData`. Text goes in with `CGEventKeyboardSetUnicodeString`. | Accessibility |
| User override, kill switch, push-to-talk (`InputMonitor`) | evdev | A listen-only `CGEventTap` that skips events carrying our marker. Modifier keys arrive as `kCGEventFlagsChanged`, so push-to-talk on a modifier (Right Option by default) is read from the flags. | Input Monitoring |
| Overlay | wlr-layer-shell, X11, or the XWayland helper | A borderless Qt window whose `NSWindow` is set to a high window level, `ignoresMouseEvents`, and joins all Spaces. ScreenCaptureKit excludes it. | none |
| Focus and window list (`FocusWatcher`) | wlr-foreign-toplevel | `NSWorkspace.frontmostApplication` for the focused app; `CGWindowListCopyWindowInfo` for window titles. Focus is restored with `NSRunningApplication.activate`. | Screen Recording (titles) |
| Microphone (`AudioSource`) | PipeWire | `AVAudioEngine` input node, converted to 16 kHz mono s16 with `AVAudioConverter` | Microphone |
| Microphone level (`SystemMicVolume`) | wpctl / pactl | CoreAudio: `kAudioDevicePropertyVolumeScalar` on the default input device's input scope | none |
| Computer description (`environment` in hello) | os-release, XDG desktop, xdg default apps | `sw_vers`; the default browser and the apps for text files and folders from Launch Services; "Keyboard shortcuts use Cmd" | none |
| Setup check | uinput, input group, capture | `CGPreflightScreenCaptureAccess`, `AXIsProcessTrusted`, `CGPreflightListenEventAccess`, and the microphone's `AVCaptureDevice` authorization status. Each missing item links to its System Settings pane (`x-apple.systempreferences:` URLs). | none |

Objective-C++ (`.mm`) is used only inside these back ends. Everything else stays C++20.

## Platform details that need care

- **Points and pixels.** ScreenCaptureKit delivers pixels, and `CGEvent` positions are in points. The 0–999 grid maps to the display's bounds in points (`CGDisplayBounds`), not to the frame size. On a Retina display these differ by a factor of two.
- **Telling our input from the user's.** The tap sees our own injected events. The marker in `kCGEventSourceUserData` is the primary check, and the source process ID is a second one. This replaces Linux's "skip our uinput devices".
- **Override latency.** The tap runs on its own thread with its own `CFRunLoop`, so an override can stop the next injection as it does on Linux (NFR-L-07 ≤ 20 ms).
- **Secure input.** While a password field has secure input enabled, the tap stops seeing keystrokes. The monitor detects this with `IsSecureEventInputEnabled`, and the agent holds input actions until it ends. This also covers sensitive-field detection on macOS.
- **Screen Recording re-prompts.** macOS 15 asks users from time to time whether an app may keep recording the screen. The client must handle a stream that stops (the `SCStream` delegate's error callback): it pauses the agent, says why in the panel, and resumes the stream when permission is back.
- **Permissions follow the code signature.** macOS ties each grant to the app's signature. With ad-hoc signing, a rebuild can drop the Screen Recording, Accessibility and Input Monitoring grants, so development needs a stable signing identity. Distribution needs Developer ID signing and notarisation.
- **Keys.** The model's key names (`ctrl`, `alt`, `super`, `enter`) map to macOS virtual key codes, with `cmd` and `super` both mapping to Command. Shortcuts are not rewritten: the computer description says Cmd, and the model uses the platform's shortcuts. Typing uses Unicode strings, so keyboard layouts do not matter.

## Build and packaging

- CMake with Ninja, Apple clang, Homebrew Qt 6, OpenSSL 3.5 and libjpeg-turbo. The Linux-only dependencies (Wayland, PipeWire, systemd, uinput) are compiled only on Linux.
- An app bundle (`MACOSX_BUNDLE`) whose `Info.plist` carries the usage strings: `NSMicrophoneUsageDescription`, plus the Screen Recording and Accessibility explanations shown during onboarding.
- `macdeployqt` bundles Qt. The bundle is signed with hardened runtime and the microphone entitlement, and notarised for distribution.

## Milestones

Each milestone ends at its gate before the next starts.

1. **Platform seams on Linux.** `InputSink`, `InputMonitor`, `FocusWatcher`, `AudioSource`, `SystemMicVolume` and the environment description become interfaces with factories. The Linux back ends sit behind them, and behaviour does not change.
   *Gate:* the Linux build, `policy_check`, `mic_level_check`, the scripted pause and hand-back tests, and the desktop task set give the same results as before.
2. **Watch only on a Mac.** The app bundle builds, onboarding asks for the permissions, and the setup check reports them. ScreenCaptureKit frames reach the backend, and the panel works.
   *Gate:* a watch-only session from the Mac. The backend's recorded frames are correct, the panel and overlay are absent from them, and the agent describes the screen correctly.
3. **Input on a Mac.** Event injection, and the event tap for override, Escape twice and push-to-talk, with point/pixel mapping.
   *Gate:* the pause, hand-back and stop scripted tests ported to macOS, driven by a second event source that stands in for the user. Click accuracy is checked across the whole Retina display.
4. **Voice, overlay and focus.** `AVAudioEngine` microphone, automatic microphone level through CoreAudio, overlay window, focus watcher and window deny list, secure-input hold, the computer description, and recovery when Screen Recording permission is withdrawn.
   *Gate:* voice instructions recorded on the Mac transcribe correctly. An override during a confirmation behaves as on Linux.
5. **Desktop task set on macOS.** The same ten tasks on Mac apps: Safari or Chrome, Finder, Terminal, TextEdit. Checks use window titles (through the focus watcher's window list) and files. The voice recordings are the same takes.
   *Gate:* a baseline with the same per-task reading as on Linux.

## Open questions

- Signing identity for development and distribution (Developer ID). This decides whether permission grants survive rebuilds.
- The default push-to-talk key on macOS: Right Option, or Fn/Globe, which macOS reserves for its own dictation and emoji by default.
- Whether the panel should also live in the menu bar on macOS (an `NSStatusItem`) as well as the docked window.
