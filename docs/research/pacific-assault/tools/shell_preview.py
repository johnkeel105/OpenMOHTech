#!/usr/bin/env python3
"""Shell_Start (Pacific Assault main-menu backdrop) preview renderer.

Parses, from extracted samples only (no game assets copied anywhere):
  samples/maps/Shell_Start.wld  - XML world: entity-group instances, prefabs, water, light
  samples/terrain/shell_start.ter - quadtree terrain meshes (see SHELL-RENDER.md)
  samples/maps/shell_start.bsp  - entity lump text: menu camera positions, sky, fog

Renders a software-rasterised preview from the stock singleplayer menu camera
(singleplayer_cam_pos_0 -> lookat_sp_cam_pos0) plus a top-down inset.
Terrain + water are real geometry; Granny prefabs/instances are AABB/billboard
proxies (no .gr2 geometry decoded), so coverage is partial by design.
"""
import math, os, struct, sys
import xml.etree.ElementTree as ET
import numpy as np
from PIL import Image, ImageDraw

BASE = os.path.dirname(os.path.abspath(__file__))
W, H = 1280, 800

# ---------- .ter ----------
def parse_ter(path):
    d = open(path, 'rb').read()
    ver, = struct.unpack_from('<I', d, 0)
    mins = struct.unpack_from('<3f', d, 4)
    scale = struct.unpack_from('<3f', d, 16)
    grid = struct.unpack_from('<2I', d, 28)
    off = 36 + grid[0] * grid[1]          # u8 per-cell layer (constant in samples)
    ndetail, = struct.unpack_from('<I', d, off); off += 4
    details = []
    for _ in range(ndetail):
        ln, = struct.unpack_from('<I', d, off); off += 4
        name = d[off:off + ln - 1].decode('latin1'); off += ln
        # trailing: u32 surface-type (first byte counted in ln) + f32 tile scale
        typ, = struct.unpack_from('<I', d, off - 1); off += 3
        tscale, = struct.unpack_from('<f', d, off); off += 4
        details.append((name, typ, tscale))
    # Leaf meshes: header i32 detail_idx, i32 -1, u32 idx_count, u32 vert_count,
    # u32 idx_bytes, u16 indices, u32 vert_bytes, 36-byte verts.
    # (Quadtree node headers between meshes are not needed for geometry.)
    meshes, pat, i = [], struct.pack('<III', 1536, 289, 3072), 0
    while True:
        i = d.find(pat, i)
        if i < 0:
            break
        if struct.unpack_from('<I', d, i + 12 + 3072)[0] == 289 * 36:
            detail_idx, _ = struct.unpack_from('<ii', d, i - 8)
            idx = np.frombuffer(d, '<u2', 1536, i + 12).astype(np.int32)
            raw = np.frombuffer(d, '<f4', 289 * 9, i + 16 + 3072).reshape(289, 9)
            pos = raw[:, :3].copy()
            world = np.empty_like(pos)
            world[:, 0] = mins[0] + pos[:, 0] * scale[0]
            world[:, 1] = mins[1] + pos[:, 1] * scale[1]
            world[:, 2] = mins[2] + pos[:, 2] * scale[2]
            meshes.append(dict(detail=detail_idx, verts=world, idx=idx,
                               uv_detail=raw[:, 3:5], uv_macro=raw[:, 5:7]))
        i += 1
    return dict(ver=ver, mins=mins, scale=scale, grid=grid,
                details=details, meshes=meshes)

# ---------- .wld ----------
def props(el):
    return {p.get('name'): (p.text or '').strip().strip('"') for p in el.findall('PROP')}

def parse_wld(path):
    root = ET.parse(path).getroot()
    instances, prefabs, water, light = [], [], None, None
    for e in root.iter('PERSISTENT'):
        cls, d = e.get('class'), props(e)
        if cls == 'OrientedClientEntityGroup':
            m = [float(x) for x in e.find("PROP[@name='m_transforms']/PROP").text.split()]
            instances.append((d['m_hagname'], np.array(m[12:15]), m))
        elif cls == 'NonOrientedClientEntityGroup':
            pts = [[float(x) for x in p.text.split()]
                   for p in e.find("PROP[@name='m_positions']")]
            # m_positions children alternate VECTOR3 / scalar; keep triples
            for p in pts:
                if len(p) >= 3 and any(p[:3]):  # array is capacity-padded with zeros
                    instances.append((d['m_hagname'], np.array(p[:3]), None))
        elif cls == 'GrannyPrefab':
            prefabs.append((d['model_name'],
                            np.array([float(x) for x in d['world_min'].split()]),
                            np.array([float(x) for x in d['world_max'].split()]),
                            np.array([float(x) for x in d['world_pos'].split()])))
        elif cls == 'WaterObjectDesc':
            water = d
        elif cls == 'PGlobalLight':
            light = d
    return instances, prefabs, water, light

# ---------- BSP entity lump (text key/values) ----------
def parse_bsp_entities(path):
    s = open(path, 'rb').read().decode('latin1')
    ents, i = [], s.find('"classname" "worldspawn"')
    start = s.rfind('{', 0, i)
    depth, cur = 0, None
    import re
    for line in s[start:].splitlines():
        line = line.strip('\x00 ')
        if line == '{':
            cur = {}; depth += 1
        elif line == '}':
            if cur is not None:
                ents.append(cur); cur = None
            depth -= 1
        elif cur is not None:
            m = re.match(r'"([^"]+)"\s+"([^"]*)"', line)
            if m:
                cur[m.group(1)] = m.group(2)
        elif ents and line:
            break
    return ents

# ---------- software raster ----------
def render(ter, instances, prefabs, water, cam, look, sun_dir):
    img = np.zeros((H, W, 3), np.float32)
    # sky gradient toward farplane colour (163,177,188)
    top = np.array([0.45, 0.62, 0.80]); hor = np.array([163, 177, 188]) / 255
    for y in range(H):
        t = y / H
        img[y, :, :] = top * (1 - t) + hor * t
    zbuf = np.full((H, W), 1e18, np.float32)

    fwd = look - cam; fwd /= np.linalg.norm(fwd)
    right = np.cross(fwd, [0, 0, 1]); right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    focal = (H / 2) / math.tan(math.radians(75) / 2)   # ~75deg vertical FOV guess

    def project(p):
        v = p - cam
        cz = v @ fwd
        if cz < 8:
            return None
        return (W / 2 + (v @ right) * focal / cz,
                H / 2 - (v @ up) * focal / cz, cz)

    tris = []  # (depth, pts2d, colour)
    sun = sun_dir / np.linalg.norm(sun_dir)
    for mesh in ter['meshes']:
        v, idx = mesh['verts'], mesh['idx'].reshape(-1, 3)
        for tri in idx:
            p = v[tri]
            n = np.cross(p[1] - p[0], p[2] - p[0])
            ln = np.linalg.norm(n)
            if ln == 0:
                continue
            n /= ln
            if n[2] < 0:
                n = -n
            h = p[:, 2].mean()
            # sand -> grass -> rock by height/slope (no textures decoded)
            if h < 430:
                base = np.array([0.55, 0.50, 0.38])      # wet sand / seabed
            elif h < 560:
                base = np.array([0.76, 0.68, 0.47])      # beach sand
            elif n[2] > 0.75:
                base = np.array([0.35, 0.48, 0.28])      # grass
            else:
                base = np.array([0.45, 0.42, 0.38])      # rock
            shade = 0.30 + 0.70 * max(0.0, n @ sun)
            tris.append((p, base * shade))
    # water plane (stock AABB from wld)
    wmin = np.array([float(x) for x in water['world_min'].split()])
    wmax = np.array([float(x) for x in water['world_max'].split()])
    wz = float(water['world_pos'].split()[2])
    # subdivide so perspective/depth sorting behaves
    for ix in range(24):
        for iy in range(24):
            x0 = wmin[0] + (wmax[0] - wmin[0]) * ix / 24
            x1 = wmin[0] + (wmax[0] - wmin[0]) * (ix + 1) / 24
            y0 = wmin[1] + (wmax[1] - wmin[1]) * iy / 24
            y1 = wmin[1] + (wmax[1] - wmin[1]) * (iy + 1) / 24
            quad = np.array([[x0, y0, wz], [x1, y0, wz], [x1, y1, wz], [x0, y1, wz]])
            for tri in ([0, 1, 2], [0, 2, 3]):
                tris.append((quad[tri], np.array([0.10, 0.32, 0.42])))

    drawn = 0
    for p, col in sorted(tris, key=lambda t: -np.linalg.norm(t[0].mean(0) - cam)):
        # clip polygon against near plane (cz >= 8) in camera space
        poly = list(p)
        clipped = []
        for a, b in zip(poly, poly[1:] + poly[:1]):
            da, db = (a - cam) @ fwd - 8, (b - cam) @ fwd - 8
            if da >= 0:
                clipped.append(a)
            if (da >= 0) != (db >= 0):
                clipped.append(a + (b - a) * (da / (da - db)))
        if len(clipped) < 3:
            continue
        for k in range(1, len(clipped) - 1):
            sub = [clipped[0], clipped[k], clipped[k + 1]]
            pts = [project(q) for q in sub]
            if any(q is None for q in pts):
                continue
            xs = [q[0] for q in pts]; ys = [q[1] for q in pts]
            if max(xs) < 0 or min(xs) > W or max(ys) < 0 or min(ys) > H:
                continue
            depth = np.mean([q[2] for q in pts])
            # fog toward farplane colour, farplane 10000
            fog = min(1.0, depth / 10000.0) ** 1.5
            c = col * (1 - fog) + hor * fog
            x0, x1 = max(0, int(min(xs))), min(W - 1, int(max(xs)) + 1)
            y0, y1 = max(0, int(min(ys))), min(H - 1, int(max(ys)) + 1)
            if x1 - x0 > 900 or y1 - y0 > 700:
                continue
            gx, gy = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
            (ax, ay), (bx, by), (cx, cy) = [(q[0], q[1]) for q in pts]
            den = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
            if den == 0:
                continue
            w0 = ((by - cy) * (gx - cx) + (cx - bx) * (gy - cy)) / den
            w1 = ((cy - ay) * (gx - cx) + (ax - cx) * (gy - cy)) / den
            w2 = 1 - w0 - w1
            mask = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
            sub_z = zbuf[y0:y1 + 1, x0:x1 + 1]
            mask &= depth < sub_z
            if mask.any():
                sub_z[mask] = depth
                img[y0:y1 + 1, x0:x1 + 1][mask] = c
                drawn += 1

    im = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8))
    dr = ImageDraw.Draw(im, 'RGBA')

    def depth_at(x, y):
        x, y = int(x), int(y)
        return zbuf[y, x] if 0 <= x < W and 0 <= y < H else 1e18

    # instance billboards (proxy sizes by category; .gr2 not decoded)
    def cat(name):
        n = name.lower()
        if 'tree' in n or 'palm' in n or 'bamboo' in n:
            return (26, 70, 30), 420, 90
        if 'bush' in n or 'grass' in n or 'plant' in n:
            return (40, 90, 40), 90, 110
        if 'sandbag' in n:
            return (120, 105, 70), 45, 130
        if 'dock' in n or 'tent' in n or 'surf' in n:
            return (110, 90, 60), 120, 300
        return (90, 90, 90), 80, 80

    shown = 0
    for name, pos, _m in sorted(instances, key=lambda t: -np.linalg.norm(t[1] - cam)):
        col, height, width = cat(name)
        base = project(pos); top_p = project(pos + [0, 0, height])
        if not base or not top_p or base[2] > 10000:
            continue
        if depth_at(base[0], base[1]) < base[2] - 60:
            continue
        hw = max(1.5, width * focal / base[2] / 2)
        dr.polygon([(base[0] - hw, base[1]), (base[0] + hw, base[1]),
                    (top_p[0] + hw * 0.35, top_p[1]), (top_p[0] - hw * 0.35, top_p[1])],
                   fill=col + (200,))
        shown += 1
    # prefab AABBs (tent, DUKW, bodies) as wireframe
    edges = [(0, 1), (1, 3), (3, 2), (2, 0), (4, 5), (5, 7), (7, 6), (6, 4),
             (0, 4), (1, 5), (2, 6), (3, 7)]
    for name, mn, mx, _pos in prefabs:
        if not name:
            continue
        corners = [np.array([x, y, z]) for z in (mn[2], mx[2])
                   for y in (mn[1], mx[1]) for x in (mn[0], mx[0])]
        pts = [project(c) for c in corners]
        if any(p is None for p in pts):
            continue
        for a, b in edges:
            dr.line([pts[a][:2], pts[b][:2]], fill=(255, 210, 60), width=2)
        cx = np.mean([p[0] for p in pts]); cy = min(p[1] for p in pts)
        if 0 < cx < W and 0 < cy < H:
            dr.text((cx - 60, cy - 14), os.path.basename(name), fill=(255, 230, 150))
    return im, drawn, shown

def inset(im, ter, instances, prefabs, cam, look):
    """Top-down map inset, world x/y in [-3500, 4500] x [-3500, 2500]."""
    S, ox, oy = 300, W - 316, 16
    dr = ImageDraw.Draw(im, 'RGBA')
    dr.rectangle([ox - 4, oy - 4, ox + S + 4, oy + S + 18], fill=(10, 14, 18, 215))
    def mp(x, y):
        return (ox + (x + 3500) / 8000 * S, oy + S - (y + 3500) / 6000 * S)
    for mesh in ter['meshes']:
        v = mesh['verts']
        # 4x4 blocks of the 17x17 grid, coloured by mean height
        grid = v.reshape(17, 17, 3)
        for i in range(0, 16, 2):
            for j in range(0, 16, 2):
                block = grid[i:i + 3, j:j + 3]
                pts = [mp(block[0, 0][0], block[0, 0][1]),
                       mp(block[-1, -1][0], block[-1, -1][1])]
                if any(not (ox <= px <= ox + S and oy <= py <= oy + S)
                       for px, py in pts):
                    continue
                h = block[:, :, 2].mean()
                c = (70, 110, 160) if h < 424 else (190, 170, 120) if h < 560 else (80, 120, 70)
                dr.rectangle([(min(pts[0][0],pts[1][0]),min(pts[0][1],pts[1][1])),(max(pts[0][0],pts[1][0]),max(pts[0][1],pts[1][1]))], fill=c)
    for _n, pos, _m in instances:
        x, y = mp(pos[0], pos[1])
        if ox <= x <= ox + S and oy <= y <= oy + S:
            dr.ellipse([x - 1.5, y - 1.5, x + 1.5, y + 1.5], fill=(30, 90, 30))
    for name, mn, mx, _p in prefabs:
        if name:
            dr.rectangle([mp(mn[0], mx[1]), mp(mx[0], mn[1])], outline=(255, 210, 60))
    cx, cy = mp(cam[0], cam[1]); lx, ly = mp(look[0], look[1])
    dr.line([(cx, cy), (lx + (lx - cx) * 3, ly + (ly - cy) * 3)], fill=(255, 80, 80), width=2)
    dr.ellipse([cx - 3, cy - 3, cx + 3, cy + 3], fill=(255, 80, 80))
    dr.text((ox, oy + S + 5), 'top-down: terrain / instances / prefabs / camera',
            fill=(220, 225, 230))

def main():
    ter = parse_ter(os.path.join(BASE, 'samples/terrain/shell_start.ter'))
    instances, prefabs, water, light = parse_wld(
        os.path.join(BASE, 'samples/maps/Shell_Start.wld'))
    ents = parse_bsp_entities(os.path.join(BASE, 'samples/maps/shell_start.bsp'))
    by_name = {}
    for e in ents:
        for k in ('$targetname', 'targetname'):
            if k in e:
                by_name[e[k]] = e
    # Exterior view from the func_shellcamera origin toward the tent: the stock
    # menu camera (singleplayer_cam_pos_0) sits inside the tent prefab, which
    # is not decoded here, so it would show mostly empty sand/ocean.
    cam = np.array([float(x) for x in by_name['shell_camera']['origin'].split()])
    look = np.array([2468.0, -1171.0, 500.0])  # tent origin (uniqueid 182)
    sun = np.array([float(x) for x in light['Direction'].split()]) * -1  # toward sun
    print(f"terrain: {len(ter['meshes'])} patches, "
          f"{sum(len(m['idx'])//3 for m in ter['meshes'])} tris, details={ter['details']}")
    print(f"instances={len(instances)} prefabs={len(prefabs)} cam={cam} look={look}")
    im, drawn, shown = render(ter, instances, prefabs, water, cam, look, sun)
    inset(im, ter, instances, prefabs, cam, look)
    dr = ImageDraw.Draw(im, 'RGBA')
    dr.rectangle([0, H - 44, W, H], fill=(8, 10, 12, 200))
    dr.text((10, H - 38),
            'Shell_Start preview: real terrain+water geometry, sun-shaded, fog; '
            'instances=billboard proxies, prefabs=AABB wireframe (no .gr2 decoded)',
            fill=(235, 238, 240))
    dr.text((10, H - 20),
            f'camera shell_camera {cam} -> tent {look} (stock menu cam is inside tent); '
            f'tris drawn={drawn}, instance proxies shown={shown}/{len(instances)}',
            fill=(180, 190, 200))
    out = os.path.join(BASE, 'cap', 'shell-preview.png')
    os.makedirs(os.path.dirname(out), exist_ok=True)
    im.save(out)
    print('wrote', out)

if __name__ == '__main__':
    main()
