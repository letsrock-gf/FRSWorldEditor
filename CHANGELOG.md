# Changelog

Changes of the NFS World port. The original editor's own history is in
[its repository](https://github.com/chrystianfarias/FRSWorldEditor).

## Unreleased (changes since 0.2.7-nfsw.3)

### Roads

- **Baked roads go into the game's road graph** (`L5RA.BUN` chunk 0x3B800):
  nodes, segments, roads, lane profiles and lane maps, kept in the edit list
  as `G` lines. Loose ends within 30 m join the game's roads (the segment and
  the road are split there), and the new segments are listed in the collision
  grid. Roads > Show the Road Graph draws the game's graph with the new roads.
  A save refuses a graph with a loop of single ways on it, which freezes the
  game's traffic. In the game (2 Dec 2026, a test road beside one of the
  game's) the game bound the new tables and ran 90 s without a crash; no
  traffic car or GPS route was seen on a new segment yet.
- A save also puts in the roads of `nfsw-models\routes-<region>.txt` (`G`
  lines, roads taken from another game's routes); the editor's road ends may
  join them. A routes file that places every lane and names its connectors
  brings its own junctions. Imported roads meet at junctions the way the
  game's own do: each ends at its own node short of the crossing, and curved
  connectors join the ends.
- A zone widened by the bake is one outline round the zone and its corridors,
  so laps no longer make holes in it.
- Select all roads joined to the selected one, export them to a road network
  file, and import such a file (or the original editor's `roads-<region>.txt`)
  at the view centre.
- The lane, sidewalk, wall and median lists also hold the map's own road
  textures. A wall with a native NFS World texture turns it upright.
- Street lights: Mount Ground or Wall. A wall light goes on the tunnel's wall
  or the road's wall, facing the road, and follows a tapered wall. The preview
  draws the lights' flares after the road.
- Flat road walls and guardrails keep the face towards the road in the game.
- A baked road piece edited in Blender stays as edited: later bakes keep it,
  Ctrl+Z takes the edit back.
- Road node markers are drawn at half size and translucent unless selected.

### Lights

- Lamps placed or moved on NFS World take their lights with them: the save
  moves, removes and adds the eLights of the sections' light packs at the
  lamps' transforms.
- Hand-placed lights also light placed objects, and the NFS World bake writes
  their colours into the game's models.

### Moving scenery

- The view plays NFS World's moving scenery as `nfsw.exe` does: the spins and
  swings of animated parts, texture scroll and the texture animations of the
  packs.
- Edit list `XS` lines give a new texture its own scroll (it no longer copies
  its donor's), `XA` lines write a texture animation, and `XO` lines write a
  placed object's motion as a section animation tree. The region dump writes
  Underground 2's animations, scrolls and posed animated parts.

### Editing

- Redo (Ctrl+Y, Ctrl+Shift+Z) for every kind of edit, in the editor-wide
  order, including texture replacement, Blender saves and Markers. The Edit
  menu greys Undo and Redo when there is nothing to take.
- The gizmo moves, rotates and scales every selected object at once, about
  the group's centre or each about its own origin (the Pivot button beside
  Scale, or the period key). Selected collision polygons get the same gizmo.
- G and Objects > Move bring the move gizmo up and leave the mouse free.
- Game physics: Heavy (1000 kg) and Very heavy (3000 kg) presets.
- `FRS_VIEW_START` opens the editor framed on a point with the collision
  shown.

### New models and textures

- A model replaced whole in Blender replaces the game model everywhere it is
  placed.
- A Blender save bakes the base colour of materials built from nodes into an
  image the editor reads.
- Imported materials with a normal or specular map become the game's
  normal-map materials. A new image's material is never the water's, and a
  section drawn with WorldFE (the garage) gets no normal-mapped material.
- A new image texture repeats both ways.
- A new texture name longer than 31 characters ends in the hash of the whole
  name, and another image under a name already made gets a number.
- An `X` line may name a texture's largest side (1024, 2048).
- A copied game texture lends its own material to a new model.
- A model placed inside a place of its own, such as the garage, stays in that
  place's section.
- Every import keeps its OBJ and image under a new name, so closing unsaved
  never breaks the last save.

### Saving and collision

- The third word of a texture section's table entry is measured the way the
  game copies the section's chunks: a model replaced whole no longer overruns
  the game's block and crashes it.
- A file an earlier save grew and no edit needs any more is put back as
  shipped.
- The collision grid's file is written whenever another file's boxes or the
  roads need its grid; the region header grows west only when the grid itself
  was rewritten, and the road graph keeps that widening.
- An added collision polygon listed twice in a pack is read once.
- A barrier end whose nearest layer is more than 1 m from its height keeps
  its height.

### Speed and stability

- On a 650-section edit list: a save 62 s -> 9 s, the window frozen at
  opening 57 s -> 23 s. The saved files are byte for byte those of the build
  before.
- Collision first shown, saves and paste in the scene tree are faster.
- The selection drops picks of replaced models (a crash after a save or a
  bake). Log lines carry the time and the previous run's log is kept.
- When the window does not answer for 0.4 s, the log says for how long and
  where the editor's thread was (`stall:` lines).

### Tools

- New scripted checks in `tools/nfsw`: the road graph (`verify_roadgraph.py`,
  `verify_roadhang.py`, and `test_roadgraph_live.ps1` in the game), redo
  (`test_redo.ps1`), the gizmo (`test_gizmo_multi.ps1`,
  `test_gizmo_collision.ps1`), Blender road pieces (`test_roadblender.ps1`),
  heavy props (`test_physics_heavy.ps1`), moving scenery (`anim_shots.ps1`,
  `anim_spin.py`, `tex_motion.py`, `verify_objects.py`) and node-material
  bakes (`blender_bake_test.py`).
- Scripts that may take a lock on the game read its script from
  `FRS_GAME_LOCK`; `test_roadgraph_live.ps1` starts the game with the command
  in `FRS_GAME_LAUNCH`.

## 0.2.7-nfsw.3 (2026-11-23)

### Roads

- **Roads > Bake writes to NFS World.** The road becomes new models, its
  collision becomes new polygons named asphalt, concrete or grass, and its
  street lights become placed objects. Ctrl+Z takes the bake back; Roads >
  Remove baked roads takes it out and keeps the ground fitted under it.
  Traffic and GPS are not written.
- Copy and paste of a road's properties from the right-click menu.

### Collision

- Wall shapes, copy and paste of collision, one-sided walls.
- Gizmo: a centre dot to move freely with snap to vertex, edge or face, and
  scale per axis (Ctrl scales all three).
- Ground that no collision box holds makes the nearest box grow as far as the
  game's grid reaches.
- Launch Game finds ground that was added by edits. Before, with the camera
  over added ground it found none and the car stayed where the game put it.

### Cars

- The game's cars are listed in the Library with a preview, and can be placed
  as scenery with paint, wheels and finish. Checked by script and in the
  editor; not confirmed in the game yet.

### New models and textures

- Copies of shipped models that the game instances are read and placed.
- A new texture can name the texture section that holds it.
- A section's culling tree grows when every node is full.
- Checked by script on the written files; not confirmed one by one in the
  game.

### Speed

- Save with many added collision polygons: the cut of the ground under raised
  pieces went from about 80 minutes to about 1 minute on a list with 160 000
  added polygons.
- Open: encoded textures and parsed OBJ files are kept between runs, and
  collision meshes are built the first time collision is shown.
- The Edits panel no longer reads the whole list every frame. With 28 000
  edits a frame took about 0.6 s; it takes about 18 ms now.

### Experimental

- The collision grid can grow west of the shipped map, and collision packs can
  live outside the shared collision section, for regions added beside Palmont.
- `FRS_DUMP_REGION` in the environment writes an opened region to OBJ, TGA and
  text files.

## 0.2.7-nfsw.2 (2026-11-20)

- **Launch Game / Fast test set themselves up.** The setup's plugins page
  installs an ASI loader (`dinput8.dll`, kept if the game already has one) and
  `editor-fast-test.asi`, which passes the title and the driver select and
  puts the car at the editor's camera. The first Launch Game asks what starts
  your game and keeps the answer as `editor-launch.cmd` in the game folder.
- The setup says when your `nfsw.exe` is another build than the one the port
  was made on.
- Launch Game no longer starts the game the slow way when there is no ground
  under the camera.

## 0.2.7-nfsw.1 (2026-11-20)

First package: the original at 0.2.7 plus the NFS World work.

- Opens Need for Speed World's map, Palmont, straight from the game's files.
- Save (Ctrl+Shift+S) writes into the map's own files; the shipped ones are
  kept in `TRACKS\frs-original`.
- Written to the game: objects removed, moved and placed (with their physics),
  models edited in Blender, new models, replaced and new textures, collision
  deleted, added, moved and re-surfaced.
- Dark theme, texture search, per-side collision walls, a setup row for Need
  for Speed World.
