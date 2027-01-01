"""Parametric dimensions for the FoloToy Pebble-Rounded Holster & Belt/MOLLE Clip.

Insert method: Drop bottom into smooth lower cup -> tilt top back -> top-center cantilever
spring arm snaps its rounded retention boss directly into FoloToy's 17x5 mm lanyard slot
(no bulky over-the-top hook, ZERO contact with left/right side buttons!).
Works both Screen-Out and Screen-In (symmetrical device + through-hole lanyard slot).

Material target: SLS/MJF Nylon (PA12) or SLA Tough Resin (single-piece, zero metal parts).
All units in millimeters (mm).

Coordinate convention (front of FoloToy facing +Z):
  X: width  (0 = center; left = -30.0, right = +30.0)
  Y: height (0 = device bottom edge; top = +95.0)
  Z: depth  (0 = device back surface; front face = +8.5; backplate/clip in -Z)
"""

from dataclasses import dataclass


@dataclass
class HolsterConfig:
    # --- FoloToy Device Dimensions (Official spec: 60 x 95 x 8.5 mm, 50 g) ---
    dev_w: float = 60.0
    dev_h: float = 95.0
    dev_t: float = 8.5
    dev_corner_r: float = 8.5

    # --- Lanyard Slot (measured from orthographic spec: 17 x 5 mm @ Y=86.6..91.6) ---
    lanyard_w: float = 17.0
    lanyard_h: float = 5.0
    lanyard_y_center: float = 89.1

    # --- Clearance (tuned for SLS PA12 Nylon & SLA Tough Resin) ---
    clear_x: float = 0.30   # per side -> 60.60 mm cup width
    clear_z: float = 0.35   # total -> 8.85 mm cup depth

    # --- Shortened Lower Pocket / Bottom Cup (Y = 0..22 mm: low-profile, zero button/USB-C contact!) ---
    wall_back: float = 2.2       # uniform seamless backplate & spring tongue thickness (Z = -2.2..0.0)
    wall_side: float = 2.4       # smooth rounded side walls on lower cup
    wall_bottom: float = 2.6     # bottom ledge thickness (Y = -2.6..0.0)
    cup_height_y: float = 22.0   # low-profile side grip (well past 8.5 mm corner R, super sleek!)
    cup_front_y: float = 15.0    # smooth gentle downward sweep toward front lip (no sharp corners!)
    front_lip_w: float = 2.6     # slim side wrap on cup (clears front speaker @ 3.6 mm from right edge)
    front_lip_t: float = 2.2     # rounded front lip Z thickness
    bottom_lip_h: float = 3.0    # bottom front chin lip height (clears speaker @ Y=5.5 mm)

    # --- Inverted-Y Upper Spring Stem (Zero Side Wings, Zero Slots, Zero Button Contact!) ---
    latch_w: float = 12.6        # sleek single center inverted-Y stem (clears 17 mm lanyard slot generously)
    latch_arm_t: float = 2.2     # flush with wall_back -> monolithic, zero step / zero weakening!
    latch_top_y: float = 95.8    # smooth semicircular fingertip push pad flush with FoloToy top (95.0 mm)
    # Retention snap boss engaging FoloToy's 17 x 5 mm lanyard slot (Y = 86.6..91.6 mm)
    boss_w: float = 9.6          # sits cleanly inside flat front face of 12.6 mm semicircular stem (3.7 mm margin inside 17 mm slot!)
    boss_y0: float = 87.3        # bottom of boss (0.7 mm clear above 86.6 mm)
    boss_y1: float = 91.2        # top retention shoulder (grips 91.6 mm upper wall of lanyard slot)
    boss_z: float = 3.2          # protrudes smoothly into 8.5 mm through-hole slot (works both ways!)

    # --- Rear Integrated Belt / Backpack Ribbon / MOLLE Spring Clip (Inward-Tapered + Smooth Organic Root!) ---
    clip_w: float = 18.0         # sleek 18 mm width (sits generously inside inverted-Y hub & 1" MOLLE loops!)
    clip_root_y0: float = 51.0   # inner channel arch top (42.5 mm channel fits <=40 mm belts & 2 rows of MOLLE)
    clip_root_y1: float = 56.0   # outer crest top (gently ramps smoothly back into body up to Y=63.8 mm!)
    clip_mid_y: float = 15.0     # end of angled tension ramp
    clip_barb_y: float = 8.5     # inward pinch wave peak (pinches firmly against bottom rail @ 0.8 mm gap!)
    clip_tip_y: float = 4.8      # compact shortened entry tip (no bulky duckbill snag!)
    clip_gap_top: float = 4.6    # top channel gap at root (accommodates 4-4.5 mm thick belts cleanly)
    clip_gap_mid: float = 2.0    # angles steadily inward toward backplate -> active spring tension!
    clip_gap_barb: float = 0.8   # 0.8 mm printable gap (SLS/SLA fuse-free, grips 1.5 mm MOLLE firmly!)
    clip_t_root: float = 3.4     # tapered beam thickness at root (<0.8% strain at 4 mm belt!)
    clip_t_tip: float = 2.4      # smooth rounded semicircular tip thickness
    clip_flare_z: float = 4.4    # compact flared lead-in funnel (stays neatly inside clip Z profile!)

    # --- Derived properties ---
    @property
    def cav_w(self) -> float:
        return self.dev_w + 2.0 * self.clear_x

    @property
    def cav_t(self) -> float:
        return self.dev_t + self.clear_z

    @property
    def cav_r(self) -> float:
        return self.dev_corner_r + self.clear_x

    @property
    def outer_w(self) -> float:
        return self.cav_w + 2.0 * self.wall_side

    @property
    def outer_r(self) -> float:
        return self.cav_r + self.wall_side

    @property
    def front_z(self) -> float:
        return self.cav_t + self.front_lip_t
