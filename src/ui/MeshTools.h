#pragma once

#include "io/CollisionEdit.h"
#include "render/WorldRenderer.h"
#include "ui/EditorExtension.h"
#include "ui/UndoRegistry.h"
#include "ui/Viewport.h"

#include <windows.h>

#include <array>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace nfs { class World; }

struct MeshToolsHost {
    HWND      window = nullptr;
    HMENU     menu = nullptr;
    HACCEL*   accelerators = nullptr;
    Viewport* viewport = nullptr;
    std::function<nfs::World*()> world;
    std::function<void(const std::wstring&)> status;
    std::function<void()> menuChecks;
    // Reads an exported OBJ back the way the Blender round trip does.
    std::function<void(const std::wstring& objPath)> importQuietly;
    int undoCommand = 0;                  // the editor's Ctrl+Z command
    // The collision tools: their editor, undo history and redraw.
    std::function<class CollisionTools*()> collision;
    // Another edit mode that takes Tab first when it has something picked
    // (a visibility zone's corners): start it, whether it is on, end it.
    std::function<bool()> otherBegin;
    std::function<bool()> otherActive;
    std::function<void()> otherEnd;
};

// A small mesh editor for the object selected in the viewport: vertices,
// edges or faces picked and moved, turned or scaled with the gizmo -- the
// shape changes on screen as it is dragged.
//
// Tab starts it on the one selected object and Tab again finishes: the model
// is then written the way an edit in Blender comes back (exported to an OBJ
// beside its manifest and imported quietly), so every rule of that round trip
// -- the section rebuilt around it, the edit listed and revertible -- holds
// here too. Vertex count and triangles never change; only positions do.
//
// A model is shared by every placement of it, and all of them change.
// 1 / 2 / 3 pick vertices, edges or faces while editing (the toolbar keeps
// the gizmo's move / rotate / scale), Ctrl+click adds, Ctrl+A takes all,
// Ctrl+Z steps back, Esc drops the selection, Mesh > Discard throws the edit away.
//
// With collision polygons selected instead (the collision layer shown), Tab
// edits the collision the same way: the selected polygons and the ones that
// share a corner with them, each copy in a neighbouring section moving with
// it. Ground and walls are faces, barriers are edges (only where they stand
// matters, not their height). Each drag is one step of the collision undo;
// the next save writes it. E extrudes the picked edges into new faces.
class MeshTools : public EditorExtension, public ViewportTool, public UndoParticipant {
public:
    explicit MeshTools(MeshToolsHost host) : host_(std::move(host)) {}

    bool Active() const { return active_; }
    // 0 vertices, 1 edges, 2 faces.
    int PickIndex() const { return (int)pick_; }

    // The Mesh menu's commands, for a control elsewhere that drives it (the
    // mode switch over the view).
    static constexpr int kEditCommand = 44501, kVerticesCommand = 44502, kEdgesCommand = 44503,
                         kFacesCommand = 44504, kFinishCommand = 44506,
                         kBakeCommand = 44508;   // handled by the window: its dialog

    // ---- EditorExtension
    void OnCreate() override;
    bool OnCommand(int id) override;
    void UpdateMenuChecks(HMENU menu) override;
    void OnRegionLoaded() override;
    void OnRegionClosed() override { Stop(false); }
    bool StatusText(std::wstring& text) const override;
    bool FillProperties(PropertiesPanel::View& view) override;
    bool DeleteSelection() override;
    bool MoveSelectionToView() override;
    void Tick(float deltaSeconds) override;   // diagnostics only (FRS_ANIM_REPORT)

    // ---- ViewportTool
    bool MouseDown(int x, int y, WPARAM keys) override;
    void MouseMove(int x, int y) override;
    bool MouseUp(int x, int y, WPARAM keys) override;
    // The box being dragged over the view, in its pixels, for the frame to draw.
    bool BoxRect(int& left, int& top, int& right, int& bottom) const;
    bool KeyDown(WPARAM key, bool repeat) override;
    bool GizmoPivot(Vec3& pivot) override;
    void GizmoChanged(const Mat4& transform, bool done, bool keep) override;

    // ---- UndoParticipant: the steps of the mesh being edited
    u64 LatestUndoStamp() const override { return active_ && !undoStamps_.empty() ? undoStamps_.back() : 0; }
    bool UndoLatest() override;
    u64 LatestRedoStamp() const override { return active_ && !redoStamps_.empty() ? redoStamps_.back() : 0; }
    bool RedoLatest() override;
    void ClearRedo() override { redo_.clear(); redoStamps_.clear(); }

private:
    enum class Pick { Vertex, Edge, Face };

    nfs::World* World() const { return host_.world ? host_.world() : nullptr; }
    WorldRenderer& Renderer() const { return host_.viewport->GetRenderer(); }
    void Status(const std::wstring& text) const { if (host_.status) host_.status(text); }

    bool Begin();
    bool BeginCollision();
    // With the collision shown and nothing picked: all of it around the
    // camera, gathered again as the camera moves on (the picked parts kept).
    bool BeginCollisionArea();
    void FollowCamera(bool force = false);
    // After an undo or a delete the packs' polygons are not where the session
    // had them: gathered again (the picked parts kept where they still are).
    void CatchUp();
    bool areaMode_ = false;
    Vec3 areaCentre_{};
    static constexpr float kAreaRadius = 90.0f;
    bool showRaceGroupsInEdit_ = false;   // race-only barriers stay out, as the view hides them
    // The edit session over these polygons (copies added): points, welds,
    // edges and faces. A polygon already in the session keeps its starting
    // shape, for Discard.
    bool BuildCollision(std::vector<collision::PolygonRef> refs);
    // E: each picked edge grows a new face, its far edge 2 m outward (up, for
    // the top of a wall) and picked, ready for the gizmo.
    void ExtrudeCollision();
    // F: fills between what is picked -- two edges become a face (ground,
    // or a wall when it stands up), two barrier edges or two barrier corners
    // a barrier joining them, three or four vertices a face.
    void FillCollision();
    // Puts new polygons in, makes them part of the session and picks the
    // edges or faces at these spots. False when nothing could be stored.
    bool AddToSession(const std::vector<nfs::CollisionPolygon>& polygons, const std::wstring& label);
    void Finish();                 // writes the edit
    void Stop(bool restore);       // leaves edit mode; `restore` puts the shape back
    void SetPickMode(Pick mode);
    void SelectAll();
    void Undo();

    // The edited positions into the parsed model (every stored copy) and the
    // GPU, so the view, picking and a later export all see them.
    void Push();
    std::vector<u32> SelectedWelds() const;
    Vec3 WeldPosition(u32 weld) const { return world_[weldVertices_[weld].front()]; }
    void UpdateOverlay();

    MeshToolsHost host_;
    bool active_ = false;
    Pick pick_ = Pick::Vertex;

    u32  modelHash_ = 0;
    std::string modelName_;
    Mat4 transform_, inverse_;
    size_t placements_ = 0;        // how many places draw this model

    std::vector<Vec3> world_;      // per model vertex, world space, as edited
    std::vector<Vec3> original_;   // as it was when editing began
    std::vector<Vec3> originalLocal_;   // the same, exactly as the model stores it
    std::vector<u32>  weldOf_;     // model vertex -> weld (vertices at one spot)
    std::vector<std::vector<u32>> weldVertices_;
    std::vector<std::pair<u32, u32>> edges_;     // welds
    std::vector<std::array<u32, 3>> faces_;      // welds

    std::set<u32> selected_;       // welds, edges or faces, by the pick mode
    std::vector<std::vector<Vec3>> undo_;
    std::vector<u64> undoStamps_;      // one per undo_ step, from undo::NextStamp()
    std::vector<std::vector<Vec3>> redo_;   // the shape as it was when each step was undone
    std::vector<u64> redoStamps_;      // one per redo_ step: its stamp before it was undone

    // Picking by area: a press over nothing starts it, a move of a few
    // pixels makes it a box, the release takes what lies inside.
    void SelectBox(int x0, int y0, int x1, int y1, bool add, bool subtract);
    bool boxPending_ = false, boxActive_ = false, boxAdd_ = false, boxSubtract_ = false;
    int  boxX0_ = 0, boxY0_ = 0, boxX1_ = 0, boxY1_ = 0;

    bool dragging_ = false;
    std::vector<Vec3> dragStart_;
    Vec3 pivotStart_{};
    HMENU popup_ = nullptr;

    // --- editing collision instead of a model ----------------------------------
    // Points: one per distinct corner of each polygon (a barrier has two, a
    // triangle three); world_ holds their positions and the welds join the
    // ones at one spot, so a shared corner and the edge copies move as one.
    struct CollisionPoint {
        u32 polygon = 0;   // index into collisionRefs_
        u8  slots = 0;     // corners it sets, bit per slot
        bool barrier = false;
        u8  quadCorner = 0;   // a barrier's: which corner of the wall it is drawn as (foot, top, top, foot)
    };
    class CollisionTools* Collision() const { return host_.collision ? host_.collision() : nullptr; }
    void ReadCollision();          // positions from the packs (after an undo)
    void PushCollision();          // positions into the packs, while dragging
    void StopCollision(bool restore);
    bool collision_ = false;
    std::vector<collision::PolygonRef> collisionRefs_;
    std::vector<collision::PolygonRef> collisionSelected_;   // the selection editing began from
    std::vector<nfs::CollisionPolygon> collisionStart_;      // as editing began
    std::vector<CollisionPoint> collisionPoints_;
    std::vector<u32> facePolygon_;   // per face, its polygon: a quad's two halves pick together
    u64 collisionUndone_ = 0;        // the editor's counter, to notice an undo
    bool collisionSteps_ = false;    // any drag kept
};
