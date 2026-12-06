# FRS World Editor -- quick edit in Blender.
#
# The editor starts Blender with this script and the OBJ it has just exported:
#
#     blender.exe --python frs_quickedit.py -- <selection.obj>
#
# The script opens the OBJ with the axes the editor wrote it in, saves the scene
# as a .blend beside it -- so Ctrl+S has somewhere to go without asking -- and
# from then on every save also writes the OBJ back over the one it came from,
# with the options the editor's importer expects. A small ".sent" file beside
# the OBJ is touched last; that, not the OBJ itself, is what the editor watches,
# so it never reads a file Blender is halfway through writing.
#
# Nothing here has to be installed. The editor writes the script out each time
# it starts Blender, so the version always matches the editor that reads the
# result.

import os
import sys
import time

import bpy
from bpy.app.handlers import persistent


def _args():
    argv = sys.argv
    return argv[argv.index("--") + 1:] if "--" in argv else []


def _obj_path():
    return bpy.app.driver_namespace.get("frs_quickedit_obj", "")


def _collision_mode():
    # The editor leaves "<obj>.collision" beside a collision export.
    path = _obj_path()
    return bool(path) and os.path.exists(path + ".collision")


# --- collision ----------------------------------------------------------------
#
# The game's surface table (SPEED2.EXE 0x800EE0): what byte 2 of a polygon
# names, and the colours the editor draws them in.
SURFACES = [
    ("NONE", 0xF0F040), ("ROAD", 0x8C8C96), ("ROAD_WET", 0x6E7A96), ("ROAD_DRIFT", 0x9C8CB4),
    ("ROAD_SMOKE_1", 0x9C8CB4), ("ROAD_SMOKE_2", 0x9C8CB4), ("ROAD_SMOKE_3", 0x9C8CB4),
    ("ROAD_BRIDGE", 0x7890B4), ("DIRT", 0xA0784A), ("GRAVEL", 0xB4A07A), ("ROUGH_ROAD", 0x8C7860),
    ("COBBLESTONE", 0xA08C78), ("STAIRS", 0xC8B48C), ("PUDDLE", 0x50B4DC), ("DEEP_WATER", 0x2864DC),
    ("GRASS", 0x50B446), ("SIDEWALK", 0xE6DCB4), ("WOOD", 0xC88232), ("PLASTIC", 0xB45AC8),
    ("GLASS", 0x96E6F0), ("SOLID_WALL", 0xC84646), ("SEE_THROUGH_WALL", 0xDC7878), ("PLANT", 0x3C963C),
    ("POST", 0xB4B4B4), ("PILLAR", 0xB4B4B4), ("METAL_GRATE", 0x8CAAC8), ("METAL", 0x8CAAC8),
    ("CHAINLINK", 0xA0A0C8), ("CAR", 0xF0F040),
]


def _rgb(value):
    return (((value >> 16) & 255) / 255.0, ((value >> 8) & 255) / 255.0, (value & 255) / 255.0, 1.0)


def _surface_of(material_name):
    # ground_00_34_01_00_road -> 1; the third byte is the surface.
    parts = material_name.split("_")
    if len(parts) >= 5 and parts[0] in ("ground", "barrier"):
        try:
            return int(parts[3], 16)
        except ValueError:
            return None
    return None


def _colour_materials():
    for material in bpy.data.materials:
        surface = _surface_of(material.name)
        if surface is None:
            continue
        colour = _rgb(SURFACES[surface][1] if surface < len(SURFACES) else 0xF0F040)
        if material.name.startswith("barrier"):
            colour = (0.9, 0.2, 0.2, 1.0)
        material.diffuse_color = colour
        material.use_backface_culling = False


def _material(kind, surface):
    # The editor reads the bytes: race group 0, the surface, and flags it
    # works out itself from the shape (quad, vertical) -- barriers keep 0x16.
    flags = 0x16 if kind == "barrier" else 0x00
    name = "%s_00_00_%02X_%02X_%s" % (kind, surface, flags, SURFACES[surface][0].lower())
    material = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    material.diffuse_color = (0.9, 0.2, 0.2, 1.0) if kind == "barrier" else _rgb(SURFACES[surface][1])
    return material


def _slot(obj, material):
    for index, slot in enumerate(obj.material_slots):
        if slot.material == material:
            return index
    obj.data.materials.append(material)
    return len(obj.material_slots) - 1


class FRS_OT_surface(bpy.types.Operator):
    """Give the selected faces this surface (what the car feels and hears)"""
    bl_idname = "frs.assign_surface"
    bl_label = "Assign surface"
    bl_options = {'REGISTER', 'UNDO'}

    def execute(self, context):
        import bmesh
        obj = context.edit_object
        if not obj:
            self.report({'WARNING'}, "Select faces in Edit Mode first")
            return {'CANCELLED'}
        surface = int(context.scene.frs_surface)
        index = _slot(obj, _material("ground", surface))
        mesh = bmesh.from_edit_mesh(obj.data)
        count = 0
        for face in mesh.faces:
            if face.select:
                face.material_index = index
                count += 1
        bmesh.update_edit_mesh(obj.data)
        self.report({'INFO'}, "%d faces are now %s" % (count, SURFACES[surface][0]))
        return {'FINISHED'}


class FRS_OT_wall(bpy.types.Operator):
    """Raise a wall on every selected edge: a barrier (no top) or a wall with real height"""
    bl_idname = "frs.wall_from_edges"
    bl_label = "Wall from selected edges"
    bl_options = {'REGISTER', 'UNDO'}

    def execute(self, context):
        import bmesh
        obj = context.edit_object
        if not obj:
            self.report({'WARNING'}, "Select edges in Edit Mode first")
            return {'CANCELLED'}
        scene = context.scene
        barrier = scene.frs_wall_kind == 'BARRIER'
        height = 3.0 if barrier else scene.frs_wall_height
        sink = 0.5 if barrier else 0.5
        material = _material("barrier" if barrier else "ground", 20 if barrier else int(scene.frs_wall_surface))
        index = _slot(obj, material)
        mesh = bmesh.from_edit_mesh(obj.data)
        edges = [edge for edge in mesh.edges if edge.select]
        made = 0
        # Up is the world's Z; the importer may have turned the object rather
        # than its vertices, so it is taken into the mesh's own space.
        from mathutils import Vector
        up = (obj.matrix_world.inverted_safe().to_3x3() @ Vector((0.0, 0.0, 1.0)))
        scale = up.length or 1.0
        up = up / scale / scale   # one world unit along world Z, in local units
        for edge in edges:
            a, b = edge.verts[0].co.copy(), edge.verts[1].co.copy()
            a0 = mesh.verts.new(a - up * sink)
            b0 = mesh.verts.new(b - up * sink)
            b1 = mesh.verts.new(b + up * height)
            a1 = mesh.verts.new(a + up * height)
            face = mesh.faces.new((a0, b0, b1, a1))
            face.material_index = index
            made += 1
        bmesh.update_edit_mesh(obj.data)
        self.report({'INFO'}, "%d wall pieces made" % made)
        return {'FINISHED'}


class FRS_PT_collision(bpy.types.Panel):
    bl_label = "FRS Collision"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "FRS"

    @classmethod
    def poll(cls, _context):
        return _collision_mode()

    def draw(self, context):
        layout = self.layout
        scene = context.scene
        layout.label(text="Surface of selected faces")
        layout.prop(scene, "frs_surface", text="")
        layout.operator(FRS_OT_surface.bl_idname, icon='MATERIAL')
        layout.separator()
        layout.label(text="Walls on selected edges")
        layout.prop(scene, "frs_wall_kind", expand=True)
        if scene.frs_wall_kind == 'VERTICAL':
            layout.prop(scene, "frs_wall_height")
            layout.prop(scene, "frs_wall_surface", text="")
        layout.operator(FRS_OT_wall.bl_idname, icon='MOD_SOLIDIFY')
        layout.separator()
        layout.label(text="Ctrl+S sends it to the editor", icon='INFO')


def _surface_items(_self, _context):
    return [(str(i), name.replace("_", " ").title(), "") for i, (name, _colour) in enumerate(SURFACES)]


def _register_collision():
    for cls in (FRS_OT_surface, FRS_OT_wall, FRS_PT_collision):
        bpy.utils.register_class(cls)
    bpy.types.Scene.frs_surface = bpy.props.EnumProperty(name="Surface", items=_surface_items, default=1)
    bpy.types.Scene.frs_wall_surface = bpy.props.EnumProperty(name="Wall surface", items=_surface_items,
                                                               default=20)
    bpy.types.Scene.frs_wall_kind = bpy.props.EnumProperty(
        name="Kind", items=[('BARRIER', "Barrier", "No top: nothing gets over it"),
                            ('VERTICAL', "With height", "A real height: a car can jump it")])
    bpy.types.Scene.frs_wall_height = bpy.props.FloatProperty(name="Height", default=3.0, min=0.25, max=100.0)


def _setup_collision(obj_path):
    _colour_materials()
    # The drawn world around the collision, to model against: wire, locked,
    # and never written back.
    reference = os.path.join(os.path.dirname(obj_path), "reference.obj")
    if os.path.exists(reference):
        before = set(bpy.data.objects)
        bpy.ops.wm.obj_import(filepath=reference, forward_axis='NEGATIVE_Z', up_axis='Y')
        collection = bpy.data.collections.get("FRS Reference") or bpy.data.collections.new("FRS Reference")
        if collection.name not in bpy.context.scene.collection.children:
            bpy.context.scene.collection.children.link(collection)
        for obj in set(bpy.data.objects) - before:
            for owner in list(obj.users_collection):
                owner.objects.unlink(obj)
            collection.objects.link(obj)
            obj.display_type = 'WIRE'
            obj.hide_select = True
    # Faces come in welded, which is what editing wants.
    bpy.ops.object.select_all(action='DESELECT')


def _obj_export(**options):
    # The exporter's options change between Blender versions: apply_transform
    # only exists from 4.2 (before, transforms were always applied, which is
    # what is asked for anyway). An option this Blender does not know is left
    # out instead of failing the whole export.
    known = bpy.ops.wm.obj_export.get_rna_type().properties.keys()
    dropped = [name for name in options if name not in known]
    if dropped:
        print("FRS quick edit: this Blender's OBJ exporter lacks", ", ".join(dropped))
    bpy.ops.wm.obj_export(**{k: v for k, v in options.items() if k in known})


def _images_on_disk():
    # The OBJ names each material's image by its file (map_Kd), and the editor
    # makes the game texture from that file. An image with no file of its own --
    # packed into the scene, as a .glb or .fbx brings its textures, or painted
    # and never saved -- would leave the material its flat colour. Each is
    # written out first, beside the .blend.
    folder = os.path.join(os.path.dirname(_obj_path()), "textures")
    for image in bpy.data.images:
        if image.type != 'IMAGE' or image.source not in ('FILE', 'GENERATED'):
            continue
        try:
            if image.packed_file is not None:
                image.unpack(method='WRITE_LOCAL')
                continue
            path = bpy.path.abspath(image.filepath) if image.filepath else ""
            if path and os.path.exists(path) and not image.is_dirty:
                continue
            if not image.has_data:
                continue
            os.makedirs(folder, exist_ok=True)
            safe = "".join(c if c.isalnum() or c in "-_" else "_" for c in image.name) or "image"
            image.filepath_raw = os.path.join(folder, safe + ".png")
            image.file_format = 'PNG'
            image.save()
        except Exception as error:  # one image must not stop the export
            print("FRS quick edit: could not write image", image.name, error)


# --- baked base colour ----------------------------------------------------------
#
# Blender's OBJ exporter writes map_Kd only for an Image Texture wired straight
# into the Principled BSDF's Base Color. Anything else -- noise, a colour ramp,
# an image through a Mix -- reached the editor as the flat Kd colour. For each
# such material the Base Color is baked (as emission, so lighting and metallic
# play no part) into textures\<name>.png and the MTL is given that map_Kd.

BAKE_SIZE = 512   # the game caps a new texture at 512
BAKE_RASTER = 256  # the grid UVs are checked for overlap on


def _mtl_without_image(mtl_path):
    # The MTL's own word on which materials got no map_Kd: no guessing at the
    # exporter's rules.
    missing, current = [], None
    with open(mtl_path, encoding="utf-8", errors="replace") as mtl:
        for line in mtl:
            words = line.split()
            if words and words[0] == "newmtl":
                current = line.strip()[7:]
                missing.append(current)
            elif words and words[0] == "map_Kd" and current in missing:
                missing.remove(current)
    return missing


def _base_colour_socket(material):
    # What feeds the Base Color of the Principled BSDF the output draws, or None
    # when nothing does (the flat Kd is then the whole truth).
    tree = material.node_tree if material else None
    output = tree.get_output_node('ALL') if tree else None
    surface = output.inputs['Surface'].links if output else ()
    shader = surface[0].from_node if surface else None
    if not shader or shader.type != 'BSDF_PRINCIPLED':
        # ponytail: a Mix Shader or a group in front of the BSDF is not followed.
        return None
    links = shader.inputs['Base Color'].links
    return links[0].from_socket if links else None


def _users(material):
    # Mesh objects and the polygon indices of theirs that use the material.
    # ponytail: every mesh of the view layer, as the exporter (all objects)
    # is taken to write them; one the exporter skipped would only cost texels.
    users = []
    for obj in bpy.context.view_layer.objects:
        if obj.type != 'MESH':
            continue
        slots = {i for i, slot in enumerate(obj.material_slots) if slot.material == material}
        faces = [p.index for p in obj.data.polygons if p.material_index in slots]
        if faces:
            users.append((obj, faces))
    return users


def _uvs_usable(users):
    # One image is baked for all the material's faces, so their UVs must lie in
    # 0..1 and no two triangles may share texels. Checked on a coarse grid.
    import numpy
    grid = numpy.zeros((BAKE_RASTER, BAKE_RASTER), numpy.int32)
    for obj, faces in users:
        mesh = obj.data
        if not mesh.uv_layers.active:
            return False
        uv = numpy.empty(len(mesh.loops) * 2, numpy.float32)
        mesh.uv_layers.active.data.foreach_get("uv", uv)
        uv = uv.reshape(-1, 2)
        wanted = set(faces)
        mesh.calc_loop_triangles()
        for tri in mesh.loop_triangles:
            if tri.polygon_index not in wanted:
                continue
            t = uv[list(tri.loops)]
            if t.min() < -0.001 or t.max() > 1.001:
                return False
            t = t * BAKE_RASTER
            x0, y0 = numpy.floor(t.min(0)).astype(int)
            x1, y1 = numpy.ceil(t.max(0)).astype(int)
            xs, ys = numpy.meshgrid(numpy.arange(x0, x1) + 0.5, numpy.arange(y0, y1) + 0.5)
            (ax, ay), (bx, by), (cx, cy) = t
            area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
            if abs(area) < 1e-9:
                continue
            w0 = ((bx - xs) * (cy - ys) - (by - ys) * (cx - xs)) / area
            w1 = ((cx - xs) * (ay - ys) - (cy - ys) * (ax - xs)) / area
            inside = (w0 > 1e-6) & (w1 > 1e-6) & (1 - w0 - w1 > 1e-6)
            grid[max(y0, 0):y1, max(x0, 0):x1] += inside[max(-y0, 0):, max(-x0, 0):].astype(numpy.int32)
    covered = int((grid > 0).sum())
    # ponytail: a sliver overlap under 0.2% of the covered texels is let through.
    return covered > 0 and int((grid > 1).sum()) <= max(4, covered // 500)


def _bake_material(source, socket, image):
    # A copy of the material whose output is its own Base Color as emission,
    # baking into `image`. With no source, a stand-in for the object's other
    # materials (the bake wants an image on every slot of a baked object).
    material = source.copy() if source else bpy.data.materials.new("FRS_bake_other")
    try:
        if material.node_tree is None:
            material.use_nodes = True
        tree = material.node_tree
        output = tree.get_output_node('ALL') or tree.nodes.new('ShaderNodeOutputMaterial')
        emission = tree.nodes.new('ShaderNodeEmission')
        if source:
            # The copy's own socket: same node name, same output index.
            index = list(socket.node.outputs).index(socket)
            tree.links.new(tree.nodes[socket.node.name].outputs[index], emission.inputs['Color'])
        else:
            emission.inputs['Strength'].default_value = 0.0
        tree.links.new(emission.outputs['Emission'], output.inputs['Surface'])
        target = tree.nodes.new('ShaderNodeTexImage')
        target.image = image
        tree.nodes.active = target
        return material
    except Exception:
        bpy.data.materials.remove(material)
        raise


def _bake_copies(users, material, socket, image, unwrap):
    # The bake runs on copies of the objects, so the user's objects and
    # materials are never touched: same mesh, modifiers and transform (the
    # coordinates a procedural reads), the material's faces on the bake copy
    # and every other face on a stand-in. With `unwrap`, the copies' faces of
    # the material are Smart UV Projected first and the copies are returned
    # with those UVs for the caller to carry over.
    scene, layer = bpy.context.scene, bpy.context.view_layer
    other_image = bpy.data.images.new("FRS_bake_other", 8, 8, alpha=False)
    baked = other = None
    copies = []
    try:
        baked = _bake_material(material, socket, image)
        other = _bake_material(None, None, other_image)
        for obj, faces in users:
            copy = obj.copy()
            copy.data = obj.data.copy()
            scene.collection.objects.link(copy)
            copy.hide_render = copy.hide_viewport = False
            for slot in copy.material_slots:
                slot.material = baked if slot.material == material else other
            copies.append(copy)
        for obj in layer.objects:
            obj.select_set(False)
        for copy in copies:
            copy.select_set(True)
        layer.objects.active = copies[0]
        options = {}
        if unwrap:
            # The unwrap goes into a layer of its own: the material keeps reading
            # its image through the render UV layer, and the bake writes through
            # the new one.
            for copy, (_obj, faces) in zip(copies, users):
                copy.data.uv_layers.active = copy.data.uv_layers.new(name="FRS_bake")
                wanted = set(faces)
                for polygon in copy.data.polygons:
                    polygon.select = polygon.index in wanted
                for vertex in copy.data.vertices:
                    vertex.select = False
                for edge in copy.data.edges:
                    edge.select = False
            modes = tuple(scene.tool_settings.mesh_select_mode)
            scene.tool_settings.mesh_select_mode = (False, False, True)
            try:
                bpy.ops.object.mode_set(mode='EDIT')
                # ponytail: Smart UV Project, tight margin (0.02 left a game prop
                # of 10 000 triangles 30% of the image and most triangles under
                # a texel; 0.002 fills 86%). Triangles smaller than a texel still
                # get one colour, and the 4 px bake margin can bleed into islands
                # this close.
                bpy.ops.uv.smart_project(island_margin=0.002)
            finally:
                bpy.ops.object.mode_set(mode='OBJECT')
                scene.tool_settings.mesh_select_mode = modes
            options["uv_layer"] = "FRS_bake"
        bpy.ops.object.bake(type='EMIT', margin=4, use_clear=True, target='IMAGE_TEXTURES',
                            use_selected_to_active=False, **options)
        return [copy.data.uv_layers.active.data for copy in copies] if unwrap else None, copies
    except Exception:
        _remove_copies(copies)
        raise
    finally:
        for block in (baked, other):
            if block is not None:
                bpy.data.materials.remove(block)
        bpy.data.images.remove(other_image)


def _remove_copies(copies):
    for copy in copies:
        mesh = copy.data
        bpy.data.objects.remove(copy)
        bpy.data.meshes.remove(mesh)
    bpy.context.view_layer.update()   # else its object list still holds the removed


def _carry_uvs(users, uv_data, saved):
    # The unwrapped UVs go onto the user's own meshes for the export -- only on
    # the material's faces -- after their UVs are saved for _restore_uvs.
    import numpy
    for (obj, faces), source in zip(users, uv_data):
        mesh = obj.data
        if mesh.name not in saved:
            layer = mesh.uv_layers.active
            if layer is None:
                saved[mesh.name] = (mesh, None)
            else:
                old = numpy.empty(len(mesh.loops) * 2, numpy.float32)
                layer.data.foreach_get("uv", old)
                saved[mesh.name] = (mesh, old)
        if mesh.uv_layers.active is None:
            mesh.uv_layers.new(name="UVMap")
        new = numpy.empty(len(mesh.loops) * 2, numpy.float32)
        source.foreach_get("uv", new)
        current = numpy.empty(len(mesh.loops) * 2, numpy.float32)
        mesh.uv_layers.active.data.foreach_get("uv", current)
        for index in faces:
            polygon = mesh.polygons[index]
            span = slice(polygon.loop_start * 2, (polygon.loop_start + polygon.loop_total) * 2)
            current[span] = new[span]
        mesh.uv_layers.active.data.foreach_set("uv", current)


def _restore_uvs(saved):
    for mesh, old in saved.values():
        if old is None:
            mesh.uv_layers.remove(mesh.uv_layers.active)
        else:
            mesh.uv_layers.active.data.foreach_set("uv", old)
        mesh.update()


# Nodes the UV-space walk passes through: what they output depends only on what
# comes into them. Any node not named here, or below, sends the material to the
# bake on its own mesh.
_UV_PASS = {'MAPPING', 'VECT_MATH', 'MATH', 'MIX', 'MIX_RGB', 'VALTORGB', 'RGBTOBW', 'SEPARATE_COLOR',
            'COMBINE_COLOR', 'SEPXYZ', 'COMBXYZ', 'SEPRGB', 'COMBRGB', 'HUE_SAT', 'BRIGHTCONTRAST', 'GAMMA',
            'INVERT', 'CURVE_RGB', 'CURVE_VEC', 'CURVE_FLOAT', 'MAP_RANGE', 'CLAMP', 'REROUTE', 'RGB', 'VALUE',
            'VECTOR_ROTATE', 'BLACKBODY', 'WAVELENGTH'}
# Procedural textures: UV-space only when their Vector comes (through the walk)
# from a UV; unlinked, they read Generated coordinates.
_UV_PROCEDURAL = {'TEX_NOISE', 'TEX_VORONOI', 'TEX_WAVE', 'TEX_MAGIC', 'TEX_CHECKER', 'TEX_BRICK',
                  'TEX_GRADIENT', 'TEX_WHITE_NOISE', 'TEX_GABOR'}


def _uv_space(socket, users):
    # Whether what reaches Base Color depends on the surface only through the
    # UV layer the OBJ carries. Returns (bake size, that layer's name,
    # {colour layer: constant colour}) or None.
    meshes = [obj.data for obj, _faces in users]
    actives = {m.uv_layers.active.name if m.uv_layers.active else None for m in meshes}
    renders = {next((l.name for l in m.uv_layers if l.active_render), None) for m in meshes}
    if len(actives) != 1 or None in actives or len(renders) != 1:
        return None
    exported, render = actives.pop(), renders.pop()
    used, colours, size = set(), {}, [0, 0]
    stack, seen = [socket], set()
    while stack:
        out = stack.pop()
        node = out.node
        if (node.name, out.identifier) in seen:
            continue
        seen.add((node.name, out.identifier))
        kind = node.type
        if kind == 'UVMAP':
            used.add(node.uv_map or render)
            continue
        if kind == 'TEX_COORD':
            if out.name != 'UV':
                return None
            used.add(render)
            continue
        if kind == 'VERTEX_COLOR':
            constant = _constant_colour(users, node.layer_name)
            if constant is None:
                return None
            colours[node.layer_name] = constant
            continue
        vector = node.inputs.get('Vector')
        if kind == 'TEX_IMAGE':
            if node.projection != 'FLAT':
                return None
            if node.image:
                size = [max(size[0], node.image.size[0]), max(size[1], node.image.size[1])]
            if not vector.is_linked:
                used.add(render)   # an Image Texture reads the render UV by default
        elif kind in _UV_PROCEDURAL:
            if not vector or not vector.is_linked:
                return None
            size = [BAKE_SIZE, BAKE_SIZE]
        elif kind not in _UV_PASS:
            return None
        for socket_in in node.inputs:
            if getattr(socket_in, "enabled", True):
                stack.extend(link.from_socket for link in socket_in.links if not link.is_muted)
    if used - {exported}:
        return None   # another UV layer than the one the OBJ carries
    if not size[0]:
        size = [BAKE_SIZE, BAKE_SIZE]
    return [min(BAKE_SIZE, max(64, s)) for s in size], exported, colours


def _constant_colour(users, layer_name):
    # The one colour a Color Attribute node gives on every face of the
    # material, or None when it varies (or the layer is missing).
    import numpy
    values = []
    for obj, faces in users:
        attributes = obj.data.color_attributes
        name = layer_name
        if not name and 0 <= attributes.render_color_index < len(attributes):
            name = attributes[attributes.render_color_index].name
        attribute = attributes.get(name) if name else None
        if attribute is None or attribute.domain not in ('CORNER', 'POINT'):
            return None
        data = numpy.empty(len(attribute.data) * 4, numpy.float32)
        attribute.data.foreach_get("color", data)
        data = data.reshape(-1, 4)
        polygons = obj.data.polygons
        if attribute.domain == 'CORNER':
            index = [l for f in faces for l in range(polygons[f].loop_start, polygons[f].loop_start + polygons[f].loop_total)]
        else:
            index = [v for f in faces for v in polygons[f].vertices]
        values.append(data[index])
    values = numpy.concatenate(values)
    if (values.max(0) - values.min(0)).max() > 1.0 / 255.0:
        return None
    return tuple(float(c) for c in values.mean(0))


def _bake_uv_square(material, socket, image, uv_name, colours):
    # The material baked on a flat square whose UVs are 0..1: the image then is
    # the composed colour laid out as the mesh's own UVs read it.
    scene, layer = bpy.context.scene, bpy.context.view_layer
    mesh = bpy.data.meshes.new("FRS_bake_square")
    corners = [(0, 0), (1, 0), (1, 1), (0, 1)]
    mesh.from_pydata([(u, v, 0.0) for u, v in corners], [], [(0, 1, 2, 3)])
    uv = mesh.uv_layers.new(name=uv_name)
    for loop, corner in zip(uv.data, corners):
        loop.uv = corner
    for name, colour in colours.items():
        attribute = mesh.color_attributes.new(name or "FRS_bake_colour", 'FLOAT_COLOR', 'CORNER')
        for item in attribute.data:
            item.color = colour
        if not name:   # the node reads the render colour layer
            mesh.color_attributes.render_color_index = mesh.color_attributes.find(attribute.name)
    square = bpy.data.objects.new("FRS_bake_square", mesh)
    baked = None
    try:
        baked = _bake_material(material, socket, image)
        mesh.materials.append(baked)
        scene.collection.objects.link(square)
        for obj in layer.objects:
            obj.select_set(False)
        square.select_set(True)
        layer.objects.active = square
        bpy.ops.object.bake(type='EMIT', margin=0, use_clear=True, target='IMAGE_TEXTURES',
                            use_selected_to_active=False)
    finally:
        bpy.data.objects.remove(square)
        bpy.data.meshes.remove(mesh)
        if baked is not None:
            bpy.data.materials.remove(baked)
        layer.update()


def _bake_file(folder, material):
    import hashlib
    safe = "".join(c if c.isalnum() or c in "-_" else "_" for c in material.name)[:24]
    digest = hashlib.md5(material.name.encode("utf-8")).hexdigest()[:8]
    return os.path.join(folder, "%s_%s.png" % (safe, digest))


# Render settings the bake changes, put back after it.
_BAKE_SETTINGS = (("render", "engine"), ("cycles", "samples"), ("cycles", "bake_type"),
                  ("render.bake", "margin"), ("render.bake", "use_clear"), ("render.bake", "target"),
                  ("render.bake", "use_selected_to_active"))


def _bake_base_colours(obj_path, saved_uvs):
    # Bakes every material of the export the MTL gave no map_Kd and that has
    # something wired into its Base Color. Returns {MTL name: png path}; UVs it
    # had to make go into saved_uvs, which the caller restores after exporting.
    # ponytail: every save bakes again (UV space: under 0.1 s for 256 px, 0.3 s
    # for 512 px; on the mesh: 0.2 s a small material, 0.8 s for a prop of
    # 10 000 triangles with its unwrap; Cycles CPU); no cache of unchanged ones.
    # The 16-sample pixel filter softens hard edges in the bake by a texel.
    mtl_path = os.path.splitext(obj_path)[0] + ".mtl"
    if not os.path.exists(mtl_path):
        return {}
    by_name = {m.name.replace(" ", "_"): m for m in bpy.data.materials}
    wanted = []
    for name in _mtl_without_image(mtl_path):
        material = by_name.get(name)
        socket = _base_colour_socket(material)
        if socket is not None:
            wanted.append((name, material, socket))
    if not wanted:
        return {}

    scene, layer = bpy.context.scene, bpy.context.view_layer
    owners = {"render": scene.render, "cycles": scene.cycles, "render.bake": scene.render.bake}
    settings = [(owners[o], a, getattr(owners[o], a)) for o, a in _BAKE_SETTINGS]
    selected = [o for o in layer.objects if o.select_get()]
    active = layer.objects.active
    folder = os.path.join(os.path.dirname(obj_path), "textures")
    os.makedirs(folder, exist_ok=True)
    baked = {}
    try:
        scene.render.engine = 'CYCLES'
        scene.cycles.samples = 16
        for name, material, socket in wanted:
            started = time.time()
            image = None
            try:
                users = _users(material)
                if not users:
                    continue
                uv_space = _uv_space(socket, users)
                if uv_space:
                    # The colour is a function of the UVs alone: baked once over
                    # the 0..1 square, the mesh keeps its own UVs (tiling too:
                    # the game wraps).
                    size, uv_name, colours = uv_space
                    image = bpy.data.images.new("FRS_bake", size[0], size[1], alpha=False)
                    _bake_uv_square(material, socket, image, uv_name, colours)
                    how = " (UV space %dx%d)" % tuple(size)
                else:
                    unwrap = not _uvs_usable(users)
                    image = bpy.data.images.new("FRS_bake", BAKE_SIZE, BAKE_SIZE, alpha=False)
                    uv_data, copies = _bake_copies(users, material, socket, image, unwrap)
                    try:
                        if uv_data:
                            _carry_uvs(users, uv_data, saved_uvs)
                    finally:
                        _remove_copies(copies)
                    how = " (new UVs)" if unwrap else " (own UVs)"
                path = _bake_file(folder, material)
                image.filepath_raw = path
                image.file_format = 'PNG'
                image.save()
                baked[name] = path
                print("FRS quick edit: baked %s%s in %.1f s -> %s"
                      % (material.name, how, time.time() - started, path))
            except Exception as error:  # one material must not stop the export
                print("FRS quick edit: could not bake", material.name, "- it keeps its colour:", error)
            finally:
                if image is not None:
                    bpy.data.images.remove(image)
    finally:
        for owner, attribute, value in settings:
            setattr(owner, attribute, value)
        for obj in layer.objects:
            obj.select_set(obj in selected)
        layer.objects.active = active
    return baked


def _add_map_kd(mtl_path, baked):
    # The editor reads map_Kd relative to the MTL's folder.
    lines, current = [], None
    with open(mtl_path, encoding="utf-8", errors="replace") as mtl:
        for line in mtl:
            lines.append(line)
            if line.startswith("newmtl "):
                current = line.strip()[7:]
                if current in baked:
                    relative = os.path.relpath(baked[current], os.path.dirname(mtl_path))
                    lines.append("map_Kd %s\n" % relative.replace("\\", "/"))
    with open(mtl_path, "w", encoding="utf-8") as mtl:
        mtl.writelines(lines)


def _export(obj_path):
    # Object mode flushes any edit-mode changes into the mesh the exporter
    # reads. A save already does this, but "Send" from the menu does not.
    if bpy.context.object and bpy.context.object.mode != 'OBJECT':
        bpy.ops.object.mode_set(mode='OBJECT')

    if _collision_mode():
        # Only the collision goes back, and untriangulated: a barrier is a
        # quad whose bottom edge is the wall, and cut in two it would not be.
        selected = [o for o in bpy.context.selected_objects]
        bpy.ops.object.select_all(action='DESELECT')
        for obj in bpy.data.objects:
            if obj.name.startswith("collision_"):
                obj.select_set(True)
        _obj_export(
            filepath=obj_path, check_existing=False, forward_axis='NEGATIVE_Z', up_axis='Y',
            global_scale=1.0, apply_modifiers=True, apply_transform=True, export_selected_objects=True,
            export_uv=False, export_normals=False, export_colors=False, export_materials=True,
            export_triangulated_mesh=False, export_object_groups=False, export_material_groups=False,
            export_vertex_groups=False, export_smooth_groups=False, path_mode='RELATIVE')
        bpy.ops.object.select_all(action='DESELECT')
        for obj in selected:
            obj.select_set(True)
        with open(obj_path + ".sent", "w", encoding="utf-8") as marker:
            marker.write("%f\n" % time.time())
        return

    _images_on_disk()

    # Each option is here because the editor's importer depends on it:
    #  - the axes undo the Y-up the editor wrote, so vertices land where they were;
    #  - colours carry the game's baked lighting, which a mesh must not lose;
    #  - triangles are what the game draws, and fixing the split here means the
    #    editor never has to guess how a quad was meant to be cut;
    #  - materials keep their tex_XXXXXXXX names, which is how a face finds its
    #    texture again.
    _mesh_export(obj_path)

    # Materials with no image of their own get their Base Color baked. Faces
    # whose UVs could not hold a bake were unwrapped for it: the OBJ is then
    # written again carrying those UVs, and the user's own put back.
    saved_uvs = {}
    try:
        baked = _bake_base_colours(obj_path, saved_uvs)
        if saved_uvs:
            _mesh_export(obj_path)
    finally:
        _restore_uvs(saved_uvs)
    if baked:
        _add_map_kd(os.path.splitext(obj_path)[0] + ".mtl", baked)

    with open(obj_path + ".sent", "w", encoding="utf-8") as marker:
        marker.write("%f\n" % time.time())


def _mesh_export(obj_path):
    _obj_export(
        filepath=obj_path,
        check_existing=False,
        forward_axis='NEGATIVE_Z',
        up_axis='Y',
        global_scale=1.0,
        apply_modifiers=True,
        apply_transform=True,
        export_selected_objects=False,
        export_uv=True,
        export_normals=True,
        export_colors=True,
        export_materials=True,
        export_triangulated_mesh=True,
        export_object_groups=False,
        export_material_groups=False,
        export_vertex_groups=False,
        export_smooth_groups=False,
        path_mode='RELATIVE',
    )


def _send(report=None):
    obj_path = _obj_path()
    if not obj_path:
        return False
    try:
        _export(obj_path)
    except Exception as error:  # the save itself must not be lost to this
        print("FRS quick edit: export failed:", error)
        if report:
            report({'ERROR'}, "FRS: export failed: %s" % error)
        return False
    print("FRS quick edit: sent", obj_path)
    if report:
        report({'INFO'}, "Sent to FRS World Editor")
    return True


@persistent
def _on_save(_dummy=None, *_rest):
    _send()


class FRS_OT_send(bpy.types.Operator):
    """Write the OBJ back and have FRS World Editor load it"""
    bl_idname = "frs.send_to_editor"
    bl_label = "Send to FRS World Editor"

    def execute(self, context):
        return {'FINISHED'} if _send(self.report) else {'CANCELLED'}


def _menu(self, _context):
    self.layout.separator()
    self.layout.operator(FRS_OT_send.bl_idname, icon='EXPORT')


def _frame_view():
    # The UI is not up while the script runs, so the view is set on the first
    # tick after it is.
    for window in bpy.context.window_manager.windows:
        for area in window.screen.areas:
            if area.type != 'VIEW_3D':
                continue
            space = area.spaces.active
            # A street runs to hundreds of units; the default clip end of a
            # thousand cuts the far half away as soon as the view pulls back.
            space.clip_start = 0.1
            space.clip_end = 20000.0
            space.shading.type = 'SOLID'
            space.shading.color_type = 'TEXTURE'
            region = next((r for r in area.regions if r.type == 'WINDOW'), None)
            if region is None:
                continue
            with bpy.context.temp_override(window=window, area=area, region=region):
                bpy.ops.view3d.view_all(center=False)
    return None


def _setup(obj_path):
    bpy.app.driver_namespace["frs_quickedit_obj"] = obj_path

    blend_path = os.path.splitext(obj_path)[0] + ".blend"

    if os.path.exists(blend_path):
        # Opened again for the same selection: the earlier work is in the .blend.
        bpy.ops.wm.open_mainfile(filepath=blend_path)
    else:
        # A clean scene: the default cube, camera and light would otherwise be
        # written into the OBJ as objects the editor has never heard of.
        for obj in list(bpy.data.objects):
            bpy.data.objects.remove(obj, do_unlink=True)

        bpy.ops.wm.obj_import(filepath=obj_path, forward_axis='NEGATIVE_Z', up_axis='Y')

        # The game's surfaces are open on the back, and Blender draws backfaces
        # the same as front ones, which hides which side a face is on.
        for material in bpy.data.materials:
            material.use_backface_culling = True

        bpy.app.driver_namespace["frs_quickedit_obj"] = obj_path
        if _collision_mode():
            _setup_collision(obj_path)

        bpy.ops.wm.save_as_mainfile(filepath=blend_path)

    bpy.app.driver_namespace["frs_quickedit_obj"] = obj_path
    if _on_save not in bpy.app.handlers.save_post:
        bpy.app.handlers.save_post.append(_on_save)

    if not bpy.app.background:
        bpy.app.timers.register(_frame_view, first_interval=0.2)


def register():
    bpy.utils.register_class(FRS_OT_send)
    bpy.types.TOPBAR_MT_file.append(_menu)


# The OBJ importer and exporter this relies on -- the axis options, vertex
# colours both ways -- are the ones Blender has shipped since 3.6. Only 5.2
# has been tried.
MINIMUM_BLENDER = (3, 6, 0)


def _too_old():
    message = ("FRS World Editor needs Blender %d.%d or newer; this is %s. "
               "Choose another in the editor: File > Choose Blender."
               % (MINIMUM_BLENDER[0], MINIMUM_BLENDER[1], bpy.app.version_string))
    print("FRS quick edit:", message)
    if bpy.app.background:
        return

    def warn():
        def draw(self, _context):
            self.layout.label(text=message)
        bpy.context.window_manager.popup_menu(draw, title="FRS World Editor", icon='ERROR')
        return None
    bpy.app.timers.register(warn, first_interval=0.5)


def main():
    if bpy.app.version < MINIMUM_BLENDER:
        _too_old()
        return
    args = _args()
    if not args:
        print("FRS quick edit: no OBJ given")
        return
    obj_path = os.path.abspath(args[0])
    if not os.path.exists(obj_path):
        print("FRS quick edit: not found:", obj_path)
        return
    register()
    if os.path.exists(obj_path + ".collision"):
        _register_collision()
    _setup(obj_path)


main()
