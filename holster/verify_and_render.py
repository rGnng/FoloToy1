"""Verify STL mesh integrity, 3D fit/clearances, protrusion guards, and render TRUE Z-buffer views.

Run:
    uv run python verify_and_render.py
"""

from __future__ import annotations

from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
import trimesh

from build123d import Box, BuildPart, Locations, Mode, extrude, fillet

from build_holster import (
    _center_cutout_sketch,
    _inverted_y_backplate_sketch,
    build_holster,
    build_lanyard_boss_and_pad,
    build_rear_clip,
    build_simulated_device,
)
from config import HolsterConfig


def inter_vol(a, b) -> float:
    res = a.intersect(b)
    if res is None:
        return 0.0
    if hasattr(res, "volume"):
        return float(res.volume)
    return float(sum(s.volume for s in res.solids()))


def run_checks(cfg: HolsterConfig) -> bool:
    print("=== 1. STL Mesh Integrity Check ===")
    stl_path = Path("output/folotoy_holster_clip.stl")
    mesh = trimesh.load(str(stl_path), force="mesh")
    ext = mesh.extents
    print(
        f"  {stl_path.name} | watertight={mesh.is_watertight} | "
        f"winding={mesh.is_winding_consistent} | bodies={len(mesh.split(only_watertight=False))} | "
        f"vol={mesh.volume:.1f} mm^3 ({mesh.volume/1000:.2f} cm^3) | "
        f"bbox={ext[0]:.2f} x {ext[1]:.2f} x {ext[2]:.2f} mm"
    )
    ok = mesh.is_watertight and mesh.is_winding_consistent and len(mesh.split(only_watertight=False)) == 1

    print("\n=== 2. 3D Fit, Clearance & Zero-Protrusion Verification ===")
    holster = build_holster(cfg)
    dev = build_simulated_device(cfg)

    # 1. Device seated inside holster
    v_dev = inter_vol(holster, dev)
    print(f"  Device <-> Holster interference      : {v_dev:7.3f} mm^3 {'OK' if v_dev < 0.05 else 'FAIL'}")
    if v_dev >= 0.05:
        ok = False

    # 2. Simulated bulky USB-C plug + Left Power button
    with Locations((-cfg.dev_w / 2.0 - 8.0, 59.5, cfg.dev_t / 2.0)):
        left_zone = Box(16.0, 49.0, 8.2)
    v_usb = inter_vol(holster, left_zone)
    print(f"  Left USB-C + Power zone <-> Holster  : {v_usb:7.3f} mm^3 {'OK' if v_usb < 0.05 else 'FAIL'}")
    if v_usb >= 0.05:
        ok = False

    # 3. Simulated right-side finger access to all 3 buttons
    with Locations((cfg.dev_w / 2.0 + 6.0, 59.5, cfg.dev_t / 2.0)):
        btn_zone = Box(12.0, 49.0, 8.2)
    v_btn = inter_vol(holster, btn_zone)
    print(f"  Right 3-Button zone <-> Holster      : {v_btn:7.3f} mm^3 {'OK' if v_btn < 0.05 else 'FAIL'}")
    if v_btn >= 0.05:
        ok = False

    # 4. Simulated front speaker acoustic cone
    with Locations((21.45, 16.55, 11.75)):
        spk_zone = Box(9.9, 22.1, 6.5)
    v_spk = inter_vol(holster, spk_zone)
    print(f"  Front speaker <-> Holster            : {v_spk:7.3f} mm^3 {'OK' if v_spk < 0.05 else 'FAIL'}")
    if v_spk >= 0.05:
        ok = False

    # 5. Simulated front LCD screen
    with Locations((-2.75, 61.3, 11.75)):
        lcd_zone = Box(30.9, 40.0, 6.5)
    v_lcd = inter_vol(holster, lcd_zone)
    print(f"  Front LCD screen <-> Holster         : {v_lcd:7.3f} mm^3 {'OK' if v_lcd < 0.05 else 'FAIL'}")
    if v_lcd >= 0.05:
        ok = False

    # 6. Verify >= 0.7 mm printable clearance gap throughout entire rear clip channel
    with Locations((0.0, 27.5, -cfg.wall_back - 0.35)):
        print_gap = Box(30.0, 38.0, 0.65)
    v_gap = inter_vol(holster, print_gap)
    print(f"  Clip printable gap (>=0.7mm)         : {v_gap:7.3f} mm^3 {'OK' if v_gap < 0.05 else 'FAIL'}")
    if v_gap >= 0.05:
        ok = False

    # 7. Verify rear clip root NEVER pierces or overhangs outside the inverted-Y backplate!
    z_back = -cfg.wall_back
    with BuildPart() as back_chk:
        sk = _inverted_y_backplate_sketch(cfg, z_off=z_back)
        extrude(sk, amount=cfg.wall_back)
        hole_sk = _center_cutout_sketch(cfg, z_off=z_back - 1.0)
        extrude(hole_sk, amount=cfg.wall_back + 2.0, mode=Mode.SUBTRACT)
        all_e = [e for e in back_chk.edges() if abs(e.center().Z - z_back) < 0.05 or abs(e.center().Z) < 0.05]
        fillet(all_e, radius=0.85)
    clip = build_rear_clip(cfg)
    slab = Box(100.0, 120.0, cfg.wall_back).translate((0.0, 50.0, z_back / 2.0))
    clip_in_slab = clip.intersect(slab)
    v_clip_out = 0.0
    if clip_in_slab is not None:
        sols = clip_in_slab.solids() if hasattr(clip_in_slab, "solids") else [clip_in_slab]
        for s in sols:
            diff = s.cut(back_chk.part)
            v_clip_out += float(diff.volume) if diff is not None else 0.0
    print(f"  Clip root protrusion past backplate  : {v_clip_out:7.3f} mm^3 {'OK' if v_clip_out < 0.05 else 'FAIL'}")
    if v_clip_out >= 0.05:
        ok = False

    # 8. Verify top lanyard latch boss + rear fingertip pad NEVER protrude past the semicircular stem!
    with BuildPart() as stem_shadow:
        sk = _inverted_y_backplate_sketch(cfg, z_off=-10.0)
        extrude(sk, amount=20.0)
    latch_parts = build_lanyard_boss_and_pad(cfg)
    v_latch_out = float(latch_parts.cut(stem_shadow.part).volume)
    latch_in_slab = latch_parts.intersect(slab)
    if latch_in_slab is not None:
        sols = latch_in_slab.solids() if hasattr(latch_in_slab, "solids") else [latch_in_slab]
        for s in sols:
            diff = s.cut(back_chk.part)
            v_latch_out += float(diff.volume) if diff is not None else 0.0
    print(f"  Latch pad/boss protrusion past stem  : {v_latch_out:7.3f} mm^3 {'OK' if v_latch_out < 0.05 else 'FAIL'}")
    if v_latch_out >= 0.05:
        ok = False

    return ok


def render_zbuf(
    meshes_colors: list[tuple[trimesh.Trimesh, tuple[float, float, float]]],
    elev_deg: float,
    azim_deg: float,
    W: int = 560,
    H: int = 560,
    center: np.ndarray | None = None,
    half: float | None = None,
) -> np.ndarray:
    """True per-pixel Z-buffer orthographic renderer (ZERO matplotlib painter's-algorithm glitches!)."""
    az = np.radians(azim_deg)
    el = np.radians(elev_deg)
    cam_dir = np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), np.sin(el)], dtype=np.float64)
    up_w = np.array([0.0, 0.0, 1.0], dtype=np.float64)
    if abs(np.dot(cam_dir, up_w)) > 0.99:
        up_w = np.array([0.0, 1.0, 0.0], dtype=np.float64)
    right = np.cross(up_w, cam_dir)
    right /= np.linalg.norm(right)
    up = np.cross(cam_dir, right)
    up /= np.linalg.norm(up)
    R_cam = np.vstack([right, up, cam_dir])

    if center is None or half is None:
        all_v = np.vstack([m.vertices for m, _ in meshes_colors])
        bmin, bmax = all_v.min(0), all_v.max(0)
        center = 0.5 * (bmin + bmax)
        half = 0.5 * float(np.max(bmax - bmin)) + 5.0

    zbuf = np.full((H, W), -1e9, dtype=np.float32)
    img = np.full((H, W, 3), [34 / 255.0, 39 / 255.0, 50 / 255.0], dtype=np.float32)

    l1 = np.array([0.35, 0.45, 0.82], dtype=np.float64)
    l1 /= np.linalg.norm(l1)
    l2 = np.array([-0.60, -0.30, 0.40], dtype=np.float64)
    l2 /= np.linalg.norm(l2)
    hvec = l1 + np.array([0.0, 0.0, 1.0])
    hvec /= np.linalg.norm(hvec)

    for mesh, rgb in meshes_colors:
        rgb_arr = np.array(rgb, dtype=np.float64)
        v_cam = (mesh.vertices - center) @ R_cam.T
        n_cam = mesh.face_normals @ R_cam.T
        front = n_cam[:, 2] > -0.02
        faces = mesh.faces[front]
        nc = n_cam[front]
        tris = v_cam[faces]

        d1 = np.clip(nc @ l1, 0.0, 1.0)
        d2 = np.clip(nc @ l2, 0.0, 1.0)
        spec = np.clip(nc @ hvec, 0.0, 1.0) ** 28
        shade = 0.24 + 0.58 * d1 + 0.20 * d2
        fcol = np.clip(np.outer(shade, rgb_arr) + 0.14 * spec[:, None], 0.0, 1.0).astype(np.float32)

        px = (tris[:, :, 0] / half * 0.5 + 0.5) * (W - 1)
        py = (0.5 - tris[:, :, 1] / half * 0.5) * (H - 1)
        pz = tris[:, :, 2].astype(np.float32)

        x0 = np.maximum(0, np.floor(px.min(1)).astype(np.int32))
        x1 = np.minimum(W - 1, np.ceil(px.max(1)).astype(np.int32))
        y0 = np.maximum(0, np.floor(py.min(1)).astype(np.int32))
        y1 = np.minimum(H - 1, np.ceil(py.max(1)).astype(np.int32))
        valid = (x1 >= x0) & (y1 >= y0)
        for i in np.nonzero(valid)[0]:
            xa, xb, ya, yb = int(x0[i]), int(x1[i]), int(y0[i]), int(y1[i])
            if xa == xb and ya == yb:
                z = float(pz[i].max())
                if z > zbuf[ya, xa]:
                    zbuf[ya, xa] = z
                    img[ya, xa] = fcol[i]
                continue
            ax_, ay_ = float(px[i, 0]), float(py[i, 0])
            bx_, by_ = float(px[i, 1]), float(py[i, 1])
            cx_, cy_ = float(px[i, 2]), float(py[i, 2])
            denom = (by_ - cy_) * (ax_ - cx_) + (cx_ - bx_) * (ay_ - cy_)
            if abs(denom) < 1e-6:
                continue
            inv = 1.0 / denom
            xs = np.arange(xa, xb + 1, dtype=np.float32)[None, :]
            ys = np.arange(ya, yb + 1, dtype=np.float32)[:, None]
            w0 = ((by_ - cy_) * (xs - cx_) + (cx_ - bx_) * (ys - cy_)) * inv
            w1 = ((cy_ - ay_) * (xs - cx_) + (ax_ - cx_) * (ys - cy_)) * inv
            w2 = 1.0 - w0 - w1
            inside = (w0 >= -1e-4) & (w1 >= -1e-4) & (w2 >= -1e-4)
            if not np.any(inside):
                continue
            zv = w0 * pz[i, 0] + w1 * pz[i, 1] + w2 * pz[i, 2]
            sub_z = zbuf[ya : yb + 1, xa : xb + 1]
            mask = inside & (zv > sub_z)
            if np.any(mask):
                sub_z[mask] = zv[mask]
                img[ya : yb + 1, xa : xb + 1][mask] = fcol[i]
    return img


def render_views() -> Path:
    holster = trimesh.load("output/folotoy_holster_clip.stl", force="mesh")
    dev = trimesh.load("output/folotoy_device_sim.stl", force="mesh")

    # Map (X, Y, Z) -> (X, -Z, Y) so screen faces -Y (front), clip faces +Y (back), top is +Z
    R = np.array(
        [
            [1, 0, 0, 0],
            [0, 0, -1, 0],
            [0, 1, 0, 0],
            [0, 0, 0, 1],
        ],
        dtype=float,
    )
    h_vis = holster.copy()
    h_vis.apply_transform(R)
    d_vis = dev.copy()
    d_vis.apply_translation([0.0, 0.0, 0.18])
    d_vis.apply_transform(R)

    col_h = (0.68, 0.72, 0.78)
    col_d = (0.24, 0.74, 0.96)

    fig, axes = plt.subplots(2, 3, figsize=(15, 10), facecolor="#222732")
    views = [
        ("Front-Right Isometric (Holster)", (22, -55), [(h_vis, col_h)]),
        ("Rear-Left Isometric (Belt/MOLLE Clip)", (22, 130), [(h_vis, col_h)]),
        ("Side Profile (Clip + Snap Latch)", (4, 0), [(h_vis, col_h)]),
        ("Front Isometric + FoloToy Seated", (22, -50), [(h_vis, col_h), (d_vis, col_d)]),
        ("Rear Isometric + FoloToy Seated", (20, 135), [(h_vis, col_h), (d_vis, col_d)]),
        ("Left Side + FoloToy (USB-C & Power)", (4, 180), [(h_vis, col_h), (d_vis, col_d)]),
    ]
    for ax, (title, (elev, azim), items) in zip(axes.flat, views):
        im = render_zbuf(items, elev, azim, W=520, H=520)
        ax.imshow(im)
        ax.set_title(title, color="#F1F5F9", fontsize=11, pad=6)
        ax.axis("off")

    plt.tight_layout(pad=0.8)
    out_png = Path("output/holster_preview_6view.png")
    plt.savefig(str(out_png), dpi=150, facecolor="#222732")
    plt.close(fig)
    print(f"\nSaved 6-view true-Z-buffer render: {out_png.resolve()}")

    # Zoomed 6-view close-up of bottom transitions, rear clip root, AND top lanyard latch (front + rear)!
    fig2, axes2 = plt.subplots(2, 3, figsize=(15, 10), facecolor="#222732")
    closeups = [
        ("Bottom-Front Close-up", (18, -70), np.array([0.0, -3.0, 14.0]), 26.0),
        ("Direct Bottom View (XZ Blend)", (-78, -90), np.array([0.0, -3.0, 12.0]), 28.0),
        ("Clip Root Side Profile Close-up", (2, 0), np.array([0.0, 5.5, 55.0]), 20.0),
        ("Clip Root Rear-3/4 Close-up", (18, 130), np.array([0.0, 4.5, 54.0]), 24.0),
        ("Top Latch Front-3/4 Close-up", (15, -50), np.array([0.0, 0.0, 88.5]), 14.0),
        ("Top Latch Rear-3/4 Close-up", (15, 135), np.array([0.0, 2.0, 88.5]), 14.0),
    ]
    for ax, (title, (elev, azim), ctr, half) in zip(axes2.flat, closeups):
        im = render_zbuf([(h_vis, col_h)], elev, azim, W=520, H=520, center=ctr, half=half)
        ax.imshow(im)
        ax.set_title(title, color="#F1F5F9", fontsize=11, pad=6)
        ax.axis("off")

    plt.tight_layout(pad=0.8)
    close_png = Path("output/holster_closeup_6view.png")
    plt.savefig(str(close_png), dpi=150, facecolor="#222732")
    plt.close(fig2)
    print(f"Saved 6-view true-Z-buffer close-up: {close_png.resolve()}")
    return out_png


if __name__ == "__main__":
    cfg = HolsterConfig()
    ok = run_checks(cfg)
    render_views()
    print(f"\nOVERALL VERIFICATION: {'PASS' if ok else 'NEEDS ATTENTION'}")
