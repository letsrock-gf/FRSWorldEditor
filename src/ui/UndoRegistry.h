#pragma once

#include "core/Log.h"
#include "core/Types.h"

#include <algorithm>
#include <typeinfo>
#include <vector>

// One Ctrl+Z, and one Ctrl+Y, for the whole editor.
//
// Every part of the editor that changes something -- roads, terrain, the
// game's ground, collision, placed objects, meshes -- keeps its own history,
// because only it knows how to take its own change back. What they share is
// the order: each step is stamped from one clock, and Ctrl+Z takes back the
// most recent step of whichever part made it.
//
// Redo walks the same order forward. A part that takes a step back keeps the
// state it is leaving -- captured the same way it captured the state before
// the step -- under the step's own stamp, so Ctrl+Y puts back first the step
// undone last, whichever part owns it. A step put back keeps its stamp too:
// everything still done is then older than everything undone, which is what
// lets a new edit be told apart (see DropStaleRedo).
class UndoParticipant {
public:
    virtual ~UndoParticipant() = default;
    // The stamp of this part's most recent step that can still be undone; 0
    // when it has none.
    virtual u64 LatestUndoStamp() const = 0;
    // Takes that step back. False when it could not.
    virtual bool UndoLatest() = 0;
    // The stamp of the step this part undid last and has not put back yet; 0
    // when it has none.
    virtual u64 LatestRedoStamp() const { return 0; }
    // Puts that step back. False when it could not.
    virtual bool RedoLatest() { return false; }
    // Forgets the steps that could be put back: a new edit was made after them.
    virtual void ClearRedo() {}
};

namespace undo {

inline u64& Clock() {
    static u64 clock = 0;
    return clock;
}

// A stamp for a step being recorded now: later steps get larger ones.
inline u64 NextStamp() { return ++Clock(); }

inline std::vector<UndoParticipant*>& Participants() {
    static std::vector<UndoParticipant*> all;
    return all;
}

inline void Register(UndoParticipant* participant) {
    auto& all = Participants();
    if (std::find(all.begin(), all.end(), participant) == all.end()) all.push_back(participant);
}

inline void Unregister(UndoParticipant* participant) {
    auto& all = Participants();
    all.erase(std::remove(all.begin(), all.end(), participant), all.end());
}

// A new edit after an undo ends the steps that could be redone. Parts notice
// their own edits at different times (some only when asked), so this is
// checked whenever the history is used rather than when a step is recorded:
// a step still done that is newer than a step undone can only be a new edit,
// since undo and redo keep every done step older than every undone one. A
// step recorded and then dropped as empty leaves no trace, and does not cost
// the redo steps.
inline void DropStaleRedo() {
    u64 newestDone = 0, oldestUndone = 0;
    for (UndoParticipant* p : Participants()) {
        newestDone = std::max(newestDone, p->LatestUndoStamp());
        const u64 s = p->LatestRedoStamp();
        if (s && (!oldestUndone || s < oldestUndone)) oldestUndone = s;
    }
    if (!oldestUndone || newestDone < oldestUndone) return;
    LOG_INFO("redo: a new edit (stamp %llu) ends the steps that could be redone", (unsigned long long)newestDone);
    for (UndoParticipant* p : Participants()) p->ClearRedo();
}

// The part whose step is the most recent, or null when nothing can be undone.
inline UndoParticipant* Latest() {
    DropStaleRedo();
    UndoParticipant* best = nullptr;
    u64 stamp = 0;
    for (UndoParticipant* p : Participants()) {
        const u64 s = p->LatestUndoStamp();
        if (s > stamp) { stamp = s; best = p; }
    }
    return best;
}

// The part whose undone step comes first going forward (the one undone
// last), or null when nothing can be redone.
inline UndoParticipant* LatestRedo() {
    DropStaleRedo();
    UndoParticipant* best = nullptr;
    u64 stamp = 0;
    for (UndoParticipant* p : Participants()) {
        const u64 s = p->LatestRedoStamp();
        if (s && (!stamp || s < stamp)) { stamp = s; best = p; }
    }
    return best;
}

// Ctrl+Z: the most recent step, of whichever part made it.
inline bool UndoLatest() {
    UndoParticipant* p = Latest();
    // Which part took the step back, for tests driven by posted commands.
    LOG_INFO("undo: %s, stamp %llu", p ? typeid(*p).name() : "nothing to undo",
             (unsigned long long)(p ? p->LatestUndoStamp() : 0));
    return p && p->UndoLatest();
}

// Ctrl+Y and Ctrl+Shift+Z: the step undone last, of whichever part undid it.
inline bool RedoLatest() {
    UndoParticipant* p = LatestRedo();
    LOG_INFO("redo: %s, stamp %llu", p ? typeid(*p).name() : "nothing to redo",
             (unsigned long long)(p ? p->LatestRedoStamp() : 0));
    return p && p->RedoLatest();
}

// Commands only a scripted check sends (tools\nfsw\test_redo.ps1), and only
// acted on when FRS_TEST_REDO is set: each makes one small edit of its part's
// kind, or logs what the parts hold, so the check can undo and redo them
// through the Edit menu's own commands.
constexpr int kTestPlaceCommand     = 44901;   // a copy of a placed object, 5 m away
constexpr int kTestCollisionCommand = 44902;   // one ground quad of collision
constexpr int kTestRoadCommand      = 44903;   // a road node moved 3 m
constexpr int kTestStateCommand     = 44904;   // "redo test: ..." lines with each part's state
constexpr int kTestMarkerCommand    = 44905;   // a marker placed 10 m from the first one
constexpr int kTestMarkerMoveCommand= 44906;   // the last placed marker moved 3 m
constexpr int kTestTextureCommand   = 44907;   // a texture replaced with FRS_TEST_REDO_IMAGE
constexpr int kTestTexture2Command  = 44908;   // the same texture replaced with FRS_TEST_REDO_IMAGE2
// The gizmo on several objects (tools\nfsw\test_gizmo_multi.ps1): "gizmo test: ..." lines.
constexpr int kTestGizmoPlaceCommand = 44909;  // three copies of a map object around it, selected, seen from above
constexpr int kTestGizmoStateCommand = 44910;  // each selected object's position, heading and scale
constexpr int kTestGizmoDragCommand  = 44911;  // one gizmo drag in the current mode (Viewport::TestGizmoDrag), kept;
                                               // +1 called off with Esc, +2 with the right button
constexpr int kTestGizmoMixedCommand = 44914;  // the first two copies and the map object itself, Ctrl-clicked
// The gizmo on collision polygons (tools\nfsw\test_gizmo_collision.ps1): "collision gizmo test: ..." lines; the
// drags are the commands above.
constexpr int kTestCollisionPickCommand  = 44915;  // two ground polygons and a barrier near each other, selected, seen from above
constexpr int kTestCollisionStateCommand = 44916;  // the selection as found, then those three selected again and logged

} // namespace undo
