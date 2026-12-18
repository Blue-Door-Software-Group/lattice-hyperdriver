# Lattice Hyperdriver client

The desktop client of Lattice Hyperdriver: it shows the agent the screen and executes its mouse and keyboard
actions. The backend (`lattice_hyperdriver`) runs in [Lattice](https://github.com/Blue-Door-Software-Group/lattice).

Status: R2 in progress.

- `hyperdriver`: the desktop app. A panel docked bottom-right (connect, instructions, **Carry on**, **Stop**, **Watch
  only**, what the agent says, activity log) and a click-through overlay (agent state, narration and questions). On
  wlroots compositors (labwc, sway) and KDE both are layer-shell surfaces, and they are blanked out of the frames the
  agent sees. Settings (backend host, certificate fingerprint, token, screen) live in
  `~/.config/lattice-hyperdriver/client.json`.
- `hyperdriver-cli`: the same client without UI (stdin lines are instructions; `--mic` streams the microphone,
  `--audio-file F.wav` plays a 16 kHz mono WAV as the microphone for tests).
- Voice: the **Mic** button streams the default PipeWire microphone (16 kHz mono) to the backend, which transcribes
  it (sherpa-onnx); what it heard is shown live, and the agent acts when you finish a sentence.
- `reaction_bench`: the end-to-end latency benchmark (red squares; paint to injected click).

## Requirements (Debian 13 / Raspberry Pi OS, Ubuntu with a wlroots compositor)

```bash
sudo apt install build-essential cmake ninja-build pkg-config libwayland-dev wayland-protocols \
  libturbojpeg0-dev libssl-dev nlohmann-json3-dev libpipewire-0.3-dev qt6-base-dev qt6-wayland layer-shell-qt liblayershellqtinterface-dev
```

- OpenSSL 3.5 or newer (native QUIC).
- A compositor offering ext-image-copy-capture-v1 (wlroots 0.19+: labwc, sway). GNOME support (portal + PipeWire) is
  planned.
- Input injection: `/dev/uinput` writable by your user:
  ```bash
  echo 'KERNEL=="uinput", SUBSYSTEM=="misc", GROUP="input", MODE="0660", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/60-hyperdriver-uinput.rules
  echo uinput | sudo tee /etc/modules-load.d/uinput.conf
  sudo modprobe uinput && sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=misc --sysname-match=uinput
  ```
- Override detection reads the physical keyboards and pointers: your user must be in the `input` group.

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

`lattice_hyperdriver` prints its certificate fingerprint and token when it starts. Moving the mouse or typing takes
control back from the agent: in the app it waits for **Carry on** (the CLI resumes after 3 s idle). Pressing Escape
twice stops it.

## Protocol

`src/protocol/` is a pinned copy of the Lattice protocol (see its README).
