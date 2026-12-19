# Hyperdriver protocol, version 1

Between the Hyperdriver Client (the controlled computer) and `lattice_hyperdriver` (the backend). Design: ADR 0001
D10. Header-only C++ helpers: `protocol.h`.

## Transport

- QUIC (RFC 9000) over UDP, TLS 1.3, ALPN `hyperdriver/1`, default port 47800.
- The backend presents a self-signed certificate; the client pins its SHA-256 fingerprint (printed by the backend on
  start). Every session starts with a `hello` carrying the backend's access token.
- **Control stream:** the client opens one bidirectional stream first. Each message is one JSON object on one line
  (UTF-8, `\n`-terminated) with a `"type"`. Control messages never wait behind frames.
- **Frame streams:** one client-initiated unidirectional stream per frame: a 48-byte `FrameHeader`, then the payload,
  then the stream ends. The backend keeps only the newest complete frame; either side may reset a stale one.

- **Audio stream:** while the microphone is on, the client keeps one unidirectional stream open: a 16-byte
  `AudioHeader`, then raw PCM (16 kHz mono signed 16-bit little-endian) as it is captured, in 20 ms (640-byte) or
  similar pieces. Ending the stream turns the microphone off. Speech recognition runs on the backend (ADR D11).

## Audio header (little-endian, 16 bytes)

| Offset | Field | Type | Notes |
|---|---|---|---|
| 0 | magic | u32 | `HDAU` (0x55414448) |
| 4 | version | u16 | 1 |
| 6 | format | u16 | 1: s16le mono |
| 8 | sample_rate | u32 | 16000 |
| 12 | reserved | u32 | 0 |

## Frame header (little-endian, 48 bytes)

| Offset | Field | Type | Notes |
|---|---|---|---|
| 0 | magic | u32 | `HDFR` (0x52464448) |
| 4 | version | u16 | 1 |
| 6 | flags | u16 | bit 0: unchanged since the previous frame (no payload); bit 1: a closer look (the reply to a `zoom` action): the screen area around the zoom point at native pixels, frame-sized, centred on the point and kept inside the screen |
| 8 | frame_id | u64 | increasing |
| 16 | t_capture_us | i64 | capture time, microseconds since the client's session start |
| 24 | cursor_x, cursor_y | i32, i32 | pointer in frame pixels, -1 if unknown |
| 32 | width, height | u16, u16 | must equal the negotiated size |
| 36 | format | u8 | 1 JPEG (baseline, RGB), 2 raw RGB (loopback only) |
| 37 | reserved | 3 bytes | 0 |
| 40 | payload_bytes | u32 | |
| 44 | reserved | u32 | 0 |

## Control messages

Client to backend:

| type | fields | meaning |
|---|---|---|
| `hello` | `protocol` (1), `token`, `screen` {`width`, `height`}, `tier` ("fast" / "standard"), `client` (name/version), optional `environment` (a few sentences on the computer: system, desktop, default browser, and the client's own UI as the agent sees it; added to the instructions, at most 1000 bytes) | first message |
| `text` | `text`, `t_us` | typed (or recognised) user words |
| `report` | `id`, `status` ("executed" / "dropped" / "refused" / "held"), `t_us`, `reason` | what happened to an action or a pending action; "held" is interim: the client is asking the user first (its own confirm-before-act categories) and sends the final report later |
| `geometry` | `screen` {`width`, `height`} | the captured screen changed size mid-session (FR-C-27); the client sends no frames and runs no input actions until the backend's next `welcome` |
| `clock` | `offset_us` | the client's estimate (from ping / pong, lowest round trip) of the backend's clock: backend steady-clock µs = client session µs + offset_us; lets the backend attribute latency per stage (FR-P-05) |
| `focus` | `sensitive` (bool) | a sensitive field (e.g. a password box) has or lost focus; typing while it is set is held |
| `user` | `state` ("override_start" / "override_end" / "pause" / "resume" / "kill") | the user took or returned control |
| `ping` | `t_us` | clock sync and heartbeat (every second): a connection silent for 3 s can be replaced by a new one |
| `bye` | | end of session |

Backend to client:

| type | fields | meaning |
|---|---|---|
| `welcome` | `protocol`, `width`, `height` (frame size to send), `fps` (capture rate), `grid` (1000: coordinates are 0-999 of the frame) | session accepted; sent again after a `geometry` change with the new frame size (the agent continues the user's task on the new screen) |
| `action` | `id`, `name` (Qwen computer_use action), `params` {`coordinate`: [x, y] on the 0-999 grid, `text`, `keys`, `pixels`, `time`, `status`; for `zoom`: `coordinate` (the client answers with a closer-look frame, flags bit 1, then the report); for `style_captions`: `text_color`, `background` (a colour name or #rrggbb, "same" or "default"), `size` (pixels, 0 = keep), `position` ("top" / "center" / "bottom" / "same" / "default")}, optional `frame` (the id of the frame the model decided on: the client drops a click whose spot changed since, reporting `dropped`) | execute now, then `report` |
| `pending` | `id`, `name`, `params`, `reason` | an action held for confirmation (ADR D9): show it with the reason; execute it only if the user approves, then `report` it ("executed", or "refused" with reason "the user declined") |
| `say` | `text`, `done`, `point` | narration / question for the overlay; streamed (done: final text). `point` (with the final text, optional): [x, y] on the 0-999 grid of the thing the sentence is about; the overlay marks it while the text shows (FR-C-61) |
| `transcript` | `text`, `final` | what speech recognition heard so far (final: the utterance ended and went to the agent) |
| `status` | `state` ("watching": no task, until the next instruction / "waiting": on a task, waiting for the screen / "thinking" / "acting" / "confirming" / "paused" / "stopped"), `detail` | agent state |
| `pong` | `t_us` (the ping's), `server_us` | clock sync |
| `metrics` | `ticks`, `rollbacks`, `frames`, `frames_dropped`, `receive_ms` (capture → taken by the backend), `vit_ms`, `prefill_ms`, `decode_ms`, `tick_ms` (medians), `safety_us`, `context_tokens`, `rebases`, `gpu_gib` | live metrics over the last ~2 s while the agent is active (FR-B-71) |
| `backpressure` | `frames_dropped` | frames replaced by newer ones before the backend used them (FR-B-24); the client may lower its frame rate |
| `error` | `message` | fatal for the session |

Action ids increase per session (`action` and `pending` share them); the client executes each id at most once.
While an action is waiting for confirmation the agent does not act, and the actions it generated after the held
one are sent only once the held one is approved (dropped otherwise). Every `pending` gets exactly one final
`report`, including when the client stops, pauses for a kill, or disconnects. Coordinates map to pixels as
`x * width / 1000`, `y * height / 1000` of the captured target.
