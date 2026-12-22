# TabDisplay Wire Protocol Specification (v1)

## 1. Framing & Byte Order

- **Transport:** Single full-duplex byte stream (TLS 1.3 over TCP/ADB reverse tunnel in dev; TLS 1.3 over USB AOA bulk endpoints in prod).
- **Endianness:** All multi-byte integers are **Big-Endian (network byte order)**.
- **Header:** Fixed **24 bytes** before every payload:

| Offset | Size | Field | Description |
|---|---|---|---|
| 0 | 2 | `magic` | `0x5444` (`"TD"`) |
| 2 | 1 | `version` | Protocol version (`1`) |
| 3 | 1 | `type` | `MessageType` enum |
| 4 | 4 | `payload_len` | Unsigned payload length in bytes (`0 <= payload_len <= 16777216` for video, `<= 4096` for control) |
| 8 | 4 | `sequence` | Monotonically increasing per-sender packet sequence |
| 12 | 4 | `mode_gen` | Active display mode generation (incremented on resolution/rate change) |
| 16 | 8 | `timestamp_us` | Sender monotonic clock in microseconds |

**Safety Rule:** Bounds-check `magic`, `version`, and `payload_len` **before** allocating any payload buffer. Disconnect immediately on malformed headers.

## 2. Message Types

| Value | Name | Direction | Purpose |
|---|---|---|---|
| `0x01` | `HELLO` | Both | Protocol version, device ID, capabilities, max resolution/fps |
| `0x02` | `PAIR_REQUEST` | Viewer -> Host | Single-use pairing token + viewer public key |
| `0x03` | `PAIR_RESPONSE` | Host -> Viewer | Approval status + enrolled host cert fingerprint |
| `0x04` | `MODE_SET` | Host -> Viewer | Width, height, refresh_hz, mode_gen, codec (`H264`) |
| `0x05` | `AVC_CONFIG` | Host -> Viewer | H.264 SPS + PPS in Annex-B format (`00 00 00 01 ...`) |
| `0x06` | `VIDEO_FRAME` | Host -> Viewer | Flags (`bit0=IDR`, `bit1=CONFIG_INCLUDED`) + Annex-B access unit |
| `0x07` | `IDR_REQUEST` | Viewer -> Host | Immediate keyframe request (on surface recreate / packet loss) |
| `0x08` | `HEARTBEAT` | Both | Liveness ping + echo timestamp for RTT measurement |
| `0x09` | `INPUT_EVENT` | Viewer -> Host | Normalized `[0..65535]` pointer/touch/scroll event |
| `0x0A` | `FEEDBACK` | Viewer -> Host | Decoded/presented frame sequence & decoder queue stats |
| `0x0B` | `CLOSE` | Both | Clean shutdown reason code |

## 3. H.264 Format Rules

- **Stream format:** Annex-B (`0x00000001` 4-byte start codes) for `AVC_CONFIG` (SPS + PPS) and `VIDEO_FRAME` access units.
- **Encoding profile:** Baseline/Main/High, **no B-frames**, low-latency rate control, periodic IDR + immediate IDR on `IDR_REQUEST`.
- **Resync:** If a viewer misses a sequence or recreates its `Surface`, it drops non-IDR frames, sends `IDR_REQUEST`, and resumes decoding at the next `AVC_CONFIG` + `VIDEO_FRAME(IDR)`.
