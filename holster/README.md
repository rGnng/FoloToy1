# FoloToy 3D-Printable Holster & Belt / Backpack / MOLLE Clip

Single-piece, zero-metal, pebble-rounded tilt-in holster with an integrated inward-tapered spring clip for **FoloToy** (`60 × 95 × 8.5 mm`, `50 g`). Designed parametrically in Python with [build123d](https://github.com/gumyr/build123d) for **SLS/MJF PA12 Nylon** or **SLA Tough Resin**.

![6-View Preview](./output/holster_preview_6view.png)

![6-View Close-up Inspection](./output/holster_closeup_6view.png)

## Design Highlights

- **Zero Side-Button Interference (Works Screen-Out & Screen-In)**: Tilt-in retention inspired by professional two-way radio holsters—drop the bottom corners into the dual rounded corner cradles (`Y = 0..22 mm`), then tilt the top back until the center cantilever spring boss snaps directly into FoloToy's `17 × 5 mm` through-hole lanyard slot. Both left (Power, LED, USB-C) and right (UP / DOWN / OK) edges remain 100% open and unobstructed.
- **Skeletonized Inverted-Y Frame + Open-Bottom Dual Corner Claws**:
  - Bottom center is completely open (`30 mm → 37 mm` smooth S-curve blend), leaving only two concentric (`R = 6.2 mm`) pebble-rounded bottom corner cradles.
  - Lower-middle backplate features a large rounded triangular arch cutout while keeping the bottom rail directly behind the rear clip's pinch point so the clip grips thin straps firmly even when empty.
  - Monolithic flush `2.2 mm` upper cantilever stem with a concentric domed rear fingertip release button (`R = 4.2 mm`) and hookless lanyard-slot retention boss.
- **Active-Tension Belt / Backpack Ribbon / MOLLE Clip**:
  - `18.0 mm` wide (fits cleanly inside standard `1"` / `25 mm` MOLLE webbing and backpack straps; `42.5 mm` channel height fits `40 mm` belts).
  - Gently ramped `R = 4.0 mm` root blend into the inverted-Y hub, tapering inward from `4.6 mm` → `2.0 mm` → `0.8 mm` printable pinch gap with a compact snag-free flared entry lip.
- **100% Rounded & Seam-Free**: Unified B-Rep solid with exact `RadiusArc` corner matching and verified fillets across all outer, inner, cutout, boss, and clip edges (`watertight=True`, `bodies=1`, `0.000 mm³` interference/protrusion across all 8 automated Boolean checks).

## Specifications & Print Guidelines

| Parameter | Value |
| :--- | :--- |
| **Bounding Box** | `65.40 × 98.40 × 21.10 mm` |
| **Volume / Est. Weight** | `11.27 cm³` (`~11.3 g` in SLS PA12 Nylon) |
| **Hardware Required** | None (single-piece monolithic print) |
| **Recommended Materials** | **SLS / MJF PA12 Nylon** (best elasticity & impact toughness) or **SLA Tough / ABS-like Resin** |
| **Minimum Channel Gap** | `0.80 mm` at clip pinch barb (verified `≥ 0.70 mm` fuse-free clearance for SLS/SLA) |
| **Clearances** | `0.30 mm` per side (`60.60 mm` cavity width), `0.35 mm` Z depth (`8.85 mm` cavity depth) |

Ready-to-print files in [`output/`](./output/):
- [`output/folotoy_holster_clip.stl`](./output/folotoy_holster_clip.stl) — High-resolution watertight mesh (`0.01 mm` chordal tolerance)
- [`output/folotoy_holster_clip.step`](./output/folotoy_holster_clip.step) — Exact B-Rep CAD model

## Rebuilding & Verification

```bash
cd holster
uv sync
uv run python build_holster.py
uv run python verify_and_render.py
```

`verify_and_render.py` checks STL watertightness/manifoldness, runs 8 3D Boolean checks (device fit, left USB-C & Power clearance, right 3-button clearance, front speaker & LCD clearance, `≥ 0.7 mm` printable clip gap, zero clip-root protrusion, and zero top-latch protrusion), and renders true per-pixel Z-buffer previews.
