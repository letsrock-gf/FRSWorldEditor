# Background test of frs_quickedit.py's Base Color bake.
#
#   set FRS_QUICKEDIT=<path to blender\frs_quickedit.py>
#   set FRS_BAKE_DIR=<empty test folder, short path>
#   blender.exe -b --factory-startup --python blender_bake_test.py
#
# Builds one object with seven materials -- (a) noise -> ramp, (b) image through
# a Multiply, (c) plain image, (d) metallic noise -> ramp, (e) noise on tiling,
# overlapping UVs, (f) image through a Multiply on tiling UVs, (g) image times a
# colour layer of two colours on tiling UVs -- saves it with the script's save
# handler armed, and checks which bake path each took (UV space for b and f,
# own UVs for a and d, new UVs for e and g), the MTL, the baked PNGs, the OBJ
# and that the scene (and the saved .blend) came out unchanged.
#
# With FRS_BAKE_BLEND=<.blend> and FRS_BAKE_OBJ=<its .obj> instead, it saves
# that file the same way and reports every baked material's PNG against the
# material's own first image (mean colour over the baked texels).

import hashlib
import importlib.util
import os
import sys

import bpy
import numpy

RESULTS = []
RESIZED = []


def check(name, ok, detail=""):
    RESULTS.append(ok)
    print("TEST %s %s %s" % ("PASS" if ok else "FAIL", name, detail))


def load_script():
    spec = importlib.util.spec_from_file_location("frs_quickedit", os.environ["FRS_QUICKEDIT"])
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)   # main() finds no "--" and does nothing
    return module


def snapshot():
    state = {}
    for m in bpy.data.materials:
        tree = m.node_tree
        state["mat " + m.name] = (len(tree.nodes), len(tree.links), tree.nodes.active and tree.nodes.active.name,
                                  sorted((l.from_node.name, l.from_socket.identifier, l.to_node.name,
                                          l.to_socket.identifier) for l in tree.links)) if tree else None
    for me in bpy.data.meshes:
        uv = {}
        for layer in me.uv_layers:
            data = numpy.empty(len(me.loops) * 2, numpy.float32)
            layer.data.foreach_get("uv", data)
            uv[layer.name] = hashlib.md5(data.tobytes()).hexdigest()
        state["mesh " + me.name] = (uv, me.uv_layers.active and me.uv_layers.active.name, len(me.polygons),
                                    [p.material_index for p in me.polygons])
    for o in bpy.data.objects:
        state["obj " + o.name] = ([s.material and s.material.name for s in o.material_slots], o.select_get())
    scene = bpy.context.scene
    state["active"] = bpy.context.view_layer.objects.active and bpy.context.view_layer.objects.active.name
    state["render"] = (scene.render.engine, scene.cycles.samples, scene.cycles.bake_type, scene.render.bake.margin,
                       scene.render.bake.use_clear, scene.render.bake.target,
                       scene.render.bake.use_selected_to_active, tuple(scene.tool_settings.mesh_select_mode))
    state["counts"] = (len(bpy.data.objects), len(bpy.data.meshes), len(bpy.data.materials), len(bpy.data.images))
    return state


def diff(before, after, ignore=()):
    return [k for k in set(before) | set(after) if before.get(k) != after.get(k) and k not in ignore]


def orphans():
    # Datablocks with no user, which a .blend does not keep: the factory Cube
    # mesh and stroke material left after build_scene removed their objects.
    return {"mat " + m.name for m in bpy.data.materials if m.users == 0} | \
           {"mesh " + m.name for m in bpy.data.meshes if m.users == 0} | {"counts"}


def save_through_handler(module, obj_path):
    calls = []

    def count(*_args):
        calls.append(1)
    bpy.app.driver_namespace["frs_quickedit_obj"] = obj_path
    bpy.app.handlers.save_post.append(module._on_save)
    bpy.app.handlers.save_post.append(count)
    import time
    started = time.time()
    bpy.ops.wm.save_mainfile()
    elapsed = time.time() - started
    bpy.app.handlers.save_post.remove(module._on_save)
    bpy.app.handlers.save_post.remove(count)
    return len(calls), elapsed


def read_mtl(path):
    maps, current = {}, None
    for line in open(path, encoding="utf-8"):
        if line.startswith("newmtl "):
            current = line.strip()[7:]
            maps[current] = None
        elif line.startswith("map_Kd ") and current:
            maps[current] = line.strip()[7:]
    return maps


def pixels(path):
    image = bpy.data.images.load(path, check_existing=False)
    size = tuple(image.size)
    data = numpy.empty(size[0] * size[1] * 4, numpy.float32)
    image.pixels.foreach_get(data)
    channels = image.channels
    bpy.data.images.remove(image)
    return size, data.reshape(-1, 4)[:, :3], channels


# --- the synthetic scene ----------------------------------------------------------

def noise_material(name, metallic):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nodes, links = m.node_tree.nodes, m.node_tree.links
    bsdf = nodes["Principled BSDF"]
    noise = nodes.new("ShaderNodeTexNoise")
    noise.inputs["Scale"].default_value = 8.0
    ramp = nodes.new("ShaderNodeValToRGB")
    ramp.color_ramp.elements[0].color = (0.8, 0.05, 0.02, 1)
    ramp.color_ramp.elements[1].color = (0.9, 0.8, 0.1, 1)
    links.new(noise.outputs["Fac"], ramp.inputs["Fac"])
    links.new(ramp.outputs["Color"], bsdf.inputs["Base Color"])
    bsdf.inputs["Metallic"].default_value = 1.0 if metallic else 0.0
    return m


def image_material(name, image, multiply):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nodes, links = m.node_tree.nodes, m.node_tree.links
    bsdf = nodes["Principled BSDF"]
    tex = nodes.new("ShaderNodeTexImage")
    tex.image = image
    if multiply:
        mix = nodes.new("ShaderNodeMix")
        mix.data_type = 'RGBA'
        mix.blend_type = 'MULTIPLY'
        mix.inputs["Factor"].default_value = 1.0
        mix.inputs[7].default_value = (0.2, 0.6, 1.0, 1.0)   # B colour
        links.new(tex.outputs["Color"], mix.inputs[6])        # A colour
        links.new(mix.outputs[2], bsdf.inputs["Base Color"])  # Result colour
    else:
        links.new(tex.outputs["Color"], bsdf.inputs["Base Color"])
    return m


def build_scene(folder):
    for obj in list(bpy.data.objects):
        bpy.data.objects.remove(obj)
    grid = bpy.data.images.new("grid", 256, 256)
    grid.generated_type = 'COLOR_GRID'
    grid.filepath_raw = os.path.join(folder, "grid.png")
    grid.file_format = 'PNG'
    grid.save()
    vcol = image_material("g_vcol", grid, True)
    attribute = vcol.node_tree.nodes.new("ShaderNodeVertexColor")
    attribute.layer_name = "Col"
    mix = next(n for n in vcol.node_tree.nodes if n.type == 'MIX')
    vcol.node_tree.links.new(attribute.outputs["Color"], mix.inputs[7])
    mats = [noise_material("a_noise", False), image_material("b_multiply", grid, True),
            image_material("c_plain", grid, False), noise_material("d_metal", True),
            noise_material("e_tiling", False), image_material("f_tile_image", grid, True), vcol]
    # Seven 4x4-face patches side by side, one per material. a-d: each patch's
    # UVs fill 0..1. e, f: every face 0..3, g: 0..2 (tiling, faces on top of
    # each other). g's image is multiplied by a colour layer of two colours.
    verts, faces, uvs, mat_index = [], [], [], []
    n = 4
    for k in range(7):
        base = len(verts)
        for j in range(n + 1):
            for i in range(n + 1):
                verts.append((k * 1.5 + i / n, j / n, 0.1 * ((i * j) % 3)))
        for j in range(n):
            for i in range(n):
                a = base + j * (n + 1) + i
                faces.append((a, a + 1, a + n + 2, a + n + 1))
                mat_index.append(k)
                if k >= 4:
                    t = 2 if k == 6 else 3
                    uvs.append([(0, 0), (t, 0), (t, t), (0, t)])
                else:
                    uvs.append([(i / n, j / n), ((i + 1) / n, j / n), ((i + 1) / n, (j + 1) / n),
                                (i / n, (j + 1) / n)])
    mesh = bpy.data.meshes.new("TestMesh")
    mesh.from_pydata(verts, [], faces)
    layer = mesh.uv_layers.new(name="UVMap")
    for poly, face_uvs in zip(mesh.polygons, uvs):
        poly.material_index = mat_index[poly.index]
        for loop, uv in zip(poly.loop_indices, face_uvs):
            layer.data[loop].uv = uv
    colours = mesh.color_attributes.new("Col", 'BYTE_COLOR', 'CORNER')
    for poly in mesh.polygons:
        for loop in poly.loop_indices:
            colours.data[loop].color = ((1, 0.2, 0.2, 1) if poly.index % 2 else (0.2, 1, 0.2, 1)) \
                if mat_index[poly.index] == 6 else (1, 1, 1, 1)
    for m in mats:
        mesh.materials.append(m)
    obj = bpy.data.objects.new("TestMesh", mesh)
    bpy.context.scene.collection.objects.link(obj)
    # A second object, selected and active, that must stay so.
    other = bpy.data.objects.new("Other", bpy.data.meshes.new("OtherMesh"))
    bpy.context.scene.collection.objects.link(other)
    other.data.from_pydata([(0, 0, 2), (1, 0, 2), (0, 1, 2)], [], [(0, 1, 2)])
    other.data.materials.append(mats[2])
    other.data.uv_layers.new(name="OtherUV")
    other.select_set(True)
    bpy.context.view_layer.objects.active = other
    bpy.context.scene.render.engine = 'BLENDER_EEVEE'


def synthetic(module, folder):
    build_scene(folder)
    blend = os.path.join(folder, "test.blend")
    obj_path = os.path.join(folder, "test.obj")
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    before = snapshot()
    import contextlib
    import io
    log = io.StringIO()
    with contextlib.redirect_stdout(log):
        saves, elapsed = save_through_handler(module, obj_path)
    sys.stdout.write(log.getvalue())
    after = snapshot()
    print("TEST INFO save+export+bake took %.1f s" % elapsed)
    check("one save only", saves == 1, "save_post calls=%d" % saves)
    check("scene unchanged", not diff(before, after), str(diff(before, after)))

    # Which path each material took, from the script's own log line.
    paths = {}
    for line in log.getvalue().splitlines():
        if line.startswith("FRS quick edit: baked "):
            name, how = line[22:].split(" (", 1)
            paths[name] = how.split(")")[0]
    expected = {"a_noise": "own UVs", "b_multiply": "UV space 256x256", "d_metal": "own UVs",
                "e_tiling": "new UVs", "f_tile_image": "UV space 256x256", "g_vcol": "new UVs"}
    for name, how in expected.items():
        check("path " + name, paths.get(name) == how, str(paths.get(name)))

    maps = read_mtl(os.path.splitext(obj_path)[0] + ".mtl")
    for name in ("a_noise", "b_multiply", "d_metal", "e_tiling", "f_tile_image", "g_vcol"):
        path = maps.get(name)
        full = os.path.join(folder, path) if path else ""
        check("map_Kd " + name, bool(path) and os.path.exists(full), str(path))
        if not full or not os.path.exists(full):
            continue
        size, rgb, channels = pixels(full)
        lit = rgb[rgb.sum(1) > 0.003]
        want = (256, 256) if "UV space" in expected[name] else (512, 512)
        check("size " + name, size == want, str(size))
        check("not flat " + name, lit.std(0).max() > 0.02,
              "std=%s mean=%s covered=%.2f channels=%d" % (lit.std(0).round(3), lit.mean(0).round(3),
                                                          len(lit) / len(rgb), channels))
        check("len path " + name, len(full) < 200, "%d chars" % len(full))
        with open(full, "rb") as png:
            colour_type = png.read(26)[25]   # IHDR: 2 = RGB, 6 = RGBA
        check("png RGB " + name, colour_type == 2, "colour type %d" % colour_type)
    check("c untouched", maps.get("c_plain") == "grid.png", str(maps.get("c_plain")))
    check("d not black", bool(maps.get("d_metal")) and
          pixels(os.path.join(folder, maps["d_metal"]))[1].mean() > 0.1)

    # b: image x colour, texel for texel (the Mix multiplies in linear).
    if maps.get("b_multiply"):
        _s, grid, _c = pixels(os.path.join(folder, "grid.png"))
        _s, baked, _c = pixels(os.path.join(folder, maps["b_multiply"]))
        linear = numpy.where(grid <= 0.04045, grid / 12.92, ((grid + 0.055) / 1.055) ** 2.4)
        product = linear * numpy.array([0.2, 0.6, 1.0])
        want = numpy.where(product <= 0.0031308, product * 12.92, 1.055 * product ** (1 / 2.4) - 0.055)
        error = numpy.abs(baked - want)
        check("b = image x colour per texel", error.mean() < 0.01,
              "mean |diff|=%.4f max=%.3f" % (error.mean(), error.max()))

    names, vts, usemtl, uvs = [], [], None, {}
    for line in open(obj_path, encoding="utf-8"):
        words = line.split()
        if not words:
            continue
        if words[0] == "o":
            names.append(line.strip()[2:])
        elif words[0] == "vt":
            vts.append((float(words[1]), float(words[2])))
        elif words[0] == "usemtl":
            usemtl = words[1]
        elif words[0] == "f":
            uvs.setdefault(usemtl, []).extend(vts[int(w.split("/")[1]) - 1] for w in words[1:])
    check("object names", names == ["TestMesh", "Other"] or names == ["Other", "TestMesh"], str(names))
    grid_uvs = {(i / 4, j / 4) for i in range(5) for j in range(5)}
    for name in ("a_noise", "b_multiply", "d_metal"):
        check(name + " UVs kept", {tuple(numpy.round(u, 4)) for u in uvs[name]} == grid_uvs)
    check("f tiling UVs kept", {tuple(u) for u in uvs["f_tile_image"]} == {(0, 0), (3, 0), (3, 3), (0, 3)},
          str(sorted({tuple(u) for u in uvs["f_tile_image"]})))
    for name in ("e_tiling", "g_vcol"):
        e = numpy.array(uvs[name])
        distinct = len({tuple(u) for u in uvs[name]})
        check(name + " new UVs in 0..1", e.min() >= 0 and e.max() <= 1 and distinct > 8,
              "min=%.3f max=%.3f distinct=%d" % (e.min(), e.max(), distinct))

    # One material failing: the others are still baked, the export still sent.
    real = module._bake_copies

    def failing(users, material, *rest):
        if material.name == "a_noise":
            raise RuntimeError("test failure")
        return real(users, material, *rest)
    module._bake_copies = failing
    os.remove(obj_path + ".sent")
    before_fail = snapshot()
    save_through_handler(module, obj_path)
    module._bake_copies = real
    maps = read_mtl(os.path.splitext(obj_path)[0] + ".mtl")
    check("failure isolated", maps.get("a_noise") is None and bool(maps.get("b_multiply"))
          and bool(maps.get("e_tiling")) and os.path.exists(obj_path + ".sent"), str(maps))
    check("scene unchanged after failure", not diff(before_fail, snapshot()), str(diff(before_fail, snapshot())))

    # The .blend on disk is what was saved before the export ran.
    ignore = orphans()
    bpy.ops.wm.open_mainfile(filepath=blend)
    reopened = snapshot()
    check("saved .blend = scene before export", not diff(before, reopened, ignore),
          str(diff(before, reopened, ignore)))


def real_file(module, obj_path):
    before = snapshot()
    saves, elapsed = save_through_handler(module, obj_path)
    check("scene unchanged", not diff(before, snapshot()), str(diff(before, snapshot())))
    print("TEST INFO save+export+bake took %.1f s, save_post calls=%d" % (elapsed, saves))
    folder = os.path.dirname(obj_path)
    maps = read_mtl(os.path.splitext(obj_path)[0] + ".mtl")
    for name, path in maps.items():
        print("TEST INFO map_Kd", name, "->", path)
    for m in bpy.data.materials:
        path = maps.get(m.name)
        if not path or "/textures/" not in "/" + path.replace("\\", "/") or path.startswith(".."):
            continue
        source = next((n.image for n in m.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image), None)
        size, rgb, _ = pixels(os.path.join(folder, path))
        mask = rgb.sum(1) > 0.003
        line = "baked %s: size=%s covered=%.2f mean=%s" % (m.name, size, mask.mean(), rgb[mask].mean(0).round(3))
        if source:
            (w, h), src, _c = pixels(bpy.path.abspath(source.filepath))
            line += " | source %s %dx%d whole mean=%s" % (source.name[-24:], w, h, src.mean(0).round(3))
            bw, bh = size
            if w % bw == 0 and h % bh == 0:
                # Source box-filtered to the bake size, texel against texel.
                small = src.reshape(bh, h // bh, bw, w // bw, 3).mean((1, 3)).reshape(-1, 3)
                error = numpy.abs(small - rgb).mean()
                line += " | vs source resized to %dx%d: mean |diff|=%.4f max=%.3f" % (
                    bw, bh, error, numpy.abs(small - rgb).max())
                RESIZED.append(error)
            # What the bake should average to: the source image read at the
            # material's own (wrapped) UVs, each triangle weighted by its 3D area
            # -- the weight Smart UV Project gives it in the baked image too.
            total, weight = numpy.zeros(3), 0.0
            for obj, faces in module._users(m):
                me = obj.data
                uv = numpy.empty(len(me.loops) * 2, numpy.float32)
                me.uv_layers.active.data.foreach_get("uv", uv)
                uv = uv.reshape(-1, 2)
                wanted = set(faces)
                me.calc_loop_triangles()
                for tri in me.loop_triangles:
                    if tri.polygon_index not in wanted:
                        continue
                    t = uv[list(tri.loops)]
                    for b in ((4, 1, 1), (1, 4, 1), (1, 1, 4)):
                        u, v = (numpy.array(b) @ t) / 6.0 % 1.0
                        total += src[int(v * h) * w + int(u * w)] * tri.area
                        weight += tri.area
            line += " expected (source at own UVs, area-weighted)=%s" % (total / weight).round(3)
            print("TEST INFO", line)
            compare_through_obj(module, m, obj_path, os.path.join(folder, path), src, (w, h))
            continue
        print("TEST INFO", line)
    if RESIZED:
        check("baked = source resized", max(RESIZED) < 0.02, str([round(e, 4) for e in RESIZED]))


def compare_through_obj(module, material, obj_path, baked_path, src, src_size):
    # Triangle by triangle: the baked PNG read at the exported OBJ's UVs against
    # the source image read at the user's own UVs, triangles matched by their
    # three corners in world space (the OBJ is written with transforms applied);
    # corners shared by two triangles (stacked faces) are left out as ambiguous.
    def key(obj, me, tri):
        return tuple(sorted(tuple(round(c, 3) for c in obj.matrix_world @ me.vertices[i].co) for i in tri.vertices))

    colours, seen = {}, {}
    w, h = src_size
    for obj, faces in module._users(material):
        me = obj.data
        uv = numpy.empty(len(me.loops) * 2, numpy.float32)
        me.uv_layers.active.data.foreach_get("uv", uv)
        uv = uv.reshape(-1, 2)
        wanted = set(faces)
        me.calc_loop_triangles()
        for tri in me.loop_triangles:
            if tri.polygon_index in wanted:
                u, v = uv[list(tri.loops)].mean(0) % 1.0
                k = key(obj, me, tri)
                seen[k] = seen.get(k, 0) + 1
                colours[k] = src[int(v * h) * w + int(u * w)]
    before = set(bpy.data.objects)
    bpy.ops.wm.obj_import(filepath=obj_path, forward_axis='NEGATIVE_Z', up_axis='Y')
    (bw, bh), baked, _c = pixels(baked_path)
    ours, theirs, areas, pixels_of, far = [], [], [], [], 0
    for obj in set(bpy.data.objects) - before:
        me = obj.data
        slots = {i for i, s in enumerate(obj.material_slots) if s.material and s.material.name.startswith(material.name)}
        uv = numpy.empty(len(me.loops) * 2, numpy.float32)
        me.uv_layers.active.data.foreach_get("uv", uv)
        uv = uv.reshape(-1, 2)
        me.calc_loop_triangles()
        for tri in me.loop_triangles:
            if tri.material_index not in slots:
                continue
            k = key(obj, me, tri)
            if seen.get(k) != 1:
                far += 1
                continue
            u, v = uv[list(tri.loops)].mean(0)
            ours.append(baked[min(int(v * bh), bh - 1) * bw + min(int(u * bw), bw - 1)])
            theirs.append(colours[k])
            areas.append(tri.area)
            t = uv[list(tri.loops)]
            edge1, edge2 = t[1] - t[0], t[2] - t[0]
            pixels_of.append(abs(edge1[0] * edge2[1] - edge1[1] * edge2[0]) / 2 * bw * bh)
    ours, theirs, areas, pixels_of = map(numpy.array, (ours, theirs, areas, pixels_of))
    error = numpy.abs(ours - theirs).max(1)
    big = pixels_of >= 4   # triangles covering at least 4 baked texels
    print("TEST INFO per-triangle compare: %d triangles matched (%d unmatched); baked mean=%s source mean=%s "
          "mean |diff|=%s median max-channel |diff|=%.3f; area-weighted mean |diff|=%.3f; "
          "%d triangles >= 4 texels: median |diff|=%.3f, %.0f%% under 0.1"
          % (len(ours), far, ours.mean(0).round(3), theirs.mean(0).round(3), numpy.abs(ours - theirs).mean(0).round(3),
             numpy.median(error), (error * areas).sum() / areas.sum(), big.sum(),
             numpy.median(error[big]) if big.any() else -1, 100.0 * (error[big] < 0.1).mean() if big.any() else -1))
    check("baked matches source per triangle (>= 4 texels)", big.any() and numpy.median(error[big]) < 0.06)


def main():
    module = load_script()
    # A larger bake only to tell resolution loss from a wrong bake.
    module.BAKE_SIZE = int(os.environ.get("FRS_BAKE_SIZE", module.BAKE_SIZE))
    if os.environ.get("FRS_BAKE_BLEND"):
        real_file(module, os.environ["FRS_BAKE_OBJ"])
    else:
        synthetic(module, os.environ["FRS_BAKE_DIR"])
    print("TEST SUMMARY %d/%d passed" % (sum(RESULTS), len(RESULTS)))
    sys.stdout.flush()


main()
