# Lattice Hyperdriver client

The desktop client of Lattice Hyperdriver: it shows the agent the screen and executes its mouse and keyboard
actions. The backend (`lattice_hyperdriver`) runs in [Lattice](https://github.com/Blue-Door-Software-Group/lattice).

Status: R2 in progress. `hyperdriver-cli` is the headless client: Wayland capture (ext-image-copy-capture-v1), JPEG
frames over QUIC, uinput input injection, physical-input override and an Escape-Escape kill switch.

## Requirements (Debian 13 / Raspberry Pi OS, Ubuntu with a wlroots compositor)

```bash
sudo apt install build-essential cmake ninja-build pkg-config libwayland-dev wayland-protocols \
  libturbojpeg0-dev libssl-dev nlohmann-json3-dev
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

`lattice_hyperdriver` prints its certificate fingerprint and token when it starts. Lines typed on stdin are sent as
further instructions. Moving the mouse or typing takes control back from the agent (it resumes once you have been
idle for 3 s); pressing Escape twice stops it.

## Protocol

`src/protocol/` is a pinned copy of the Lattice protocol (see its README).
