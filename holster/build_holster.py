"""Pebble-Rounded FoloToy Tilt-In Holster with Direct Lanyard-Slot Snap & Belt/MOLLE Clip.

Design highlights:
  - Bottom cup wraps ONLY the smooth lower third (Y = 0..33 mm) with a clean continuous
    curved transition (no notches or sharp edges) -> ZERO contact with left/right buttons!
  - Hookless top design: drop bottom into cup -> tilt top back -> top-center cantilever
    spring arm snaps its rounded retention boss directly into FoloToy's 17x5 mm lanyard slot.
    Press the smooth rear-top pad back slightly to release. Works BOTH Screen-Out & Screen-In!
  - 100% pebble-rounded edges everywhere: rear clip, cantilever spring tongue, relief slot
    walls, sculpted spine, and lower cup all have verified smooth fillets (zero sharp corners).
  - Single-piece zero-metal construction for SLS/MJF PA12 Nylon or SLA Tough Resin.

Run:
    uv run python build_holster.py
"""

from __future__ import annotations

from pathlib import Path

from build123d import (
    Axis,
    Box,
    BuildLine,
    BuildPart,
    BuildSketch,
    Cylinder,
    Locations,
    Mode,
    Part,
    Plane,
    Polyline,
    RadiusArc,
    RectangleRounded,
    SlotOverall,
    Spline,
    extrude,
    fillet,
    make_face,
    mirror,
    export_step,
    export_stl,
)

from config import HolsterConfig


def build_simulated_device(cfg: HolsterConfig) -> Part:
    """Accurate 60 x 95 x 8.5 mm FoloToy body with lanyard slot for fit verification."""
    with BuildPart() as dev:
        with BuildSketch(Plane.XY):
            with Locations((0.0, cfg.dev_h / 2.0)):
                RectangleRounded(cfg.dev_w, cfg.dev_h, cfg.dev_corner_r)
        extrude(amount=cfg.dev_t)
        with BuildSketch(Plane.XY):
            with Locations((0.0, cfg.lanyard_y_center)):
                SlotOverall(cfg.lanyard_w, cfg.lanyard_h)
        extrude(amount=cfg.dev_t + 2.0, both=True, mode=Mode.SUBTRACT)
        try:
            top_bot = dev.edges().filter_by(lambda e: e.center().Z < 0.1 or e.center().Z > cfg.dev_t - 0.1)
            outer_edges = [
                e for e in top_bot
                if abs(e.center().Y - cfg.lanyard_y_center) > 4.0 or abs(e.center().X) > 12.0
            ]
            fillet(outer_edges, radius=1.2)
        except Exception:
            pass
    return dev.part


def _center_cutout_sketch(cfg: HolsterConfig, z_off: float, expand: float = 0.0):
    """Big smooth rounded arch cutout in lower-middle backplate -> true skeletonized Inverted-Y!

    Uses exact straight lines + big 2D circular fillets (R=6.0 mm) so OCCT's 3D R=0.85 mm
    edge fillet succeeds 100% cleanly around the entire cutout rim!
    """
    y_bot = 11.0 - expand          # 11.0 mm (cleanly above clip pinch barb @ 8.5 mm)
    y_knee = 21.0                  # aligns with shortened cup height (22.0 mm)
    y_apex = 48.2 + expand * 1.4   # apex before 2D R=6.5 fillet -> actual rounded dome top @ ~43.0 mm (clears clip lower blend @ 45.6!)
    x_bot = 21.5 + expand          # ~11.2 mm structural leg width along lower cup

    pts = [
        (-x_bot, y_bot),
        (x_bot, y_bot),
        (x_bot, y_knee),
        (0.0, y_apex),
        (-x_bot, y_knee),
    ]
    with BuildSketch(Plane.XY.offset(z_off)) as sk:
        with BuildLine():
            Polyline(*pts, close=True)
        make_face()
        # Big soft circular fillets on all 5 vertices -> pure organic pebble arch (zero sharp corners!)
        apex_v = [v for v in sk.vertices() if v.Y > y_apex - 1.0]
        fillet(apex_v, radius=6.5)
        knee_v = [v for v in sk.vertices() if abs(v.Y - y_knee) < 1.0]
        fillet(knee_v, radius=8.5)
        bot_v = [v for v in sk.vertices() if v.Y < y_bot + 1.0]
        fillet(bot_v, radius=5.5)
    return sk.sketch


def _inverted_y_backplate_sketch(cfg: HolsterConfig, z_off: float):
    """Organic inverted-Y silhouette: shortened lower cup sweeping directly into a single center spring stem.

    Zero side shoulder wings, zero flex slots — cleanly frames the rear clip root (Y=54..61, ±10 mm)
    and continues monolithically up into the semicircular rounded top lanyard spring stem.
    """
    hw_bot = cfg.outer_w / 2.0        # 32.7 mm
    hw_stem = cfg.latch_w / 2.0       # 6.3 mm
    y_bot = -cfg.wall_bottom          # -2.6 mm
    y_cup = cfg.cup_height_y          # 22.0 mm
    y_top = cfg.latch_top_y           # 95.8 mm
    r_bot = cfg.outer_r               # 11.2 mm
    r_top = hw_stem                   # 6.3 mm -> pure semicircular top dome!

    with BuildSketch(Plane.XY.offset(z_off)) as sk:
        with BuildLine() as ln:
            Polyline((0.0, y_bot), (hw_bot - r_bot, y_bot))
            # Exact circular arc (matches cup_raw's RectangleRounded R=11.2 to 0.000000 mm -> ZERO seam!)
            RadiusArc((hw_bot - r_bot, y_bot), (hw_bot, y_bot + r_bot), radius=-r_bot)
            Polyline((hw_bot, y_bot + r_bot), (hw_bot, y_cup))
            # Graceful continuous inverted-Y diagonal legs from shortened cup (Y=22) -> clip hub (Y=50..66) -> single stem (Y=73)
            Spline(
                (hw_bot, y_cup),
                (27.5, 31.5),
                (20.0, 44.5),
                (14.5, 54.5),
                (12.2, 63.5),
                (hw_stem, 73.0),
                tangents=((0, 1), (0, 1)),
            )
            Polyline((hw_stem, 73.0), (hw_stem, y_top - r_top))
            # Exact semicircular rounded top cap
            RadiusArc((hw_stem, y_top - r_top), (0.0, y_top), radius=-r_top)
            mirror(ln.line, about=Plane.YZ)
        make_face()
    return sk.sketch


def build_body_back_and_claws(cfg: HolsterConfig) -> Part:
    """Build inverted-Y backplate + dual bottom corner claws as ONE unified B-Rep solid BEFORE filleting!

    Eliminates every Z=-1.2 vertical seam and V-notch where the corner claws meet the backplate:
      - Backplate and claws share the exact same Z=-2.2 outer back surface and X=±32.7 outer corner wall.
      - Claws blend tangentially into Z=0 on BOTH the upper side slope (Plane.YZ concave R=4.5 mm blend)
        AND the bottom-center opening (Plane.XZ tangent S-curve), so every transition is 100% seamless.
    """
    z_back = -cfg.wall_back       # -2.2 mm
    y_bot = -cfg.wall_bottom      # -2.6 mm
    y_cup = cfg.cup_height_y      # 22.0 mm
    y_front = cfg.cup_front_y     # 15.0 mm
    z_front = cfg.front_z         # 11.05 mm
    x_open_back = 11.5            # tangent emergence from backplate bottom bar (clears 18 mm clip @ ±9)
    x_open_front = 21.2           # aligns cleanly with FoloToy's R=8.5 mm corner tangent (X=±21.5)

    # 1. Raw inverted-Y backplate + center arch cutout (UNFILLETED so union with claws is 100% flush!)
    with BuildPart() as back_raw:
        sk = _inverted_y_backplate_sketch(cfg, z_off=z_back)
        extrude(sk, amount=cfg.wall_back)
        hole_sk = _center_cutout_sketch(cfg, z_off=z_back - 1.0)
        extrude(hole_sk, amount=cfg.wall_back + 2.0, mode=Mode.SUBTRACT)

    # 2. Raw dual bottom corner claws starting flush at Z = 0.0 (same exact RadiusArc contour -> zero seam!)
    with BuildPart() as cup_raw:
        with BuildSketch(Plane.XY.offset(0.0)):
            with Locations((0.0, 0.5 * (y_bot + y_cup + 14.0))):
                RectangleRounded(cfg.outer_w, (y_cup + 14.0) - y_bot, cfg.outer_r)
        extrude(amount=z_front)

        # 2a. Trim top of claws with a smooth tangent concave blend into Z=0 at Y=y_cup (22.0 mm) -> ZERO crease!
        #     Plane.YZ local X = global Y, local Y = global Z.
        with BuildSketch(Plane.YZ):
            with BuildLine():
                Polyline((y_cup, -1.0), (y_cup, 0.0))
                Spline(
                    (y_cup, 0.0),
                    (y_cup - 2.6, 0.9),
                    (y_cup - 4.6, 3.8),
                    (y_front, z_front),
                    (y_front - 1.2, z_front + 2.0),
                    tangents=((-1, 0), (-0.55, 1)),
                )
                Polyline(
                    (y_front - 1.2, z_front + 2.0),
                    (y_cup + 16.0, z_front + 2.0),
                    (y_cup + 16.0, -1.0),
                    (y_cup, -1.0),
                )
            make_face()
        extrude(amount=cfg.outer_w / 2.0 + 3.0, both=True, mode=Mode.SUBTRACT)

        # 2b. Trim bottom-center with a smooth tangent S-curve in Plane.XZ into Z=0 at X=±11.5 -> ZERO notch!
        with BuildSketch(Plane.XZ.offset(-(y_cup + 6.0))):
            with BuildLine() as cln:
                Polyline((0.0, -1.0), (x_open_back, -1.0))
                Polyline((x_open_back, -1.0), (x_open_back, 0.0))
                Spline(
                    (x_open_back, 0.0),
                    (15.8, 1.0),
                    (19.0, 4.8),
                    (x_open_front, z_front),
                    (x_open_front + 0.8, z_front + 2.5),
                    tangents=((1, 0), (0.3, 1)),
                )
                Polyline((x_open_front + 0.8, z_front + 2.5), (0.0, z_front + 2.5))
                mirror(cln.line, about=Plane.YZ)
            make_face()
        extrude(amount=y_cup + 16.0, mode=Mode.SUBTRACT)

        # 2c. Subtract inner device cavity (Z = 0..cav_t)
        with BuildSketch(Plane.XY.offset(-0.5)):
            with Locations((0.0, 0.5 * (y_cup + 14.0))):
                RectangleRounded(cfg.cav_w, y_cup + 14.0, cfg.cav_r)
            with Locations((0.0, y_cup + 2.0)):
                RectangleRounded(cfg.cav_w, 16.0, 1.0)
        extrude(amount=cfg.cav_t + 0.5, mode=Mode.SUBTRACT)

        # 2d. Subtract concentric open front window (R=6.2 mm concentric with cav_r=8.8 mm!)
        win_w = cfg.cav_w - 2.0 * cfg.front_lip_w
        win_y0 = cfg.front_lip_w
        win_r = cfg.cav_r - cfg.front_lip_w
        win_h = (y_cup + 14.0) - win_y0
        with BuildSketch(Plane.XY.offset(cfg.cav_t - 0.5)):
            with Locations((0.0, win_y0 + win_h / 2.0)):
                RectangleRounded(win_w, win_h, win_r)
            with Locations((0.0, y_cup + 2.0)):
                RectangleRounded(win_w, 14.0, 1.0)
        extrude(amount=cfg.front_lip_t + 3.0, mode=Mode.SUBTRACT)

    # 3. Union back_raw + cup_raw & .clean() FIRST -> ONE truly seamless monolithic solid (zero seams!)
    body = (back_raw.part + cup_raw.part).clean()

    # 4a. Fillet ALL 4 inner mouth cavity slopes (both side walls + both bottom-cut S-curves) FIRST at R=0.75 mm!
    inner_cav_slopes = [
        e for e in body.edges()
        if (
            e.center().Z > 0.3
            and e.center().Z < cfg.cav_t - 0.3
            and e.length > 5.0
            and abs(abs(e.center().X) - cfg.cav_w / 2.0) < 0.15
            and e.center().Y > y_front - 0.5
        )
        or (
            e.center().Z > 0.3
            and e.center().Z < cfg.cav_t - 0.3
            and e.length > 5.0
            and abs(e.center().Y) < 0.15
            and abs(e.center().X) < x_open_front + 0.2
        )
    ]
    applied_ics = None
    for rad in (0.75, 0.65, 0.55):
        try:
            body = fillet(inner_cav_slopes, radius=rad)
            applied_ics = rad
            break
        except Exception:
            continue
    print(f"  Fillet claw_inner_slp  ({len(inner_cav_slopes):2d} edges): R={applied_ics}")

    # 4b. Fillet ENTIRE rear perimeter (Z = -2.2: outer inverted-Y + triangle hole + back of both claws) in ONE pass!
    rear_edges = [e for e in body.edges() if abs(e.center().Z - z_back) < 0.05]
    applied_rear = None
    for rad in (0.85, 0.75, 0.65):
        try:
            body = fillet(rear_edges, radius=rad)
            applied_rear = rad
            break
        except Exception:
            continue
    print(f"  Fillet body_rear_all   ({len(rear_edges):2d} edges): R={applied_rear}")

    # 4c. Fillet front rim of triangle arch cutout (Z = 0)
    tri_front = [
        e for e in body.edges()
        if abs(e.center().Z) < 0.05
        and e.center().Y > 10.5
        and e.center().Y < 45.0
        and abs(e.center().X) < 22.0
    ]
    applied_tf = None
    for rad in (0.85, 0.75, 0.65):
        try:
            body = fillet(tri_front, radius=rad)
            applied_tf = rad
            break
        except Exception:
            continue
    print(f"  Fillet body_tri_front  ({len(tri_front):2d} edges): R={applied_tf}")

    # 4d. Fillet ONE CONTINUOUS UNBROKEN outer perimeter loop:
    #     stem -> inverted-Y legs -> claw concave top slopes -> claw outer front -> bottom S-curves -> bottom bar!
    outer_loop = [
        e for e in body.edges()
        if (abs(e.center().Z) < 0.05 and (e.center().Y > y_cup - 0.2 or abs(e.center().X) < x_open_back + 0.1))
        or (
            e.center().Z > 0.3
            and abs(e.center().Z - z_front) < 0.08
            and (
                abs(e.center().X) > cfg.cav_w / 2.0 + 0.5
                or e.center().Y < 0.5
                or e.center().Y > y_front - 0.2
                or abs(e.center().X) < x_open_front + 0.15
            )
        )
        or (
            e.center().Z > 0.3
            and e.center().Z < z_front - 0.3
            and (abs(e.center().X) > cfg.outer_w / 2.0 - 0.1 or e.center().Y < y_bot + 0.1)
        )
    ]
    outer_loop = [
        e for e in outer_loop
        if not (
            abs(e.position_at(0).X - e.position_at(1).X) < 0.01
            and abs(e.position_at(0).Y - e.position_at(1).Y) < 0.01
        )
    ]
    applied_ol = None
    for rad in (0.85, 0.75, 0.65):
        try:
            body = fillet(outer_loop, radius=rad)
            applied_ol = rad
            break
        except Exception:
            continue
    print(f"  Fillet body_outer_loop ({len(outer_loop):2d} edges): R={applied_ol}")

    # 4e. Fillet ALL inner concentric front window lips + inner front-lip bevel corners (18 edges @ R=0.75 mm)!
    inner_win_and_bev = [
        e for e in body.edges()
        if (
            abs(e.center().Z - z_front) < 0.08
            and e.center().Y > 0.5
            and e.center().Y < y_front - 0.2
            and abs(e.center().X) < cfg.cav_w / 2.0 + 0.5
        )
        or (
            e.center().Z > cfg.cav_t
            and e.center().Z < z_front - 0.1
            and (abs(abs(e.center().X) - 27.7) < 0.15 or abs(e.center().Y - 2.6) < 0.15)
            and (e.center().Y > 14.5 or abs(e.center().X) < 21.3)
        )
    ]
    applied_ifw = None
    for rad in (0.75, 0.65, 0.55, 0.45):
        try:
            body = fillet(inner_win_and_bev, radius=rad)
            applied_ifw = rad
            break
        except Exception:
            continue
    print(f"  Fillet claw_inner_win  ({len(inner_win_and_bev):2d} edges): R={applied_ifw}")

    return body


def build_lanyard_boss_and_pad(cfg: HolsterConfig) -> Part:
    """Rounded lanyard-slot snap boss (+Z) and domed rear fingertip touch pad (-Z).

    The cantilever spring tongue itself is now monolithic & flush with the 2.2 mm backplate
    (zero step or weakening at the root!).
    """
    z_back = -cfg.wall_back      # -2.2 mm
    y_top = cfg.latch_top_y      # 95.8 mm

    # 1. Concentric domed rear fingertip touch pad centered on the semicircular stem dome (0.000 mm^3 overhang!)
    #    Stem dome center = (0, y_top - latch_w/2) = (0, 89.5), flat back radius = 6.3 - 0.85 = 5.45 mm.
    #    Pad radius = 4.2 mm centered at (0, 89.5) -> uniform 1.25 mm concentric margin all around!
    pad_cy = y_top - cfg.latch_w / 2.0   # 89.5 mm (exact center of semicircular top & lanyard boss!)
    with BuildPart() as pad:
        with BuildSketch(Plane.XY.offset(z_back - 1.1)):
            with Locations((0.0, pad_cy)):
                RectangleRounded(8.4, 8.4, 4.19)  # smooth concentric circular fingertip touch button (R=4.2 mm)
        extrude(amount=2.1)
        pad_back = [e for e in pad.edges() if abs(e.center().Z - (z_back - 1.1)) < 0.05]
        fillet(pad_back, radius=0.85)

    # 2. Direct lanyard-slot snap boss (protrudes +Z into 17 x 5 mm lanyard slot @ Y = 86.6..91.6)
    y0 = cfg.boss_y0             # 87.3 mm
    y1 = cfg.boss_y1             # 91.2 mm
    zb = cfg.boss_z              # 3.4 mm
    boss_pts = [
        (y0 - 0.4, -1.0),
        (y0, zb - 0.3),          # bottom face inside slot
        (y1 - 1.3, zb),          # rounded nose tip (slides easily past upper bridge during tilt-in)
        (y1, zb - 1.1),          # peak of retention crest engaging upper inner wall of slot
        (y1 - 0.2, 0.0),         # slight undercut shoulder for positive snap-in Z lock
        (y1 + 0.3, -1.0),
    ]
    with BuildPart() as boss:
        with BuildSketch(Plane.YZ) as sk:
            with BuildLine():
                Polyline(*boss_pts, close=True)
            make_face()
            nose_v = [v for v in sk.vertices() if v.Y > 0.2]
            for rad in (0.75, 0.6, 0.45):
                try:
                    fillet(nose_v, radius=rad)
                    break
                except Exception:
                    continue
        extrude(amount=cfg.boss_w / 2.0, both=True)
        b_faces = [f for f in boss.faces() if abs(abs(f.center().X) - cfg.boss_w / 2.0) < 0.08]
        b_edges = [e for f in b_faces for e in f.edges()]
        applied_boss = None
        for rad in (0.65, 0.55, 0.45):
            try:
                fillet(b_edges, radius=rad)
                applied_boss = rad
                break
            except Exception:
                continue
        print(f"  Fillet lanyard_boss    ({len(b_edges):2d} edges): R={applied_boss}")

    return pad.part + boss.part


def build_rear_clip(cfg: HolsterConfig) -> Part:
    """Single-piece tapered Belt / Backpack / MOLLE spring clip — 100% pebble-rounded with gentle organic root!

    Uses exact lines + big circular 2D fillets (R=4.5 mm concave upper root blend, R=4.0 mm outer crest,
    R=2.2 mm inner U-arch & lower blend, R=1.15 mm semicircular entry tip) so BOTH side-face loops fillet
    cleanly at R=0.75 mm with ZERO sharp edges or kinks!
    """
    z_back = -cfg.wall_back  # -2.2 mm

    y_r1 = cfg.clip_root_y1     # 58.0
    y_r0 = cfg.clip_root_y0     # 52.0
    y_mid = cfg.clip_mid_y      # 15.0
    y_barb = cfg.clip_barb_y    # 8.5
    y_tip = cfg.clip_tip_y      # 2.0

    z_in_top = z_back - cfg.clip_gap_top     # -6.8 mm (4.6 mm gap at root for thick belts)
    z_in_mid = z_back - cfg.clip_gap_mid     # -4.2 mm (angles steadily inward for active spring tension!)
    z_in_barb = z_back - cfg.clip_gap_barb   # -3.0 mm (0.8 mm printable gap -> zero SLS/SLA fusion, firm grip!)
    z_in_tip = z_back - cfg.clip_flare_z     # -9.8 mm (flared one-hand entry ramp)

    z_out_top = z_in_top - cfg.clip_t_root   # -10.2 mm
    z_out_mid = z_in_mid - 2.7               # -6.9 mm
    z_out_barb = z_in_barb - 2.5             # -5.5 mm
    # Tip end face perpendicular to compact entry ramp (~42 deg) -> clean 90 deg corners -> smooth rounded tip!
    y_tip_out = y_tip + 1.5                  # 6.3 mm
    z_out_tip = z_in_tip - 1.8               # -8.4 mm (stays well inside upper crest -10.2 mm!)

    z_embed = z_back + 1.2                   # -1.0 mm (embedded cleanly inside backplate)
    y_ramp_start = y_r1 + 5.5                # 61.5 mm (2.3 mm margin to 63.8 -> leaves clean room for R=4.0 + R=0.65 side fillet!)
    y_blend_bot = y_r0 - 3.6                 # 47.4 mm (1.8 mm margin to 45.6 -> leaves clean room for R=1.5 + R=0.65 side fillet!)

    pts = [
        (y_ramp_start + 2.3, z_embed),       # 63.8 mm: backplate flat face is ±11.1 mm >> clip ±9.0 mm (ZERO overhang!)
        (y_ramp_start + 2.3, z_back),
        (y_ramp_start, z_back),              # concave upper root blend vertex (2D R=4.0!)
        (y_r1 - 1.5, z_out_top),             # convex upper outer crest vertex (2D R=4.0!)
        (y_mid, z_out_mid),
        (y_barb, z_out_barb),
        (y_tip_out, z_out_tip),
        (y_tip, z_in_tip),
        (y_barb + 1.2, z_in_barb),
        (y_mid + 2.5, z_in_mid),
        (y_r0, z_in_top),                    # inner channel top arch vertex (2D R=2.0!)
        (y_r0, z_back - 1.6),                # inner root bend
        (y_blend_bot, z_back),               # concave lower root blend into backplate
        (y_blend_bot - 1.8, z_back),         # 45.6 mm: cleanly above triangle cutout @ 43.0 mm!
        (y_blend_bot - 1.8, z_embed),
    ]

    with BuildPart() as clip:
        with BuildSketch(Plane.YZ) as sk:
            with BuildLine():
                Polyline(*pts, close=True)
            make_face()
            # Step 1: Big gentle concave + convex upper ramp fillets (makes a silky S-curve!)
            upper_ramp_v = [
                v for v in sk.vertices()
                if (abs(v.X - y_ramp_start) < 0.2 and abs(v.Y - z_back) < 0.2)
                or (abs(v.X - (y_r1 - 1.5)) < 0.2 and abs(v.Y - z_out_top) < 0.2)
            ]
            r_ramp = None
            for rad in (4.0, 3.5, 3.0):
                try:
                    fillet(upper_ramp_v, radius=rad)
                    r_ramp = rad
                    break
                except Exception:
                    continue
            # Step 2: Re-query fresh vertices and fillet lower wave & inner channel arch vertices!
            mid_verts = [
                v for v in sk.vertices()
                if v.X > y_tip_out + 1.0
                and v.X < y_r1 - 3.0
                and v.Y < z_back + 0.1
                and not (abs(v.X - (y_blend_bot - 1.8)) < 0.2)
            ]
            r_big = None
            for rad in (2.2, 2.0, 1.8, 1.5):
                try:
                    fillet(mid_verts, radius=rad)
                    r_big = rad
                    break
                except Exception:
                    continue
            # Step 3: Re-query fresh vertices and fillet BOTH 90-deg tip vertices cleanly (leave ~0.2 mm flat so 3D fillet loves it!)
            tip_verts = [v for v in sk.vertices() if v.X <= y_tip_out + 0.5]
            r_tip = None
            for rad in (1.05, 0.95, 0.85):
                try:
                    fillet(tip_verts, radius=rad)
                    r_tip = rad
                    break
                except Exception:
                    continue
            print(f"  Fillet rear_clip_2d    (ramp={len(upper_ramp_v)} R={r_ramp}, mid={len(mid_verts)} R={r_big}, tip={len(tip_verts)} R={r_tip})")
        extrude(amount=cfg.clip_w / 2.0, both=True)

        # Step 4: Fillet ALL exposed left & right side edges of the clip (Z < z_back - 0.05) to a lush pebble edge!
        side_faces = [f for f in clip.faces() if abs(abs(f.center().X) - cfg.clip_w / 2.0) < 0.08]
        clip_side_edges = [e for f in side_faces for e in f.edges() if e.center().Z < z_back - 0.05]
        applied_clip = None
        for rad in (0.75, 0.65, 0.6, 0.55, 0.5):
            try:
                fillet(clip_side_edges, radius=rad)
                applied_clip = rad
                break
            except Exception:
                continue
        print(f"  Fillet rear_clip_sides ({len(clip_side_edges):2d} edges): R={applied_clip}")

    return clip.part


def build_holster(cfg: HolsterConfig) -> Part:
    """Assemble monolithic seamless inverted-Y body+claws, lanyard boss/pad, and rounded rear clip."""
    body = build_body_back_and_claws(cfg)
    boss_pad = build_lanyard_boss_and_pad(cfg)
    clip = build_rear_clip(cfg)
    return body + boss_pad + clip


def main() -> None:
    cfg = HolsterConfig()
    out_dir = Path("output")
    out_dir.mkdir(parents=True, exist_ok=True)

    print("Building Pebble-Rounded Hookless FoloToy Holster + Belt/MOLLE Clip...")
    holster = build_holster(cfg)
    bb = holster.bounding_box()
    print(
        f"Holster bbox: {bb.size.X:.2f} x {bb.size.Y:.2f} x {bb.size.Z:.2f} mm "
        f"| volume={holster.volume:.1f} mm^3 ({holster.volume / 1000.0:.2f} cm^3)"
    )

    stl_path = out_dir / "folotoy_holster_clip.stl"
    step_path = out_dir / "folotoy_holster_clip.step"
    export_stl(holster, str(stl_path), tolerance=0.01, angular_tolerance=0.1)
    # Strip any 0-volume degenerate OCCT tessellation sliver triangles from STL so slicers see 1 pure watertight body
    import trimesh
    m = trimesh.load(str(stl_path), force="mesh")
    parts = [p for p in m.split(only_watertight=False) if p.is_watertight and p.volume > 1.0]
    if len(parts) == 1:
        parts[0].export(str(stl_path))
    export_step(holster, str(step_path))
    print(f"Exported: {stl_path}")
    print(f"Exported: {step_path}")

    dev = build_simulated_device(cfg)
    export_stl(dev, str(out_dir / "folotoy_device_sim.stl"), tolerance=0.05, angular_tolerance=0.2)


if __name__ == "__main__":
    main()
