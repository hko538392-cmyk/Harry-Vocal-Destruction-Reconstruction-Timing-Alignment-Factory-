"""Renders HVDA's UI bitmaps (faceplate, bezel, button states, wells, knob, LEDs, screw) at 2x, with the
materials and lights of the approved window mockup (hvda_ui.py).

Run from anywhere:
    /Applications/Blender.app/Contents/MacOS/Blender --background --factory-startup \
        --python plugin/editor/ui/assets/render_assets.py -- [out_dir] [samples] [name ...]
out_dir defaults to this script's folder. The outputs are committed and embedded with juce_add_binary_data.

Coordinates are logical plug-in pixels: x from the left, y from the top of each asset's canvas; z is height.
Cut-out assets are rendered on transparent film over a shadow catcher, so they carry their own soft shadow.
Layout numbers the C++ relies on (canvas size, margins) are mirrored in ../Skin.cpp."""
import bpy, bmesh, math, os, sys
import numpy as np
from mathutils import Vector

argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
OUT = os.path.abspath(argv[0]) if argv else os.path.dirname(os.path.abspath(__file__))
SAMPLES = int(argv[1]) if len(argv) > 1 else 128
ONLY = argv[2:]
SCALE = 2
CORAL = "#ff7a59"

W = H = 100  # canvas of the asset being built
AT = (550, 350)  # where the canvas centre sat in the 1100 x 700 mockup: reflections match the approved render
sc = None
_mats = {}


def B(x, y, z=0.0):
    return ((x - W / 2 + AT[0] - 550) / 100.0, (350 - AT[1] + H / 2 - y) / 100.0, z / 100.0)


def lin(h, a=1.0):
    h = h.lstrip("#")
    f = lambda c: c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    return tuple(f(int(h[i:i + 2], 16) / 255.0) for i in (0, 2, 4)) + (a,)


def mat(name, color, metal=0.0, rough=0.5, emit=0.0, aniso=0.0, grain=0.0):
    if name in _mats:
        return _mats[name]
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    p = nt.nodes["Principled BSDF"]
    p.inputs["Base Color"].default_value = lin(color)
    p.inputs["Metallic"].default_value = metal
    p.inputs["Roughness"].default_value = rough
    if aniso:
        p.inputs["Anisotropic"].default_value = aniso
    if emit:
        p.inputs["Base Color"].default_value = (0, 0, 0, 1)
        p.inputs["Specular IOR Level"].default_value = 0.0
        p.inputs["Emission Color"].default_value = lin(color)
        p.inputs["Emission Strength"].default_value = emit
    if grain:
        tc = nt.nodes.new("ShaderNodeTexCoord")
        mp = nt.nodes.new("ShaderNodeMapping")
        mp.inputs["Scale"].default_value = (1.5, 260.0, 260.0)  # stretched: brushed along x
        nz = nt.nodes.new("ShaderNodeTexNoise")
        nz.inputs["Scale"].default_value = 1.0
        bp = nt.nodes.new("ShaderNodeBump")
        bp.inputs["Strength"].default_value = grain
        bp.inputs["Distance"].default_value = 0.004
        nt.links.new(tc.outputs["Object"], mp.inputs["Vector"])
        nt.links.new(mp.outputs["Vector"], nz.inputs["Vector"])
        nt.links.new(nz.outputs["Fac"], bp.inputs["Height"])
        nt.links.new(bp.outputs["Normal"], p.inputs["Normal"])
    _mats[name] = m
    return m


def ink(color, strength=1.0):
    return mat("ink%s%.2f" % (color, strength), color, rough=1.0, emit=strength)


def link(o):
    sc.collection.objects.link(o)
    return o


def prism(name, pts, z0, z1, m, bevel=0.0, smooth=True):
    bm = bmesh.new()
    vs = [bm.verts.new(B(x, y, z0)) for x, y in pts]
    face = bm.faces.new(vs)
    face.normal_update()
    if face.normal.z < 0:
        face.normal_flip()
    ext = bmesh.ops.extrude_face_region(bm, geom=[face])
    up = [v for v in ext["geom"] if isinstance(v, bmesh.types.BMVert)]
    bmesh.ops.translate(bm, verts=up, vec=(0, 0, (z1 - z0) / 100.0))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    o = link(bpy.data.objects.new(name, me))
    me.materials.append(m)
    if bevel:
        md = o.modifiers.new("bevel", "BEVEL")
        md.width = bevel / 100.0
        md.segments = 3
        md.limit_method = "ANGLE"
        md.angle_limit = math.radians(50)
        if smooth:
            for poly in me.polygons:
                poly.use_smooth = True
    return o


def rrect(x, y, w, h, r, n=8):
    r = min(r, w / 2, h / 2)
    pts = []
    for cx, cy, a0 in ((x + w - r, y + r, -90), (x + w - r, y + h - r, 0), (x + r, y + h - r, 90), (x + r, y + r, 180)):
        for i in range(n + 1):
            a = math.radians(a0 + 90 * i / n)
            pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def slab(x, y, w, h, z0, z1, m, r=4, bevel=1.0):
    return prism("slab", rrect(x, y, w, h, r), z0, z1, m, bevel)


def disc(cx, cy, r, z0, z1, m, bevel=0.0, n=96):
    return prism("disc", [(cx + r * math.cos(2 * math.pi * i / n), cy + r * math.sin(2 * math.pi * i / n)) for i in range(n)], z0, z1, m, bevel)


def line(pts, z, color, width=1.4, strength=1.0):
    cu = bpy.data.curves.new("line", "CURVE")
    cu.dimensions = "3D"
    cu.bevel_depth = width / 200.0
    cu.bevel_resolution = 2
    cu.use_fill_caps = True
    sp = cu.splines.new("POLY")
    sp.points.add(len(pts) - 1)
    for i, (x, y) in enumerate(pts):
        sp.points[i].co = (*B(x, y, z), 1)
    cu.materials.append(ink(color, strength))
    return link(bpy.data.objects.new("line", cu))


# materials of the approved mockup
def face():
    return mat("face", "#2b3440", metal=0.85, rough=0.42, grain=0.55)


def bezel():
    return mat("bezel", "#59636f", metal=1.0, rough=0.28)


def well():
    return mat("well", "#05080b", rough=0.6)


def cap(color="#39434f"):
    return mat("cap" + color, color, metal=0.8, rough=0.35)


def area(name, loc, energy, size, color):
    l = bpy.data.lights.new(name, "AREA")
    l.energy, l.size, l.color = energy, size, color
    o = link(bpy.data.objects.new(name, l))
    o.location = loc
    o.rotation_euler = (-Vector(loc)).to_track_quat("-Z", "Y").to_euler()
    return o


def render(name, w, h, build, transparent=True, catcher=True, jpeg=False, at=(550, 350)):
    global W, H, AT, sc
    if ONLY and name not in ONLY:
        return
    bpy.ops.wm.read_factory_settings(use_empty=True)
    _mats.clear()
    sc = bpy.context.scene
    W, H, AT = w, h, at
    build()
    if catcher:
        floor = prism("catcher", [(-w, -h), (2 * w, -h), (2 * w, 2 * h), (-w, 2 * h)], -1.0, -0.2, mat("floor", "#808080", rough=1.0))
        floor.is_shadow_catcher = True
    cam = bpy.data.cameras.new("cam")
    cam.type = "ORTHO"
    cam.ortho_scale = max(w, h) / 100.0
    co = link(bpy.data.objects.new("cam", cam))
    co.location = (*B(w / 2, h / 2)[:2], 20)
    sc.camera = co
    area("key", (-5.0, 4.5, 4.0), 330, 2.6, (1.0, 0.94, 0.88))
    area("fill", (6.5, 0.5, 4.5), 130, 5.0, (0.74, 0.84, 1.0))
    area("rim", (1.0, -5.5, 2.5), 90, 3.0, (1.0, 0.72, 0.62))
    world = bpy.data.worlds.new("w")
    sc.world = world
    world.use_nodes = True
    bg = world.node_tree.nodes["Background"]
    bg.inputs["Color"].default_value = (0.10, 0.12, 0.15, 1)
    bg.inputs["Strength"].default_value = 1.0
    sc.render.engine = "CYCLES"
    try:
        prefs = bpy.context.preferences.addons["cycles"].preferences
        prefs.compute_device_type = "METAL"
        prefs.get_devices()
        for d in prefs.devices:
            d.use = True
        sc.cycles.device = "GPU"
    except Exception as e:
        print("GPU unavailable:", e)
    sc.cycles.samples = SAMPLES
    sc.cycles.use_denoising = True
    sc.view_settings.view_transform = "Standard"
    sc.render.film_transparent = transparent
    sc.render.resolution_x, sc.render.resolution_y = w * SCALE, h * SCALE
    s = sc.render.image_settings
    if jpeg:
        s.file_format, s.color_mode, s.quality = "JPEG", "RGB", 90
    else:
        s.file_format, s.color_mode, s.compression = "PNG", "RGBA", 100
    sc.render.filepath = os.path.join(OUT, name + (".jpg" if jpeg else ".png"))
    bpy.ops.render.render(write_still=True)
    if transparent:
        clean_alpha(sc.render.filepath)
    print("RENDERED", sc.render.filepath)


def clean_alpha(path):
    """The shadow catcher leaves a faint veil over the whole canvas, which would show as a box around the
    sprite. Subtract it (the level at the canvas edge) and feather the outermost pixels to nothing."""
    img = bpy.data.images.load(path)
    w, h = img.size
    px = np.empty(w * h * 4, dtype=np.float32)
    img.pixels.foreach_get(px)
    px = px.reshape(h, w, 4)
    a = px[:, :, 3]
    edge = np.concatenate([a[0], a[-1], a[:, 0], a[:, -1]])
    veil = float(np.percentile(edge, 75))
    a = np.clip((a - veil) / max(1e-6, 1.0 - veil), 0.0, 1.0)
    yy, xx = np.mgrid[0:h, 0:w]
    dist = np.minimum(np.minimum(xx, w - 1 - xx), np.minimum(yy, h - 1 - yy))
    feather = np.clip(dist / (6.0 * SCALE), 0.0, 1.0)
    px[:, :, 3] = np.where(a < 0.98, a * feather, a)
    img.pixels.foreach_set(px.ravel())
    img.filepath_raw = path
    img.file_format = "PNG"
    img.save()


# ---------------------------------------------------------------- assets
render("faceplate", 1100, 700, lambda: slab(-30, -30, 1160, 760, -40, 0, face(), r=20, bevel=3),
       transparent=False, catcher=False, jpeg=True)


def build_bezel():  # 160 x 160 frame (8 px) on a 180 canvas: nine-sliced around the screen
    sx, sy, s = 18, 18, 144
    for bx, by, bw, bh in ((sx - 8, sy - 8, s + 16, 8), (sx - 8, sy + s, s + 16, 8), (sx - 8, sy, 8, s), (sx + s, sy, 8, s)):
        slab(bx, by, bw, bh, 0, 8, mat("bezellit", "#8b96a4", metal=1.0, rough=0.34), r=3, bevel=2.2)


render("bezel", 180, 180, build_bezel, at=(300, 150))


def button(color, top):  # 64 x 32 cap with an 8 px margin
    return lambda: slab(8, 8, 64, 32, 0, top, cap(color), r=6, bevel=min(2.0, top * 0.6))


render("button_up", 80, 48, button("#39434f", 7.0), at=(617, 34))
render("button_over", 80, 48, button("#4a5767", 7.0), at=(617, 34))
render("button_down", 80, 48, button("#2a323d", 2.5), at=(617, 34))
# recessed read-out: 64 x 40 with an 8 px margin
render("well", 80, 56, lambda: slab(8, 8, 64, 40, 0, 2.5, well(), r=7, bevel=1.5), at=(954, 357))


def build_knob():  # radius-76 knob without its pointer (drawn in code) on a 168 canvas
    kx = ky = 84
    alu = mat("alu", "#c9ced3", metal=1.0, rough=0.26, aniso=0.85)
    grip = mat("grip", "#1b2027", metal=0.9, rough=0.32)
    disc(kx, ky, 76, 0, 5, well(), bevel=1.5)
    disc(kx, ky, 72, 5, 12, bezel(), bevel=3)
    knurl = []
    for i in range(288):  # 72 flutes
        a = 2 * math.pi * i / 288
        r = 62 + 2.6 * math.cos(a * 72)
        knurl.append((kx + r * math.cos(a), ky + r * math.sin(a)))
    prism("knurl", knurl, 12, 40, grip, bevel=1.6, smooth=False)
    disc(kx, ky, 54, 40, 47, alu, bevel=4, n=160)
    for r in range(6, 50, 3):  # turned rings on the cap
        line([(kx + r * math.cos(2 * math.pi * i / 96), ky + r * math.sin(2 * math.pi * i / 96)) for i in range(97)], 46.9, "#8d949c", 0.35, 0.55)


render("knob", 168, 168, build_knob, at=(954, 206))


def led(on):
    def build():
        disc(8, 8, 4.6, 0, 1.0, well(), n=32)
        disc(8, 8, 2.8, 1.0, 1.7, ink(CORAL, 1.25) if on else mat("ledoff", "#4a5562", rough=0.3), n=32)
    return build


render("led_on", 16, 16, led(True), at=(900, 130))
render("led_off", 16, 16, led(False), at=(900, 130))


def build_screw():
    disc(10, 10, 6, 0, 2.2, bezel(), bevel=1.0, n=40)
    a = math.radians(35)
    prism("slot", [(10 + math.cos(a + d) * 4.6, 10 + math.sin(a + d) * 4.6) for d in (0.2, -0.2, math.pi + 0.2, math.pi - 0.2)], 2.2, 2.5, well())


render("screw", 20, 20, build_screw, at=(60, 40))
