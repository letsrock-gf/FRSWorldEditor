#pragma once

#include "io/CollisionEdit.h"
#include "nfs/World.h"
#include "render/WorldRenderer.h"
#include "ui/EditorExtension.h"
#include "ui/UndoRegistry.h"
#include "ui/Viewport.h"

#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace nfs { class World; }

// What the collision tools need from the editor window.
struct CollisionToolsHost {
    HINSTANCE instance = nullptr;
    HWND      window = nullptr;
    HMENU     menu = nullptr;
    HACCEL*   accelerators = nullptr;     // extended with the tools' keys
    Viewport* viewport = nullptr;
    PropertiesPanel* properties = nullptr;
    std::function<nfs::World*()> world;
    std::function<void(const std::wstring&)> status;   // the status bar's message part
    std::function<void()> menuChecks;                   // the window's UpdateMenuChecks
    std::function<bool()> busy;                         // another tool edits the selection (the mesh editor)
};

// Collision editing inside the editor: the Collision menu, the drawing tools
// and the selection's properties. Built into every build, as an editor
// extension of its own (ui/EditorExtension.h) plus a viewport tool.
//
// Tools (Collision menu, or the keys):
//   Ctrl+Shift+W  barrier: a wall of unbounded height, point by point
//   Ctrl+Shift+H  wall with a real height (+/- change it)
//   Ctrl+Shift+G  ground: an outline, filled
// Click to add a point (snapping to collision corners; Alt to place freely),
// Backspace takes the last back, Enter or a double click finishes, Esc
// cancels. With collision polygons selected, the gizmo (G brings up its move
// handles) moves, turns and scales them (copies in neighbouring sections
// included), Del deletes them, and the properties
// panel sets their surface. Selected objects get collision made from their
// mesh (the properties panel's Make collision, Ctrl+Shift+K).
//
// Ctrl+Z is the editor's undo for both kinds of edit it keeps until a save:
// collision, and objects placed, moved, turned or deleted -- the latter
// noticed by watching the placements settle after each change.
// Nothing reaches the game until the next save (Ctrl+Shift+S).
class CollisionTools : public EditorExtension, public ViewportTool, public UndoParticipant {
public:
    explicit CollisionTools(CollisionToolsHost host) : host_(std::move(host)) {}

    // Edit > Undo and Ctrl+Z of the whole editor: this tool's own unfinished
    // step first, then the latest step of whichever part made it.
    void UndoCommand() { Undo(); }
    // Edit > Redo, Ctrl+Y and Ctrl+Shift+Z: a move in hand is dropped first,
    // then the step undone last is put back, whichever part undid it.
    void RedoCommand() { Redo(); }
    // A point of a barrier being drawn or a move in hand: Ctrl+Z has
    // something to take back even when no part has a step.
    bool UnfinishedStep() const { return moving_ || !points_.empty(); }

    // The command Ctrl+Z sends (Collision > Undo), for a tool that takes it first.
    static constexpr int kUndoCommand = 44004;

    // The edits themselves, for anything else that makes collision -- a road
    // tool, a generator. Call RefreshAfterEdit() after changing through it.
    collision::Editor& Editor() { return editor_; }
    void RefreshAfterEdit();

    // ---- EditorExtension
    void OnCreate() override;
    bool OnCommand(int id) override;
    void UpdateMenuChecks(HMENU menu) override;
    void OnRegionLoaded() override;
    void OnRegionClosed() override;
    bool StatusText(std::wstring& text) const override;
    bool FillProperties(PropertiesPanel::View& view) override;
    bool ApplyProperties() override;
    bool DeleteSelection() override;
    void OnSaved() override;
    void EditRows(std::vector<EditsPanel::ExtraRow>& rows) override;
    void RevertRows(const std::vector<size_t>& indices) override;
    // Ctrl+C / Ctrl+V on selected collision polygons.
    bool Copy() override;
    void ClearClipboard() override { clipboard_.clear(); }
    bool Paste() override;

    // The collision log has a change in this section (the Edits tab lists
    // those one by one).
    bool LogCovers(const std::string& section);
    void Tick(float deltaSeconds) override;

    // ---- UndoParticipant (ui/UndoRegistry.h): collision and placements
    u64 LatestUndoStamp() const override;
    bool UndoLatest() override;
    u64 LatestRedoStamp() const override { return redo_.empty() ? 0 : redo_.back().stamp; }
    bool RedoLatest() override;
    void ClearRedo() override;

    // ---- ViewportTool
    bool MouseDown(int x, int y, WPARAM keys) override;
    bool MouseDoubleClick(int x, int y, WPARAM keys) override;
    void MouseMove(int x, int y) override;
    bool MouseWheel(int notches, WPARAM keys) override;
    bool KeyDown(WPARAM key, bool repeat) override;
    bool GizmoPivot(Vec3& pivot) override;
    void GizmoChanged(const Mat4& transform, bool done, bool keep) override;

private:
    enum class Mode { None, Barrier, Wall, Ground };
    // How a barrier or wall is drawn: point by point, or a closed outline
    // dragged out from a first click to a second.
    enum class Shape { Line, Box, Triangle };

    nfs::World* World() const { return host_.world ? host_.world() : nullptr; }
    WorldRenderer& Renderer() const { return host_.viewport->GetRenderer(); }
    void Status(const std::wstring& text) const { if (host_.status) host_.status(text); }

    void BuildMenu();
    std::wstring LogPath() const;
    void ExtendAccelerators();

    // Collision for the selected objects, from their meshes.
    void GenerateForSelection();

    // --- the undo history ----------------------------------------------------
    // What each step is, newest last: a collision edit (taken back by the
    // collision editor) or a state of the placements to go back to.
    struct PlacementState {
        std::vector<std::vector<nfs::LoadedSection::UserPlacement>> placements;
        std::vector<std::vector<std::pair<u32, u32>>> removed;
        std::vector<std::vector<u32>> imported;
        std::vector<char> changed;
    };
    PlacementState CapturePlacements() const;
    void RestorePlacements(const PlacementState& state);
    size_t PlacementSignature() const;
    void ResetHistory();
    void WatchHistory();
    enum class StepKind : char { Collision, Placements };
    struct Step { StepKind kind; u64 stamp; };   // stamp: the editor-wide undo order
    std::vector<Step> history_;
    std::vector<PlacementState> placementUndo_;
    // Steps undone, the last undone at the back, with their own stamps; the
    // collision editor keeps the packs, these the placements as they were.
    std::vector<Step> redo_;
    std::vector<PlacementState> placementRedo_;
    PlacementState settled_;          // the placements as they last came to rest
    size_t settledSignature_ = 0;
    u64 seenRecorded_ = 0, seenUndone_ = 0;

    void StartTool(Mode mode);
    // The closed outline of a Box or Triangle from the first click to `to`.
    std::vector<Vec3> ShapePoints(const Vec3& from, const Vec3& to) const;
    bool Dragging() const { return shape_ != Shape::Line && mode_ != Mode::Ground && mode_ != Mode::None; }
    void StopTool();
    void Finish();
    void UpdateOverlay();
    // The point a click at (x, y) would place, snapped. False over nothing.
    bool PointUnder(int x, int y, Vec3& point) const;

    std::vector<collision::PolygonRef> SelectionRefs() const;
    void SelectRefs(const std::vector<collision::PolygonRef>& refs);
    void SetSelectionSurface(u8 surface);
    void ClearSelectionRaceGroup();
    void SelectCopies();
    void FlipSelection();
    void Undo();
    void Redo();

    bool BeginMove();
    void UpdateMove(int x, int y);
    void EndMove(bool keep);

    CollisionToolsHost host_;
    collision::Editor editor_;

    Mode mode_ = Mode::None;
    Shape shape_ = Shape::Line;
    std::vector<nfs::CollisionPolygon> clipboard_;
    std::vector<Vec3> points_;
    Vec3 cursor_{};
    bool haveCursor_ = false;
    bool cursorSnapped_ = false;

    float wallHeight_ = 3.0f;
    u8 groundSurface_ = nfs::kSurfaceRoad;
    u8 wallSurface_ = nfs::kSurfaceSolidWall;

    bool  moving_ = false;
    float movePlane_ = 0.0f;       // height of the plane the drag is measured on
    Vec3  moveAnchor_{};
    float moveRise_ = 0.0f;
    size_t moveCount_ = 0;

    // The gizmo on the selection. The points it moves of one polygon: its
    // corners, or a barrier's two ends where they are drawn (then 0 and 1);
    // returns how many of the four count, 0 for no polygon.
    int GizmoPoints(const collision::PolygonRef& ref, Vec3 points[4]) const;
    bool gizmoDragging_ = false;
    Vec3 gizmoPivot_{};                                  // where the gizmo stood as the drag began
    std::vector<collision::PolygonRef> gizmoRefs_;       // the selection and its copies
    std::vector<nfs::CollisionPolygon> gizmoShapes_;     // each as the drag began
    std::vector<Vec3> gizmoPoints_;                      // four per polygon, as the drag began
    std::vector<Vec3> gizmoCentres_;                     // each polygon's own centre
    std::vector<collision::PolygonRef> testRefs_;        // the scripted gizmo check's polygons

    HMENU popup_ = nullptr;
};
