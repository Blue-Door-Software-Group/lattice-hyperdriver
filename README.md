# Lattice Hyperdriver client

The desktop client of Lattice Hyperdriver: it shows the agent the screen and executes its mouse and keyboard
actions. The backend (`lattice_hyperdriver`) runs in [Lattice](https://github.com/Blue-Door-Software-Group/lattice).

Status: R2 (client), R3 (voice) and R4 safety rules built; see the open pull requests.

- `hyperdriver`: the desktop app. At the top centre of the screen, a rocket badge ringed in the agent's state colour
  (green listening, amber working) with a status pill under it: **Talk** starts listening; while listening or
  working the pill's stop button stops listening, or stops the agent's task (it stays connected). The badge's menu
  types an instruction, carries on, sets watch only, and opens the settings and the **Advanced panel** (docked
  bottom-right: connection, instruction field, activity log). What the agent says streams into a caption under the
  badge and fades after a few seconds; ask the agent to change its colours, size or place ("make your captions red
  and very big") and it does, and the style is kept. Questions before an action appear as a card under the badge
  with Allow / Deny. On wlroots compositors (labwc, sway) and KDE all of these are layer-shell surfaces, blanked out
  of the frames the agent sees, and the agent's clicks on them are refused. Settings (backend host, certificate
  fingerprint, token, screen) live in `~/.config/lattice-hyperdriver/client.json`.
- Overlay (`--overlay auto|layer|x11|helper|none`): a layer-shell surface on wlroots compositors and KDE; an X11
  override-redirect window in an X11 session; on GNOME Wayland (no layer-shell) a helper process, this same binary
  on Qt's xcb backend under XWayland; with none of these, the panel alone. The badge needs a place it controls
  (layer shell, X11, macOS); with the helper or no overlay the Advanced panel is the UI.
- `hyperdriver-cli`: the same client without UI (stdin lines are instructions; `--mic` streams the microphone,
  `--audio-file F.wav` plays a 16 kHz mono WAV as the microphone for tests).
- Voice: **push to talk** by default: hold Right Ctrl (Settings → Voice; CLI `--ptt rightctrl`) and speak; the key
  is not counted as taking control. **Talk** (the **Mic** button in the Advanced panel) keeps listening until turned off. Either way the default
  PipeWire microphone (16 kHz mono) goes to the backend, which transcribes it (sherpa-onnx); a rough transcript is shown
  live, and when you finish a sentence the backend's accurate final pass (`--asr-final`) replaces it and the agent
  acts.
- Where typing went: each `type` result tells the agent which field had the keyboard focus ("typed into text field
  'Search'"), read from the accessibility API (Linux: AT-SPI, which needs `at-spi2-core`, standard on Ubuntu; macOS:
  the Accessibility permission). It is kept ready in the background and never delays an action; when unknown, the
  result just says nothing.
- Microphone level: between sentences the client turns the system's microphone volume down when your voice clipped
  and up when it was too quiet (Settings → Voice; CLI `--no-auto-mic-level`), through WirePlumber's `wpctl` or
  `pactl`. Clipping cannot be fixed after the fact, so the level changes at the source; each change is logged.
- Safety (Settings → Safety; CLI flags in `src/app/cli.cpp`):
  - **Ask me before**: typing, sending (Enter), deleting, keyboard shortcuts, or every action (default: deleting only). A card under the badge (and the Advanced panel) shows
    the action with Allow / Deny. The backend also holds some actions for approval itself, such as card numbers,
    secrets, destructive shell commands and session keys like super+L. A question nobody answers is declined after
    60 s.
  - **Never act in windows**: actions are refused while a window whose app id or title contains one of these has
    focus. This needs a compositor that says which window has focus (wlr-foreign-toplevel-management: labwc, sway,
    Wayfire); elsewhere the client warns that it cannot enforce the list.
  - Limits: actions per second and characters per typing action; anything over them is dropped and reported.
  - The agent's keys never reach the client itself. The typing card and the panel take the keyboard only while you
    type an instruction, and the agent pauses meanwhile. The agent's clicks never land on the client's own controls.
- Recording (Settings → Privacy; CLI `--no-record`, `--record-dir`, `--retention-days`): every session is recorded on
  this computer by default, for diagnostics. That covers every frame exactly as sent, plus one JSON line per event
  (instructions, actions and their results, confirmations, overrides, transcripts, screen changes), under
  `~/.local/share/lattice-hyperdriver/recordings/<date-time>/`. Sessions older than the retention period (7 days by
  default) are deleted when a new one starts.
- Privacy masks (Settings → Privacy; CLI `--mask X,Y,W,H`): screen regions blanked before a frame is encoded, so they
  are never sent or recorded.
- `reaction_bench`: the end-to-end latency benchmark (red squares; paint to injected click).
- Test tools: `policy_check` (unit checks of the client's action policy), `focus_probe` (prints the focused window),
  `click_at` (clicks the UI for click-through tests), `fake_user` and `crash_press` (override and fault injection).

## Requirements (Debian 13 / Raspberry Pi OS, Ubuntu with a wlroots compositor)

```bash
sudo apt install build-essential cmake ninja-build pkg-config libwayland-dev wayland-protocols \
  libturbojpeg0-dev libssl-dev nlohmann-json3-dev libpipewire-0.3-dev libsystemd-dev qt6-base-dev qt6-wayland layer-shell-qt liblayershellqtinterface-dev
```

- OpenSSL 3.5 or newer (native QUIC).
- Screen capture: the compositor's ext-image-copy-capture-v1 (wlroots 0.19+: labwc, sway), or else the desktop portal
  (xdg-desktop-portal ScreenCast + PipeWire: GNOME, KDE; `--capture portal` to force it). With the portal, the desktop
  asks which screen to share the first time, and the client keeps the portal's restore token in
  `~/.local/state/lattice-hyperdriver/` so it does not ask again. Needs `libsystemd-dev` (sd-bus) to build.
- Input injection: `/dev/uinput` writable by your user:
  ```bash
  echo 'KERNEL=="uinput", SUBSYSTEM=="misc", GROUP="input", MODE="0660", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/60-hyperdriver-uinput.rules
  echo uinput | sudo tee /etc/modules-load.d/uinput.conf
  sudo modprobe uinput && sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=misc --sysname-match=uinput
  ```
- Override detection reads the physical keyboards and pointers: your user must be in the `input` group.

`./build/hyperdriver-cli --check` reports what this computer still needs and how to fix it; the app shows the same
at start when something required is missing, and when it cannot connect.

## Build and run

```bash
cmake -S . -B build -G Ninja && ninja -C build
./build/hyperdriver-cli --server BACKEND_HOST --pin CERT_SHA256 --token TOKEN [--output HDMI-A-1] \
    --text "first instruction"
```

```bash
./build/hyperdriver            # first run: Settings… then Connect
./build/hyperdriver --connect --text "first instruction"
```

`lattice_hyperdriver` prints its certificate fingerprint and token when it starts. Using the mouse or keyboard pauses
the agent. It carries on by itself once you have left them alone for 2 s (Settings → Safety → Hand control back after;
0 waits for **Carry on**; CLI `--auto-resume S`). Pressing Escape twice stops it. Carry on, answering a confirmation,
or a new instruction (typed or spoken) hands control back, also after a stop. Right after control goes back, moving
the pointer alone does not pause the agent again, so your hand can leave the badge or panel; a click, the wheel or a
key still does. Using the badge, its cards or the panel never pauses the agent.

## Protocol

`src/protocol/` is a pinned copy of the Lattice protocol (see its README).
