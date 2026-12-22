# DeskWing Design Specification (Ink & Pearl)

## Color Palette
| Token | Dark (Default) | Light | Purpose |
|---|---|---|---|
| `Canvas` | `#10141C` | `#F5F7FB` | Primary window/screen background |
| `Surface` | `#1A202B` | `#FFFFFF` | Cards, navigation pane, dialogs |
| `SurfaceAlt` | `#232B3A` | `#E8EEF7` | Hover, chips, secondary buttons |
| `Border` | `#2E384B` | `#D1DBE8` | 1 px subtle separators |
| `TextPrimary` | `#F5F7FB` | `#10141C` | Headings & body (>= 4.5:1 contrast) |
| `TextSecondary` | `#B4C0D2` | `#475569` | Captions, metadata, hints |
| `Action` | `#2458D3` | `#2458D3` | Primary CTA with `#FFFFFF` label |
| `Success` | `#22C55E` | `#16A34A` | Connected / verified status |
| `Warning` | `#F59E0B` | `#D97706` | Reconnecting / fallback notice |
| `Danger` | `#EF4444` | `#DC2626` | Disconnect / revoke / error |

## Typography & Spacing
- **Fonts:** Segoe UI Variable (Windows), system Roboto (Android).
- **Scale:** Page title `28–32`, Section heading `18–20`, Body `14–16`, Caption `12`. Tabular digits (`tnum`) for all live FPS/bitrate/latency values.
- **Spacing & Radii:** `8 px/dp` grid, `24–32 px/dp` page margins, `12–16 px/dp` corner radii, `150–200 ms` UI transitions, `0 ms` (no animation) on video surface during streaming.
- **Mark:** Two overlapping rounded-rectangle displays (PC + smaller Tablet wing) in `#2458D3` / `#F5F7FB`.
