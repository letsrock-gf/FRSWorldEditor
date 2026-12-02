#include "ui/Viewport.h"

#include "core/Log.h"
#include "nfs/GameFormat.h"
#include "render/RenderExtension.h"
#include "ui/Resource.h"

#include <windowsx.h>

#include <algorithm>
#include <cstring>

namespace {

const wchar_t* kViewportClass = L"FRSWorldEditor.Viewport";

// Background of an empty viewport: a neutral slate that reads as "no world
// loaded" without being mistaken for geometry.
constexpr u32 kClearColor = 0xFF1E2228;

// The placement dump and the reference check (several megabytes each, in the
// working directory) are for working on the editor: set FRS_DIAGNOSTICS=1.
bool DiagnosticDumps() {
    wchar_t value[8] = {};
    return ::GetEnvironmentVariableW(L"FRS_DIAGNOSTICS", value, 8) && value[0] == L'1';
}

} // namespace

bool Viewport::Create(HWND parent, int controlId) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_OWNDC | CS_DBLCLKS;   // the device keeps a private DC for presenting
        wc.lpfnWndProc   = &Viewport::WndProc;
        wc.hInstance     = ::GetModuleHandleW(nullptr);
        wc.hCursor       = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;    // Direct3D paints every pixel
        wc.lpszClassName = kViewportClass;

        if (!::RegisterClassExW(&wc)) {
            LOG_ERROR("failed to register the viewport window class");
            return false;
        }
        registered = true;
    }

    window_ = ::CreateWindowExW(0, kViewportClass, nullptr,
                                WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                0, 0, 16, 16,
                                parent, (HMENU)(INT_PTR)controlId,
                                ::GetModuleHandleW(nullptr), this);
    if (!window_) {
        LOG_ERROR("failed to create the viewport window");
        return false;
    }

    if (!context_.Create(window_)) {
        ::DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }

    renderer_.SetContext(&context_);

    // The panels draw in this device; its default-pool objects go round a reset.
    ui_.Init(window_, context_.Device());
    context_.beforeReset = [this] {
        renderer_.ReleaseDeviceObjects();   // the game look's reflection target
        ui_.DeviceLost();
    };
    context_.afterReset = [this] { ui_.DeviceReset(); };
    return true;
}

void Viewport::Destroy() {
    ui_.Shutdown();
    renderer_.Clear();
    context_.Destroy();
    if (window_) {
        ::DestroyWindow(window_);
        window_ = nullptr;
    }
}

LRESULT CALLBACK Viewport::WndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    Viewport* self = nullptr;

    if (message == WM_NCCREATE) {
        auto* create = (CREATESTRUCTW*)lParam;
        self = (Viewport*)create->lpCreateParams;
        // Publish the handle before the first message is handled: WM_NCCREATE
        // already needs it to reach DefWindowProc, and returning zero there
        // would abort the creation.
        self->window_ = window;
        ::SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = (Viewport*)::GetWindowLongPtrW(window, GWLP_USERDATA);
    }

    if (self) return self->Handle(message, wParam, lParam);
    return ::DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Viewport::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
    // The panels see everything first. Over a panel -- or typing into one --
    // the view itself does not react, unless it is in the middle of a drag of
    // its own (looking round, moving something).
    ui_.HandleMessage(window_, message, wParam, lParam);
    if (message == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && ui_.WantsMouse()) return TRUE;
    const bool busy = looking_ || Transforming() || GizmoDragging();
    if (!busy && ui_.WantsMouse()) {
        switch (message) {
            case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
                // The keys follow the click into a panel's fields.
                ::SetFocus(window_);
                return 0;
            case WM_LBUTTONUP:
                // A drag that began in the view ends there, wherever it is let go.
                if (::GetCapture() == window_) break;
                return 0;
            case WM_MOUSEWHEEL:
                return 0;
            case WM_MOUSEMOVE:
                gizmoHot_ = kGizmoNone;
                return 0;
            default:
                break;
        }
    }
    if (ui_.WantsKeyboard() && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_CHAR))
        return 0;

    switch (message) {
        case WM_SIZE:
            context_.Resize((u32)LOWORD(lParam), (u32)HIWORD(lParam));
            return 0;

        case WM_ERASEBKGND:
            return 1;  // never flash: Direct3D owns the client area

        case WM_PAINT: {
            PAINTSTRUCT paint;
            ::BeginPaint(window_, &paint);
            Tick(0.0f);
            ::EndPaint(window_, &paint);
            return 0;
        }

        case WM_RBUTTONDOWN:
            if (GizmoDragging()) { EndGizmoDrag(false); return 0; }
            if (Transforming()) { EndTransform(false); return 0; }
            BeginNavigate(wParam, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            EndLook();
            return 0;

        case WM_MBUTTONDOWN:
            if (GizmoDragging() || Transforming()) return 0;
            BeginNavigate(wParam, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_MOUSEMOVE:
            if (GizmoDragging()) {
                UpdateGizmoDrag(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), (wParam & MK_SHIFT) != 0);
                return 0;
            }
            if (Transforming()) {
                UpdateTransform(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                return 0;
            }
            if (!looking_)
                for (ViewportTool* tool : tools_) tool->MouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (!looking_) {
                // Which handle the pointer is over, to light it up.
                u32 section = 0;
                int placement = -1;
                Mat4 transform;
                if (GizmoTarget(section, placement, transform)) {
                    GizmoView view = CurrentGizmoView();
                    SetGizmoFrame(view, transform);
                    gizmoHot_ = GizmoHit(gizmoMode_, { transform.m[3][0], transform.m[3][1], transform.m[3][2] },
                                         view, (float)GET_X_LPARAM(lParam), (float)GET_Y_LPARAM(lParam));
                } else {
                    gizmoHot_ = kGizmoNone;
                }
            }
            if (looking_) {
                POINT cursor;
                ::GetCursorPos(&cursor);
                const int dx = cursor.x - lookAnchor_.x;
                const int dy = cursor.y - lookAnchor_.y;
                if (dx || dy) {
                    flying_ = false;
                    if (lookMode_ == LookMode::Orbit) {
                        camera_.Orbit(lookPivot_, (float)dx, (float)dy);
                    } else if (lookMode_ == LookMode::Pan) {
                        Pan((float)dx, (float)dy);
                    } else if (lookMode_ == LookMode::Zoom) {
                        // Up or right goes in, half a percent of the way a pixel.
                        const Vec3 toPivot = lookPivot_ - camera_.Position();
                        const float amount = 1.0f - std::pow(0.995f, (float)(dx - dy));
                        if (amount < 0.0f || Length(toPivot) > 1.0f)
                            camera_.SetPosition(camera_.Position() + toPivot * amount);
                    } else {
                        camera_.Rotate((float)dx, (float)dy);
                    }
                    // Pin the cursor so the look is never limited by screen edges.
                    ::SetCursorPos(lookAnchor_.x, lookAnchor_.y);
                }
            }
            return 0;

        case WM_MOUSEWHEEL: {
            const int notches = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            for (ViewportTool* tool : tools_)
                if (tool->MouseWheel(notches, wParam)) return 0;
            // While moving an object the wheel raises and lowers it, by a
            // quarter unit a notch, or a twentieth with Shift held.
            if (transform_ == TransformMode::Move) {
                const float step = (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) ? 0.05f : 0.25f;
                transformRise_ += notches * step;
                POINT cursor;
                ::GetCursorPos(&cursor);
                ::ScreenToClient(window_, &cursor);
                UpdateTransform(cursor.x, cursor.y);
                return 0;
            }
            // A smooth-scrolling mouse sends less than a whole notch at a time,
            // so the amount is kept as a fraction: rounding it lost every step.
            const float turned = (float)GET_WHEEL_DELTA_WPARAM(wParam) / (float)WHEEL_DELTA;

            // Held in a drag, the wheel sets the flying speed as it always did.
            if (looking_) {
                camera_.SetSpeed(Clamp(camera_.Speed() * std::pow(1.25f, turned), 0.5f, 20000.0f));
                return 0;
            }
            flying_ = false;

            // Blender: Ctrl+wheel slides sideways, Shift+wheel up and down.
            POINT cursor{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ::ScreenToClient(window_, &cursor);
            lookPivot_ = PivotAt(cursor.x, cursor.y);
            if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) { Pan(turned * 60.0f, 0.0f); return 0; }
            if (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT)   { Pan(0.0f, turned * 60.0f); return 0; }

            // Plain wheel: zoom on what is under the cursor.
            const Vec3 toPivot = lookPivot_ - camera_.Position();
            if (turned > 0.0f && Length(toPivot) < 1.0f) return 0;
            camera_.SetPosition(camera_.Position() +
                                toPivot * (1.0f - std::pow(1.0f - zoomStep_, turned)));
            return 0;
        }

        case WM_LBUTTONDBLCLK:
            for (ViewportTool* tool : tools_)
                if (tool->MouseDoubleClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), wParam)) return 0;
            [[fallthrough]];
        case WM_LBUTTONDOWN:
            ::SetFocus(window_);
            if (Transforming()) { EndTransform(true); return 0; }
            {
                // A tool's own selection is moved by the gizmo before the tool
                // sees the click as a pick.
                u32 section = 0;
                int placement = -1;
                Mat4 transform;
                if (GizmoTarget(section, placement, transform) && placement == kGizmoTool &&
                    BeginGizmoDrag(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)))
                    return 0;
            }
            for (ViewportTool* tool : tools_)
                if (tool->MouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), wParam)) return 0;
            if (BeginGizmoDrag(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
            PickAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam),
                   (wParam & MK_CONTROL) != 0, (wParam & MK_SHIFT) != 0);
            return 0;

        case WM_LBUTTONUP:
            if (GizmoDragging()) { EndGizmoDrag(true); return 0; }
            for (ViewportTool* tool : tools_)
                if (tool->MouseUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), wParam)) return 0;
            break;

        case WM_CAPTURECHANGED:
            if (GizmoDragging() && (HWND)lParam != window_) EndGizmoDrag(true);
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (wParam == VK_ESCAPE && GizmoDragging()) { EndGizmoDrag(false); return 0; }
            if (wParam == VK_ESCAPE && Transforming()) { EndTransform(false); return 0; }
            if (!looking_ && !Transforming() && !GizmoDragging()) {
                bool used = false;
                for (ViewportTool* tool : tools_)
                    if (!used) used = tool->KeyDown(wParam, (lParam & (1 << 30)) != 0);
                if (used) return 0;
            }
            if (!looking_ && !Transforming() && (lParam & (1 << 30)) == 0) {
                // G only brings the move gizmo up; the mouse stays free to drag it (02/12).
                if (wParam == 'G') { ::PostMessageW(::GetParent(window_), WM_COMMAND, ID_GIZMO_MOVE, 0); return 0; }
                if (wParam == 'R') { BeginTransform(TransformMode::Rotate); return 0; }

                if (wParam == 'F') { FrameSelection(); return 0; }
                if (wParam == 'X') {
                    ::PostMessageW(::GetParent(window_), WM_COMMAND, ID_OBJECT_DELETE, 0);
                    return 0;
                }
            }
            if (wParam < 256) keys_[wParam] = true;
            if (wParam == VK_ESCAPE) renderer_.ClearSelection();
            return 0;

        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (wParam < 256) keys_[wParam] = false;
            return 0;

        case WM_KILLFOCUS:
            // Releasing focus means the key-up will go somewhere else, so
            // forget everything rather than keep moving.
            std::memset(keys_, 0, sizeof(keys_));
            EndLook();
            return 0;

        case WM_GETDLGCODE:
            // Claim the arrow keys and WASD so the frame does not steal them.
            return DLGC_WANTALLKEYS;

        default:
            break;
    }

    return ::DefWindowProcW(window_, message, wParam, lParam);
}

bool Viewport::SelectionCentre(Vec3& centre) const {
    Aabb bounds;
    for (const PickResult& picked : renderer_.Selection()) bounds.Add(picked.worldBounds);
    if (!bounds.Valid()) return false;
    centre = bounds.Center();
    return true;
}

// The mesh under the cursor is the pivot: what the eye is on stays put while
// the view turns or closes in. Over the sky it is the selection, and with
// nothing selected a point as far away as the last pivot was.
Vec3 Viewport::PivotAt(int x, int y) {
    const Ray ray = RayAt(x, y);
    PickResult hit;
    if (renderer_.Pick(ray, hit)) {
        pivotDistance_ = std::max(hit.distance, 1.0f);
        return ray.origin + ray.direction * hit.distance;
    }
    Vec3 pivot;
    if (SelectionCentre(pivot)) return pivot;
    return ray.origin + ray.direction * pivotDistance_;
}

// Blender's buttons, on the middle button and on the right one alike:
//   drag            orbit around the mesh under the cursor
//   Shift + drag    pan
//   Ctrl + drag     zoom (middle button) -- on the right button, the old free
//                   look, for steering while flying with W A S D
void Viewport::BeginNavigate(WPARAM buttons, int x, int y) {
    const bool right = (buttons & MK_RBUTTON) != 0 && !(buttons & MK_MBUTTON);
    if ((buttons & MK_CONTROL) && right) { BeginLook(LookMode::Free); return; }

    lookPivot_ = PivotAt(x, y);
    if (buttons & MK_SHIFT)        BeginLook(LookMode::Pan);
    else if (buttons & MK_CONTROL) BeginLook(LookMode::Zoom);
    else                           BeginLook(LookMode::Orbit);
}

// Slides the view so the pivot's plane follows the drag pixel for pixel.
void Viewport::Pan(float pixelsX, float pixelsY) {
    const float distance = std::max(Length(lookPivot_ - camera_.Position()), 1.0f);
    const float perPixel = distance * 2.0f * std::tan(camera_.FieldOfView() * 0.5f) /
                           (float)std::max<u32>(context_.Height(), 1);
    camera_.SetPosition(camera_.Position() - camera_.Right() * (pixelsX * perPixel) +
                        camera_.Up() * (pixelsY * perPixel));
}

void Viewport::View(int command) {
    Vec3 about;
    if (!SelectionCentre(about)) about = camera_.Position() + camera_.Forward() * pivotDistance_;
    const float step = Radians(15.0f) / camera_.Sensitivity();
    flying_ = false;
    switch (command) {
        case ID_VIEW_FRONT:       camera_.OrbitTo(about,  kPi * 0.5f, 0.0f); break;
        case ID_VIEW_BACK:        camera_.OrbitTo(about, -kPi * 0.5f, 0.0f); break;
        case ID_VIEW_RIGHT:       camera_.OrbitTo(about, kPi, 0.0f); break;
        case ID_VIEW_LEFT:        camera_.OrbitTo(about, 0.0f, 0.0f); break;
        case ID_VIEW_TOP:         camera_.OrbitTo(about, camera_.Yaw(), -kPi); break;
        case ID_VIEW_BOTTOM:      camera_.OrbitTo(about, camera_.Yaw(), kPi); break;
        case ID_VIEW_OPPOSITE:    camera_.OrbitTo(about, camera_.Yaw() + kPi, -camera_.Pitch()); break;
        case ID_VIEW_ORBIT_LEFT:  camera_.Orbit(about, -step, 0.0f); break;
        case ID_VIEW_ORBIT_RIGHT: camera_.Orbit(about,  step, 0.0f); break;
        case ID_VIEW_ORBIT_UP:    camera_.Orbit(about, 0.0f, -step); break;
        case ID_VIEW_ORBIT_DOWN:  camera_.Orbit(about, 0.0f,  step); break;
        default: break;
    }
}

void Viewport::FrameSelection() {
    Aabb bounds;
    for (const PickResult& picked : renderer_.Selection()) bounds.Add(picked.worldBounds);
    if (!bounds.Valid()) { FrameWorld(); return; }

    // Far enough back to see all of it, looking the way the camera already does.
    const float distance = std::max(bounds.Radius(), 1.0f) / std::tan(camera_.FieldOfView() * 0.5f);
    flying_ = false;
    camera_.SetPosition(bounds.Center() - camera_.Forward() * distance);
}

void Viewport::BeginLook(LookMode mode) {
    lookMode_ = mode;
    if (looking_) return;

    looking_ = true;
    ::SetFocus(window_);
    ::SetCapture(window_);
    ::GetCursorPos(&lookAnchor_);
    ::ShowCursor(FALSE);
}

void Viewport::EndLook() {
    if (!looking_) return;

    looking_ = false;
    ::ReleaseCapture();
    ::SetCursorPos(lookAnchor_.x, lookAnchor_.y);
    ::ShowCursor(TRUE);
}

void Viewport::UpdateCamera(float deltaSeconds) {
    if (deltaSeconds <= 0.0f) return;

    // Only drive the camera from the keyboard while the viewport has focus, so
    // typing in a side panel does not fly the camera away. While the viewport
    // mirrors the game, the game is driving.
    if (::GetFocus() != window_ || camera_.HasExplicitView()) return;

    auto down = [this](int key) { return keys_[key]; };

    Vec3 movement;
    if (down('W') || down(VK_UP))    movement.y += 1.0f;
    if (down('S') || down(VK_DOWN))  movement.y -= 1.0f;
    if (down('D') || down(VK_RIGHT)) movement.x += 1.0f;
    if (down('A') || down(VK_LEFT))  movement.x -= 1.0f;
    if (down('E') || down(VK_PRIOR)) movement.z += 1.0f;
    if (down('Q') || down(VK_NEXT))  movement.z -= 1.0f;

    if (movement.x == 0.0f && movement.y == 0.0f && movement.z == 0.0f) return;
    flying_ = false;

    float speed = camera_.Speed();
    if (down(VK_SHIFT))   speed *= 6.0f;
    if (down(VK_CONTROL)) speed *= 0.15f;

    camera_.Move(Normalize(movement) * (speed * deltaSeconds));
}

void Viewport::FlyTo(const Vec3& position, float yaw, float pitch, float seconds) {
    flightFrom_ = camera_.Position();
    flightTo_ = position;
    yawFrom_ = camera_.Yaw();
    pitchFrom_ = camera_.Pitch();
    // The short way round: from 350 degrees to 10 is twenty, not 340.
    float turn = std::fmod(yaw - yawFrom_, 2.0f * kPi);
    if (turn > kPi) turn -= 2.0f * kPi;
    if (turn < -kPi) turn += 2.0f * kPi;
    yawTo_ = yawFrom_ + turn;
    pitchTo_ = pitch;
    flightTime_ = 0.0f;
    flightLength_ = std::max(0.05f, seconds);
    flying_ = true;
}

void Viewport::UpdateFlight(float deltaSeconds) {
    if (!flying_) return;
    flightTime_ += deltaSeconds;
    const float t = std::min(1.0f, flightTime_ / flightLength_);
    const float ease = t * t * (3.0f - 2.0f * t);
    // Up and over rather than straight through: the path rises by a share of
    // the distance and comes down again, so the city passes underneath.
    const Vec3 line = flightFrom_ + (flightTo_ - flightFrom_) * ease;
    const float lift = Length(flightTo_ - flightFrom_) * 0.15f * 4.0f * ease * (1.0f - ease);
    camera_.SetPosition({ line.x, line.y, line.z + lift });
    camera_.SetYawPitch(yawFrom_ + (yawTo_ - yawFrom_) * ease, pitchFrom_ + (pitchTo_ - pitchFrom_) * ease);
    if (t >= 1.0f) flying_ = false;
}

void Viewport::Tick(float deltaSeconds) {
    if (!context_.IsValid()) return;

    if (frameHook_) frameHook_(deltaSeconds);
    UpdateFlight(deltaSeconds);
    UpdateCamera(deltaSeconds);

    {
        u32 section = 0;
        int placement = -1;
        Mat4 transform;
        bool show = GizmoTarget(section, placement, transform);
        // While G moves things the gizmo stays drawn, following them: GizmoTarget refuses during a
        // transform (so it cannot be grabbed), but the user still wants to see where the move is.
        if (!show && transform_ == TransformMode::Move) {
            if (movingPoint_) {
                transform = AxisRotation({ 0.0f, 0.0f, 1.0f }, Radians(pointHeadingNow_));
                transform.m[3][0] = pointNow_.x;
                transform.m[3][1] = pointNow_.y;
                transform.m[3][2] = pointNow_.z;
                show = true;
            } else {
                Vec3 sum{};
                size_t found = 0;
                Mat4 current = Mat4::Identity();
                for (const Moving& one : moving_) {
                    if (!MovableTransform(one.section, one.placement, current)) continue;
                    sum += Vec3{ current.m[3][0], current.m[3][1], current.m[3][2] };
                    ++found;
                }
                if (found > 0) {
                    // One object keeps its own axes; several get world axes at their centre.
                    transform = found == 1 ? current : Mat4::Identity();
                    const Vec3 centre = sum * (1.0f / (float)found);
                    transform.m[3][0] = centre.x;
                    transform.m[3][1] = centre.y;
                    transform.m[3][2] = centre.z;
                    show = true;
                }
            }
        }
        renderer_.SetGizmo(show, gizmoMode_, { transform.m[3][0], transform.m[3][1], transform.m[3][2] },
                           gizmoActive_ != kGizmoNone ? gizmoActive_ : gizmoHot_, transform);
    }

    // A dialog opened from inside a frame would paint the view again while
    // the panels are half laid out.
    if (inFrame_) return;
    if (!context_.BeginFrame(kClearColor)) return;
    inFrame_ = true;
    const bool panels = ui_.Ready();
    if (panels) {
        ui_.BeginFrame(uiBars_);
        if (uiDraw_) uiDraw_();
    }
    renderer_.Render(camera_);
    if (panels) ui_.Render();
    if (world_ && (!captured_ || !capturedSecond_)) {
        captureClock_ += deltaSeconds;
        wchar_t path[MAX_PATH] = {};
        wchar_t wait[16] = L"6";
        ::GetEnvironmentVariableW(L"FRS_CAPTURE_DELAY", wait, 16);
        const float at = (float)_wtof(wait);
        if (!captured_ && captureClock_ > at && ::GetEnvironmentVariableW(L"FRS_CAPTURE", path, MAX_PATH)) {
            captured_ = true;
            context_.Device()->EndScene();
            LOG_INFO("capture %S: %s", path, context_.SaveBackBuffer(path) ? "saved" : "failed");
            context_.Device()->BeginScene();
        }
        // FRS_CAPTURE2: a second picture 0.4 s later, the camera unmoved --
        // what an animation changed in between.
        if (captured_ && !capturedSecond_ && captureClock_ > at + 0.4f) {
            capturedSecond_ = true;
            if (::GetEnvironmentVariableW(L"FRS_CAPTURE2", path, MAX_PATH)) {
                context_.Device()->EndScene();
                LOG_INFO("capture %S: %s", path, context_.SaveBackBuffer(path) ? "saved" : "failed");
                context_.Device()->BeginScene();
            }
        }
    }
    context_.EndFrame();
    inFrame_ = false;
}

void Viewport::PickAt(int x, int y, bool add, bool wholePack) {
    if (!context_.IsValid()) return;

    const float width  = (float)context_.Width();
    const float height = (float)context_.Height();
    if (width <= 0.0f || height <= 0.0f) return;

    const Ray ray = RayAt(x, y);

    // An extension's things win when nothing solid stands in front of them,
    // each in the order the extensions were added.
    for (const RenderExtension* extension : add ? std::vector<RenderExtension*>{} : renderer_.Extensions()) {
        int index = -1;
        float distance = 0.0f;
        if (!extension->Pick(ray, index, distance) || index < 0) continue;
        PickResult blocker;
        if (!renderer_.Pick(ray, blocker) || blocker.distance >= distance - extension->PickTolerance()) {
            renderer_.SelectExtension(extension, index);
            LOG_INFO("pick: extension item %d at distance %.1f", index, distance);
            return;
        }
    }

    // With the collision layer on, a click means the collision: it is what is
    // being looked at, and it lies on the road where the mesh would win.
    if (renderer_.CollisionVisible()) {
        PickCollisionAt(ray, add, wholePack);
        return;
    }

    PickResult hit;
    if (!renderer_.Pick(ray, hit)) {
        // Ctrl-clicking past everything is a miss, not an instruction to drop
        // a selection someone has been building up one object at a time.
        if (!add) renderer_.ClearSelection();
        LOG_INFO("pick: nothing under the cursor");
        return;
    }

    bool added = true;
    if (add) added = renderer_.ToggleSelection(hit);
    else     renderer_.SetSelection(hit);

    if (!added) {
        LOG_INFO("pick: '%s' removed from the selection, %zu left",
                 hit.object->name.c_str(), renderer_.Selection().size());
        return;
    }

    const nfs::SolidObject& object = *hit.object;
    const Vec3 at = hit.transform.TransformPoint(object.bounds.Valid()
                                                     ? object.bounds.Center()
                                                     : Vec3{});
    LOG_INFO("pick: '%s' in section %s, placed by %s, %u triangles, %zu textures",
             object.name.c_str(),
             hit.sectionName.empty() ? "?" : hit.sectionName.c_str(),
             hit.fromInstance ? "a scenery instance" : "its own header matrix",
             object.TriangleCount(), object.textureHashes.size());
    LOG_INFO("      centre (%.1f, %.1f, %.1f)  translation (%.1f, %.1f, %.1f)  "
             "distance %.1f  hash %08X",
             at.x, at.y, at.z,
             hit.transform.m[3][0], hit.transform.m[3][1], hit.transform.m[3][2],
             hit.distance, object.hash);
    LOG_INFO("      local bounds (%.1f, %.1f, %.1f)..(%.1f, %.1f, %.1f)  rows "
             "(%.3f %.3f %.3f) (%.3f %.3f %.3f) (%.3f %.3f %.3f)",
             object.bounds.min.x, object.bounds.min.y, object.bounds.min.z,
             object.bounds.max.x, object.bounds.max.y, object.bounds.max.z,
             hit.transform.m[0][0], hit.transform.m[0][1], hit.transform.m[0][2],
             hit.transform.m[1][0], hit.transform.m[1][1], hit.transform.m[1][2],
             hit.transform.m[2][0], hit.transform.m[2][1], hit.transform.m[2][2]);
}

void Viewport::SetWorld(nfs::World* world) {
    world_ = world;
    renderer_.Clear();
    if (!world_) return;
    renderer_.SyncWithWorld(*world_);
    if (DiagnosticDumps()) {
        renderer_.DumpPlacements(L"frs-placements.txt");
        renderer_.CheckReferences(L"frs-references.txt");
    }
}

void Viewport::RefreshWorld() {
    if (!world_) return;
    renderer_.SyncWithWorld(*world_);

    // Written on every load when asked for, because the moment it is worth
    // having is the moment something looks wrong, and asking for it then
    // means loading the region again.
    if (DiagnosticDumps()) renderer_.DumpPlacements(L"frs-placements.txt");
}

void Viewport::FrameBounds(const Aabb& bounds) {
    camera_.FrameBounds(bounds);
}

void Viewport::FrameWorld() {
    const Aabb bounds = renderer_.Bounds();
    if (bounds.Valid()) camera_.FrameBounds(bounds);
}

void Viewport::PickCollisionAt(const Ray& ray, bool add, bool wholePack) {
    CollisionPick hit;
    if (!renderer_.PickCollision(ray, hit)) {
        if (!add) renderer_.ClearSelection();
        LOG_INFO("pick: no collision under the cursor");
        return;
    }

    const nfs::LoadedSection& section = *world_->Loaded()[hit.section];
    const nfs::CollisionPack& pack = section.collision[hit.pack];
    const nfs::CollisionPolygon& polygon = pack.polygons[hit.polygon];
    const char* sectionName = section.info ? section.info->name.c_str() : "?";

    if (wholePack) {
        const size_t added = renderer_.SelectCollisionPack(hit, add);
        LOG_INFO("pick: collision of section %s, %zu polygons added, %zu selected",
                 sectionName, added, renderer_.CollisionSelection().size());
        return;
    }

    bool added = true;
    if (add) added = renderer_.ToggleCollisionSelection(hit);
    else     renderer_.SetCollisionSelection(hit);

    LOG_INFO("pick: collision %s #%u in section %s %s, bytes %02X %02X %02X %02X, "
             "%zu selected",
             polygon.barrier ? "barrier" : (polygon.quad ? "quad" : "triangle"),
             hit.polygon, sectionName, added ? "selected" : "removed",
             polygon.attributes[0], polygon.attributes[1], polygon.attributes[2],
             polygon.attributes[3], renderer_.CollisionSelection().size());
}

Ray Viewport::RayThrough(float x, float y) const {
    const float width  = (float)std::max(1u, context_.Width());
    const float height = (float)std::max(1u, context_.Height());

    // Built straight from the camera basis rather than by inverting the
    // view-projection: the same field of view that made the frame defines it.
    const float tanHalfFov = std::tan(camera_.FieldOfView() * 0.5f);
    const float ndcX = 2.0f * (x + 0.5f) / width - 1.0f;
    const float ndcY = 1.0f - 2.0f * (y + 0.5f) / height;

    Ray ray;
    ray.origin    = camera_.Position();
    ray.direction = Normalize(camera_.Forward()
                              + camera_.Right() * (ndcX * tanHalfFov * (width / height))
                              + camera_.Up() * (ndcY * tanHalfFov));
    return ray;
}

size_t Viewport::DetachNatives(bool remember) {
    // NFS World: one of the map's own objects is moved where it stands, by its
    // handle (SelectedMovables), and written as a moved record. Detaching it --
    // removing it and placing a copy -- would lose its flags and its levels of
    // detail, and is how Underground 2 does it, where nothing else can be written.
    if (nfs::IsWorld()) return 0;
    if (!world_) return 0;
    std::vector<std::pair<u32, int>> select;
    size_t converted = 0;
    for (const PickResult& picked : renderer_.Selection()) {
        if (picked.IsPlacement()) { select.push_back({ picked.loadedSection, picked.placement }); continue; }
        if (!picked.IsNative()) continue;
        nfs::LoadedSection* section = world_->MutableLoaded(picked.loadedSection);
        if (!section || (size_t)picked.native >= section->scenery.instances.size()) continue;
        const nfs::Scenery& scenery = section->scenery;
        const nfs::SceneryInstance& instance = scenery.instances[(size_t)picked.native];
        if (instance.infoIndex >= scenery.infos.size()) continue;
        const std::pair<u32, u32> key{ instance.sceneryNumber, instance.record };
        if (std::find(section->removedNatives.begin(), section->removedNatives.end(), key) !=
            section->removedNatives.end())
            continue;

        nfs::PlacedInstance placed;
        placed.modelHash = scenery.ModelHash(instance);
        placed.modelName = scenery.infos[instance.infoIndex].name;
        placed.transform = instance.transform;
        placed.flags = (u16)instance.flags;
        placed.infoTemplate = scenery.infos[instance.infoIndex].raw;
        if (const nfs::SolidObject* model = world_->FindModel(placed.modelHash)) {
            placed.modelBounds = model->bounds;
            placed.triangles = model->TriangleCount();
        }
        const bool wasChanged = section->placementsChanged;
        section->removedNatives.push_back(key);
        section->placements.push_back({ instance.sceneryNumber, placed });
        section->placementsChanged = true;
        const size_t index = section->placements.size() - 1;
        select.push_back({ picked.loadedSection, (int)index });
        if (remember) detached_.push_back({ picked.loadedSection, key, index, wasChanged });
        ++converted;
    }
    if (converted) {
        renderer_.RebuildInstances(*world_);
        renderer_.SelectPlacements(select);
        LOG_INFO("%zu of the map's own objects became placements, to be moved", converted);
    }
    return converted;
}

void Viewport::CancelDetach() {
    if (!world_ || detached_.empty()) return;
    for (auto it = detached_.rbegin(); it != detached_.rend(); ++it) {
        nfs::LoadedSection* section = world_->MutableLoaded(it->section);
        if (!section) continue;
        if (it->placement < section->placements.size())
            section->placements.erase(section->placements.begin() + (ptrdiff_t)it->placement);
        auto& removed = section->removedNatives;
        removed.erase(std::remove(removed.begin(), removed.end(), it->record), removed.end());
        section->placementsChanged = it->wasChanged;
    }
    detached_.clear();
    renderer_.ClearSelection();
    renderer_.RebuildInstances(*world_);
}

bool Viewport::SelectedPlacement(u32& loadedSection, int& placement) const {
    const auto& selection = renderer_.Selection();
    if (selection.size() != 1 || !selection.front().IsPlacement()) return false;
    loadedSection = selection.front().loadedSection;
    placement = selection.front().placement;
    return true;
}

std::vector<std::pair<u32, int>> Viewport::SelectedMovables() const {
    std::vector<std::pair<u32, int>> out;
    for (const PickResult& picked : renderer_.Selection()) {
        if (picked.IsPlacement())   out.push_back({ picked.loadedSection, picked.placement });
        else if (picked.IsNative()) out.push_back({ picked.loadedSection, NativeHandle(picked.native) });
    }
    return out;
}

bool Viewport::MovableTransform(u32 loadedSection, int handle, Mat4& transform) const {
    if (!world_ || loadedSection >= world_->Loaded().size()) return false;
    const nfs::LoadedSection& loaded = *world_->Loaded()[loadedSection];
    if (handle >= 0) {
        if ((size_t)handle >= loaded.placements.size()) return false;
        transform = loaded.placements[(size_t)handle].instance.transform;
        return true;
    }
    if (!IsNativeHandle(handle)) return false;
    const size_t native = (size_t)NativeOfHandle(handle);
    if (native >= loaded.scenery.instances.size()) return false;
    transform = loaded.scenery.instances[native].transform;
    return true;
}

void Viewport::SetPlacementTransform(u32 loadedSection, int placement, const Mat4& transform) {
    if (!world_) return;
    nfs::LoadedSection* section = world_->MutableLoaded(loadedSection);

    // One of the map's own: the instance takes the transform, and where it
    // stood is kept the first time, for undoing and for writing to the game.
    if (section && IsNativeHandle(placement)) {
        const size_t native = (size_t)NativeOfHandle(placement);
        if (native >= section->scenery.instances.size()) return;
        nfs::SceneryInstance& instance = section->scenery.instances[native];
        auto moved = std::find_if(section->movedNatives.begin(), section->movedNatives.end(),
                                  [&](const nfs::LoadedSection::MovedNative& m) {
                                      return m.sceneryNumber == instance.sceneryNumber &&
                                             m.record == instance.record;
                                  });
        if (moved == section->movedNatives.end())
            section->movedNatives.push_back({ instance.sceneryNumber, instance.record,
                                              instance.transform, transform });
        else
            moved->moved = transform;
        instance.transform = transform;
        section->placementsChanged = true;
        renderer_.UpdateNative(loadedSection, (int)native, transform);
        return;
    }

    if (!section || placement < 0 || (size_t)placement >= section->placements.size()) return;
    section->placements[(size_t)placement].instance.transform = transform;
    section->placementsChanged = true;
    renderer_.UpdatePlacement(loadedSection, placement, transform);
}

bool Viewport::GroundBelow(const Vec3& point, u32 loadedSection, int placement, float& height) {
    Ray ray;
    ray.origin = { point.x, point.y, point.z + 50.0f };
    ray.direction = { 0.0f, 0.0f, -1.0f };

    renderer_.SetPickExclusion(loadedSection, placement);
    PickResult hit;
    const bool found = renderer_.Pick(ray, hit);
    renderer_.SetPickExclusion(0, -1);
    if (!found) return false;
    height = ray.origin.z - hit.distance;
    return true;
}

std::vector<std::pair<u32, int>> Viewport::SelectedPlacements() const {
    std::vector<std::pair<u32, int>> out;
    for (const PickResult& picked : renderer_.Selection())
        if (picked.IsPlacement()) out.push_back({ picked.loadedSection, picked.placement });
    return out;
}

bool Viewport::BeginTransform(TransformMode mode) {
    if (!world_) return false;
    moving_.clear();
    movingPoint_ = false;
    detached_.clear();
    if (!renderer_.HasExtensionSelection()) DetachNatives(true);
    Vec3 sum{};
    Vec3 point;
    float heading = 0.0f;
    if (pointGet_ && pointGet_(point, heading)) {
        movingPoint_ = true;
        pointStart_ = pointNow_ = point;
        pointHeadingStart_ = pointHeadingNow_ = heading;
    }
    for (const auto& [section, placement] : movingPoint_ ? std::vector<std::pair<u32, int>>{}
                                                         : SelectedMovables()) {
        Mat4 start;
        if (!MovableTransform(section, placement, start)) continue;
        moving_.push_back({ section, placement, start });
        sum += Vec3{ start.m[3][0], start.m[3][1], start.m[3][2] };
    }
    if (moving_.empty() && !movingPoint_) {
        CancelDetach();
        LOG_INFO("move/rotate: select objects placed with Objects > Place Object or pasted first, "
                 "or a point an extension edits");
        return false;
    }
    if (!movingPoint_ && moving_.size() < renderer_.Selection().size())
        LOG_INFO("move/rotate: objects of the model library (no scenery record) stay where they are");

    transform_ = mode;
    transformPivot_ = movingPoint_ ? pointStart_ : sum * (1.0f / (float)moving_.size());
    transformRise_ = 0.0f;

    POINT cursor;
    ::GetCursorPos(&cursor);
    ::ScreenToClient(window_, &cursor);
    transformMouseX_ = cursor.x;

    // The point under the cursor on the pivot's horizontal plane is where the
    // drag is measured from, so nothing jumps to the cursor.
    const Ray ray = RayAt(cursor.x, cursor.y);
    transformAnchor_ = transformPivot_;
    if (std::fabs(ray.direction.z) > 1e-4f) {
        const float t = (transformPivot_.z - ray.origin.z) / ray.direction.z;
        if (t > 0.0f) transformAnchor_ = ray.origin + ray.direction * t;
    }

    ::SetFocus(window_);
    ::SetCapture(window_);
    LOG_INFO("%s %zu objects: move the mouse, click to keep, Esc or right-click to cancel%s",
             mode == TransformMode::Move ? "move" : "rotate", movingPoint_ ? (size_t)1 : moving_.size(),
             mode == TransformMode::Move ? "; the wheel raises and lowers" : "; Shift turns finely");
    return true;
}

void Viewport::UpdateTransform(int x, int y) {
    Vec3 shift{ 0.0f, 0.0f, transformRise_ };
    float degrees = 0.0f;

    if (transform_ == TransformMode::Move) {
        const Ray ray = RayAt(x, y);
        if (std::fabs(ray.direction.z) > 1e-4f) {
            const float t = (transformPivot_.z - ray.origin.z) / ray.direction.z;
            // Near the horizon the plane runs off to infinity; stop well short.
            if (t > 0.0f && t < 5000.0f) {
                const Vec3 at = ray.origin + ray.direction * t;
                shift.x = at.x - transformAnchor_.x;
                shift.y = at.y - transformAnchor_.y;
            }
        }
    } else if (transform_ == TransformMode::Rotate) {
        const bool fine = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
        degrees = (float)(x - transformMouseX_) * (fine ? 0.05f : 0.5f);
    }
    const float c = std::cos(Radians(degrees)), s = std::sin(Radians(degrees));

    if (movingPoint_) {
        // A point object stands on the street, so it follows the ground
        // under it -- looked for from a little above where it was, which keeps
        // it off the bridges and roofs overhead. The wheel lifts it from there.
        Vec3 at = { pointStart_.x + shift.x, pointStart_.y + shift.y, pointStart_.z };
        if (transform_ == TransformMode::Move) {
            Ray down;
            down.origin = { at.x, at.y, pointStart_.z + 3.0f };
            down.direction = { 0.0f, 0.0f, -1.0f };
            PickResult hit;
            if (renderer_.Pick(down, hit) && hit.distance < 30.0f) at.z = down.origin.z - hit.distance;
            at.z += transformRise_;
        }
        pointNow_ = at;
        pointHeadingNow_ = std::fmod(std::fmod(pointHeadingStart_ + degrees, 360.0f) + 360.0f, 360.0f);
        if (pointSet_) pointSet_(pointNow_, pointHeadingNow_, false);
        return;
    }

    for (const Moving& one : moving_) {
        Mat4 transform = one.start;
        // A turn about the world's vertical through the pivot: each object's
        // own axes turn, and its position swings round the pivot.
        for (int row = 0; row < 3; ++row) {
            const float px = one.start.m[row][0], py = one.start.m[row][1];
            transform.m[row][0] = px * c - py * s;
            transform.m[row][1] = px * s + py * c;
        }
        const float dx = one.start.m[3][0] - transformPivot_.x;
        const float dy = one.start.m[3][1] - transformPivot_.y;
        transform.m[3][0] = transformPivot_.x + dx * c - dy * s + shift.x;
        transform.m[3][1] = transformPivot_.y + dx * s + dy * c + shift.y;
        transform.m[3][2] = one.start.m[3][2] + shift.z;
        SetPlacementTransform(one.section, one.placement, transform);
    }
}

void Viewport::EndTransform(bool keep) {
    if (movingPoint_) {
        if (pointSet_) {
            if (keep) pointSet_(pointNow_, pointHeadingNow_, true);
            else pointSet_(pointStart_, pointHeadingStart_, false);
        }
        movingPoint_ = false;
        transform_ = TransformMode::None;
        ::ReleaseCapture();
        return;
    }
    if (!keep)
        for (const Moving& one : moving_) SetPlacementTransform(one.section, one.placement, one.start);
    transform_ = TransformMode::None;
    ::ReleaseCapture();
    if (keep) {
        std::vector<std::pair<u32, int>> moved;
        for (const Moving& one : moving_) moved.push_back({ one.section, one.placement });
        RehomePlacements(moved);
        detached_.clear();
    } else {
        // Cancelled: the map's own objects it took over go back to being theirs.
        CancelDetach();
    }
    moving_.clear();
}

void Viewport::RehomePlacements(std::vector<std::pair<u32, int>> placements) {
    // The map's own scenery stays in the section that ships it.
    placements.erase(std::remove_if(placements.begin(), placements.end(),
                                    [](const std::pair<u32, int>& p) { return p.second < 0; }),
                     placements.end());
    if (placements.empty()) return;
    if (!world_) return;

    // Work out where each one belongs before anything moves: taking one out
    // of a section shifts the indices of the ones after it.
    struct Move { u32 from; int index; size_t to; };
    std::vector<Move> moves;
    std::vector<std::pair<u32, int>> staying;
    for (const auto& [section, placement] : placements) {
        const nfs::LoadedSection* from = world_->MutableLoaded(section);
        if (!from || placement < 0 || (size_t)placement >= from->placements.size()) continue;
        const Mat4& t = from->placements[(size_t)placement].instance.transform;
        const size_t target = world_->SectionForPlacement({ t.m[3][0], t.m[3][1], t.m[3][2] });
        if (target == SIZE_MAX || target == section) staying.push_back({ section, placement });
        else moves.push_back({ section, placement, target });
    }
    if (moves.empty()) return;

    std::sort(moves.begin(), moves.end(), [](const Move& a, const Move& b) {
        return a.from != b.from ? a.from < b.from : a.index > b.index;
    });
    std::vector<std::pair<size_t, nfs::LoadedSection::UserPlacement>> taken;
    for (const Move& move : moves) {
        nfs::LoadedSection* from = world_->MutableLoaded(move.from);
        taken.push_back({ move.to, from->placements[(size_t)move.index] });
        from->placements.erase(from->placements.begin() + move.index);
        from->placementsChanged = true;
        // What stays behind in that section moves up past the gap.
        for (auto& [section, placement] : staying)
            if (section == move.from && placement > move.index) --placement;
    }

    std::vector<std::pair<u32, int>> selected = staying;
    for (auto& [target, placed] : taken) {
        nfs::LoadedSection* to = world_->MutableLoaded(target);
        if (!to || !to->info) continue;
        const u32 hash = placed.instance.modelHash;
        const size_t home = world_->ModelHome(hash);
        const bool library = home < world_->Loaded().size() && world_->IsLibrary(*world_->Loaded()[home]);
        if (!library && !to->HoldsModel(hash)) to->importedModels.push_back(hash);
        placed.sceneryNumber = to->info->number;
        to->placements.push_back(placed);
        to->placementsChanged = true;
        selected.push_back({ (u32)target, (int)to->placements.size() - 1 });
        LOG_INFO("placement of %s moved to section %s%s", placed.instance.modelName.c_str(),
                 to->info->name.c_str(), library ? "" : " (its model is copied there)");
    }

    renderer_.RebuildInstances(*world_);
    renderer_.SelectPlacements(selected);
}

// ---------------------------------------------------------------------------
// The gizmo
// ---------------------------------------------------------------------------

bool Viewport::GizmoTarget(u32& section, int& placement, Mat4& transform) const {
    // One placed object at a time, and not while G or R is already moving it.
    if (!world_ || Transforming()) return false;
    // A tool's own selection, when it has one.
    for (size_t i = 0; i < tools_.size(); ++i) {
        Vec3 pivot;
        if (!tools_[i]->GizmoPivot(pivot)) continue;
        transform = Mat4::Identity();
        transform.m[3][0] = pivot.x;
        transform.m[3][1] = pivot.y;
        transform.m[3][2] = pivot.z;
        section = (u32)i;
        placement = kGizmoTool;
        return true;
    }
    // An extension's point -- a road node -- takes the gizmo the same way:
    // its position, turned by its heading. kGizmoPoint marks it.
    if (renderer_.HasExtensionSelection() && pointGet_) {
        Vec3 position;
        float heading = 0.0f;
        if (!pointGet_(position, heading)) return false;
        transform = AxisRotation({ 0.0f, 0.0f, 1.0f }, Radians(heading));
        transform.m[3][0] = position.x;
        transform.m[3][1] = position.y;
        transform.m[3][2] = position.z;
        section = 0;
        placement = kGizmoPoint;
        return true;
    }
    // Several objects -- placed, the map's own, or both, as G moved them: the
    // gizmo stands at the centre of their origins with the world's axes, or
    // on the last one selected, with its own, when each turns on its own.
    {
        const auto movables = SelectedMovables();
        if (movables.size() >= 2) {
            Vec3 sum{};
            size_t found = 0;
            Mat4 last = Mat4::Identity();
            for (const auto& [s, handle] : movables) {
                if (!MovableTransform(s, handle, last)) continue;
                sum += Vec3{ last.m[3][0], last.m[3][1], last.m[3][2] };
                ++found;
            }
            if (found >= 2) {
                transform = last;
                if (pivotMode_ == PivotMode::Group) {
                    const Vec3 centre = sum * (1.0f / (float)found);
                    transform = Mat4::Identity();
                    transform.m[3][0] = centre.x;
                    transform.m[3][1] = centre.y;
                    transform.m[3][2] = centre.z;
                }
                section = 0;
                placement = kGizmoGroup;
                return true;
            }
        }
    }
    // NFS World: one of the map's own objects moves where it stands, and is
    // written to the game as a moved record (io/WorldWrite.cpp). Nothing is
    // detached, so its flags, its levels of detail and its place in the
    // section's tree stay what they were.
    if (nfs::IsWorld()) {
        if (renderer_.Selection().size() != 1) return false;
        const auto movables = SelectedMovables();
        if (movables.size() != 1) return false;
        section   = movables.front().first;
        placement = movables.front().second;
        return MovableTransform(section, placement, transform);
    }
    if (!SelectedPlacement(section, placement)) {
        // One of the map's own objects: the gizmo stands on it, and the
        // first drag makes it a placement.
        const auto& selection = renderer_.Selection();
        if (selection.size() != 1 || !selection.front().IsNative()) return false;
        transform = selection.front().transform;
        section = selection.front().loadedSection;
        placement = kGizmoNative;
        return true;
    }
    const nfs::LoadedSection* loaded = world_->Loaded()[section].get();
    if (placement < 0 || (size_t)placement >= loaded->placements.size()) return false;
    transform = loaded->placements[(size_t)placement].instance.transform;
    return true;
}

GizmoView Viewport::CurrentGizmoView() const {
    GizmoView view;
    const float width = (float)std::max<u32>(1, context_.Width());
    const float height = (float)std::max<u32>(1, context_.Height());
    view.viewProjection = camera_.ViewMatrix() * camera_.ProjectionMatrix(width / height);
    view.width = width;
    view.height = height;
    view.eye = camera_.Position();
    return view;
}

namespace {

// Where along the line origin + axis * t the ray passes closest.
bool ClosestOnAxis(const Vec3& origin, const Vec3& axis, const Ray& ray, float& t) {
    const Vec3 w = origin - ray.origin;
    const float b = Dot(axis, ray.direction);
    const float denominator = 1.0f - b * b;
    if (std::fabs(denominator) < 1e-4f) return false;     // looking straight down the axis
    t = (b * Dot(ray.direction, w) - Dot(axis, w)) / denominator;
    return true;
}

bool OnGround(const Ray& ray, float height, Vec3& point) {
    if (std::fabs(ray.direction.z) < 1e-4f) return false;
    const float s = (height - ray.origin.z) / ray.direction.z;
    if (s <= 0.0f) return false;
    point = ray.origin + ray.direction * s;
    return true;
}

} // namespace

bool Viewport::BeginGizmoDrag(int x, int y) {
    u32 section = 0;
    int placement = -1;
    Mat4 transform;
    if (!GizmoTarget(section, placement, transform)) return false;
    const Vec3 origin{ transform.m[3][0], transform.m[3][1], transform.m[3][2] };
    GizmoView frameView = CurrentGizmoView();
    SetGizmoFrame(frameView, transform);
    const int handle = GizmoHit(gizmoMode_, origin, frameView, (float)x, (float)y);
    if (handle == kGizmoNone) return false;
    // A point only turns about the vertical and has no size.
    if (placement == kGizmoPoint &&
        (gizmoMode_ == GizmoMode::Scale || (gizmoMode_ == GizmoMode::Rotate && handle != 2)))
        return false;

    if (placement == kGizmoNative) {
        // Grabbed: it becomes a placement now, which is what gets dragged.
        detached_.clear();
        if (!DetachNatives(true) || !SelectedPlacement(section, placement)) return false;
        transform = world_->Loaded()[section]->placements[(size_t)placement].instance.transform;
    }

    const Ray ray = RayAt(x, y);
    gizmoAxisStart_ = 0.0f;
    if (gizmoMode_ == GizmoMode::Move && handle != kGizmoFree) {
        if (handle == kGizmoCentre ? !OnGround(ray, origin.z, gizmoPlaneStart_)
                                   : !ClosestOnAxis(origin, GizmoAxis(handle), ray, gizmoAxisStart_))
            return false;
    }
    if (placement == kGizmoGroup) {
        // Underground 2: the map's own among them become placements first, as
        // G made them; NFS World moves them where they stand (DetachNatives).
        detached_.clear();
        DetachNatives(true);
        gizmoGroup_.clear();
        for (const auto& [s, h] : SelectedMovables()) {
            Mat4 start;
            if (MovableTransform(s, h, start)) gizmoGroup_.push_back({ s, h, start });
        }
        if (gizmoGroup_.size() < 2) {
            gizmoGroup_.clear();
            CancelDetach();
            return false;
        }
        LOG_INFO("gizmo: %zu objects, pivot %s", gizmoGroup_.size(),
                 pivotMode_ == PivotMode::Group ? "group centre" : "each object");
    }
    gizmoActive_ = handle;
    gizmoSection_ = section;
    gizmoPlacement_ = placement;
    gizmoStart_ = transform;
    gizmoNow_ = transform;
    gizmoMouseStart_ = { (float)x, (float)y };
    gizmoMouseLast_ = gizmoPointer_ = gizmoMouseStart_;
    {
        // In the log like a pick is: what was grabbed, and where the gizmo
        // stands on screen, which is what a scripted drag has to aim at.
        Vec2 centre{};
        GizmoProject(CurrentGizmoView(), origin, centre);
        LOG_INFO("gizmo: handle %d grabbed at (%d, %d); origin (%.1f, %.1f, %.1f) on screen at (%.0f, %.0f)",
                 handle, x, y, origin.x, origin.y, origin.z, centre.x, centre.y);
    }
    ::SetCapture(window_);
    return true;
}

void Viewport::UpdateGizmoDrag(int x, int y, bool fine) {
    if (gizmoActive_ == kGizmoNone || !world_) return;
    const Vec3 origin{ gizmoStart_.m[3][0], gizmoStart_.m[3][1], gizmoStart_.m[3][2] };
    Mat4 transform = gizmoStart_;

    // Shift is the fine adjustment, as in Blender: the object follows a
    // pointer of its own, which covers a tenth of the mouse's way while the
    // key is down. Pressing or letting go of it in mid-drag makes no jump,
    // since only the way from here on is scaled.
    // Ctrl scales all three axes alike (Shift stays the fine adjustment).
    const bool uniform = gizmoMode_ == GizmoMode::Scale && (::GetKeyState(VK_CONTROL) & 0x8000);
    const float pace = fine ? 0.1f : 1.0f;
    gizmoPointer_.x += ((float)x - gizmoMouseLast_.x) * pace;
    gizmoPointer_.y += ((float)y - gizmoMouseLast_.y) * pace;
    gizmoMouseLast_ = { (float)x, (float)y };
    const float pointerX = gizmoPointer_.x, pointerY = gizmoPointer_.y;
    // What the drag does, for several objects to follow (kGizmoGroup).
    Mat4 change = Mat4::Identity();
    float scaleRatio = 1.0f;
    int scaleAxis = -1;

    if (gizmoMode_ == GizmoMode::Move) {
        const Ray ray = RayThrough(pointerX, pointerY);
        Vec3 position = origin;
        if (gizmoActive_ == kGizmoFree) {
            // The object's origin follows what is under the pointer (itself
            // left out), held softly by the nearest vertex, then edge, of the
            // triangle hit; over nothing it slides at its own height.
            if (gizmoPlacement_ >= 0 || IsNativeHandle(gizmoPlacement_))
                renderer_.SetPickExclusion(gizmoSection_, gizmoPlacement_);
            // Several objects slide at their height: the pick would land on them.
            PickResult hit;
            const bool found = gizmoPlacement_ != kGizmoGroup && renderer_.Pick(ray, hit);
            renderer_.SetPickExclusion(0, -1);
            if (found) {
                position = ray.origin + ray.direction * hit.distance;
                const GizmoView view = CurrentGizmoView();
                const Vec2 mouse{ pointerX, pointerY };
                Vec2 p[3];
                bool all = true;
                for (int k = 0; k < 3; ++k) all = all && GizmoProject(view, hit.triangle[k], p[k]);
                if (all) {
                    const auto distance = [](const Vec2& a, const Vec2& b) { return std::hypot(a.x - b.x, a.y - b.y); };
                    int vertex = -1;
                    float best = 14.0f;
                    for (int k = 0; k < 3; ++k)
                        if (distance(mouse, p[k]) < best) { best = distance(mouse, p[k]); vertex = k; }
                    if (vertex >= 0) {
                        position = hit.triangle[vertex];
                    } else {
                        best = 8.0f;
                        for (int k = 0; k < 3; ++k) {
                            const Vec2 a = p[k], b = p[(k + 1) % 3];
                            const Vec2 ab{ b.x - a.x, b.y - a.y };
                            const float length2 = ab.x * ab.x + ab.y * ab.y;
                            if (length2 < 1e-6f) continue;
                            const float t = std::clamp(((mouse.x - a.x) * ab.x + (mouse.y - a.y) * ab.y) / length2, 0.0f, 1.0f);
                            const Vec2 on{ a.x + ab.x * t, a.y + ab.y * t };
                            if (distance(mouse, on) < best) {
                                best = distance(mouse, on);
                                position = hit.triangle[k] + (hit.triangle[(k + 1) % 3] - hit.triangle[k]) * t;
                            }
                        }
                    }
                }
            } else if (!OnGround(ray, origin.z, position)) {
                return;
            }
        } else if (gizmoActive_ == kGizmoCentre) {
            // The square moves on both ground axes at once and keeps the
            // height, as Blender's plane handle does: the object follows the
            // pointer and nothing else. Dropping it onto whatever lay under
            // the pointer made it jump -- onto bridges, roofs and trees
            // overhead, and onto itself. Ctrl still stands it on the ground
            // below, looked for from just above the object.
            Vec3 point;
            if (!OnGround(ray, origin.z, point)) return;
            position = origin + (point - gizmoPlaneStart_);
            position.z = origin.z;
            float ground = 0.0f;
            // A road node belongs on the ground and follows it. An object
            // keeps its height unless Ctrl asks for the ground under it.
            const bool node = gizmoPlacement_ == kGizmoPoint;
            const bool snap = node || (gizmoPlacement_ != kGizmoTool && (::GetKeyState(VK_CONTROL) & 0x8000));
            if (snap && GroundBelow({ position.x, position.y, position.z + (node ? 200.0f : -45.0f) },
                                    gizmoSection_, gizmoPlacement_, ground))
                position.z = ground;
        } else {
            float t = 0.0f;
            if (!ClosestOnAxis(origin, GizmoAxis(gizmoActive_), ray, t)) return;
            position = origin + GizmoAxis(gizmoActive_) * (t - gizmoAxisStart_);
        }
        transform.m[3][0] = position.x;
        transform.m[3][1] = position.y;
        transform.m[3][2] = position.z;
    } else {
        const GizmoView view = CurrentGizmoView();
        Vec2 centre;
        if (!GizmoProject(view, origin, centre)) return;
        const float x0 = gizmoMouseStart_.x - centre.x, y0 = gizmoMouseStart_.y - centre.y;
        const float x1 = pointerX - centre.x, y1 = pointerY - centre.y;

        if (gizmoMode_ == GizmoMode::Rotate) {
            // The turn of the pointer about the object's centre on screen.
            // Screen y runs down, so an anticlockwise turn seen along an axis
            // that points at the eye is a falling angle here.
            const Vec3 axis = GizmoAxis(gizmoActive_);
            float angle = std::atan2(y1, x1) - std::atan2(y0, x0);
            if (Dot(axis, camera_.Position() - origin) > 0.0f) angle = -angle;
            // Ctrl turns in steps of fifteen degrees.
            if (::GetKeyState(VK_CONTROL) & 0x8000) angle = std::round(angle / Radians(15.0f)) * Radians(15.0f);
            change = AxisRotation(axis, angle);
        } else {
            // Scale by how much nearer to or further from the centre the
            // pointer is than where the grab began. An axis handle measures
            // along that axis on screen and scales the object's own axis;
            // the middle box, or Shift, scales all three alike.
            float from = std::max(4.0f, std::sqrt(x0 * x0 + y0 * y0));
            float to = std::max(1.0f, std::sqrt(x1 * x1 + y1 * y1));
            int axis = -1;
            if (gizmoActive_ >= 0 && gizmoActive_ < 3) {
                GizmoView frameView = view;
                SetGizmoFrame(frameView, gizmoStart_);
                Vec2 end;
                if (GizmoProject(frameView, origin + frameView.axes[gizmoActive_] * GizmoSize(origin, frameView), end)) {
                    Vec2 d{ end.x - centre.x, end.y - centre.y };
                    const float length = std::hypot(d.x, d.y);
                    if (length > 1.0f) {
                        d = { d.x / length, d.y / length };
                        from = std::max(4.0f, x0 * d.x + y0 * d.y);
                        to = std::max(1.0f, x1 * d.x + y1 * d.y);
                    }
                }
                if (!uniform) axis = gizmoActive_;
            }
            scaleRatio = to / from;
            scaleAxis = axis;
            float factors[3];
            for (int row = 0; row < 3; ++row) {
                const float startScale = Length(Vec3{ gizmoStart_.m[row][0], gizmoStart_.m[row][1], gizmoStart_.m[row][2] });
                factors[row] = (axis < 0 || axis == row)
                                   ? std::clamp(startScale * to / from, 0.05f, 3.9f) / std::max(1e-4f, startScale)
                                   : 1.0f;
            }
            // Rows are the object's own axes: each takes its own factor.
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 3; ++column)
                    transform.m[row][column] = gizmoStart_.m[row][column] * factors[row];
        }
        if (gizmoMode_ == GizmoMode::Rotate)
        for (int row = 0; row < 3; ++row) {
            const Vec3 r{ gizmoStart_.m[row][0], gizmoStart_.m[row][1], gizmoStart_.m[row][2] };
            for (int column = 0; column < 3; ++column)
                transform.m[row][column] = r.x * change.m[0][column] + r.y * change.m[1][column] +
                                           r.z * change.m[2][column];
        }
    }
    if (gizmoPlacement_ == kGizmoGroup) {
        // Every object takes the same move, turn or scale. About the group's
        // centre their positions swing round it or spread from it; about each
        // one's own origin they stay where they are.
        const bool group = pivotMode_ == PivotMode::Group;
        const Vec3 shift{ transform.m[3][0] - origin.x, transform.m[3][1] - origin.y, transform.m[3][2] - origin.z };
        for (const Moving& one : gizmoGroup_) {
            const Mat4& start = one.start;
            Mat4 t = start;
            Vec3 offset{ start.m[3][0] - origin.x, start.m[3][1] - origin.y, start.m[3][2] - origin.z };
            if (gizmoMode_ == GizmoMode::Move) {
                offset += shift;
            } else if (gizmoMode_ == GizmoMode::Rotate) {
                for (int row = 0; row < 3; ++row)
                    for (int column = 0; column < 3; ++column)
                        t.m[row][column] = start.m[row][0] * change.m[0][column] + start.m[row][1] * change.m[1][column] +
                                           start.m[row][2] * change.m[2][column];
                if (group)
                    offset = { offset.x * change.m[0][0] + offset.y * change.m[1][0] + offset.z * change.m[2][0],
                               offset.x * change.m[0][1] + offset.y * change.m[1][1] + offset.z * change.m[2][1],
                               offset.x * change.m[0][2] + offset.y * change.m[1][2] + offset.z * change.m[2][2] };
            } else {
                // An axis handle scales each object's own axis of that number
                // about its own origin; about the centre, the object's axis
                // nearest the world's one, and the distances along the world's.
                int own = scaleAxis;
                if (group && scaleAxis >= 0) {
                    float best = -1.0f;
                    for (int row = 0; row < 3; ++row) {
                        const Vec3 r{ start.m[row][0], start.m[row][1], start.m[row][2] };
                        const float along = std::fabs(r.x * (scaleAxis == 0) + r.y * (scaleAxis == 1) + r.z * (scaleAxis == 2)) /
                                            std::max(1e-6f, Length(r));
                        if (along > best) { best = along; own = row; }
                    }
                }
                for (int row = 0; row < 3; ++row) {
                    if (own >= 0 && row != own) continue;
                    const float startScale = Length(Vec3{ start.m[row][0], start.m[row][1], start.m[row][2] });
                    const float factor = std::clamp(startScale * scaleRatio, 0.05f, 3.9f) / std::max(1e-4f, startScale);
                    for (int column = 0; column < 3; ++column) t.m[row][column] = start.m[row][column] * factor;
                }
                if (group) {
                    if (scaleAxis < 0 || scaleAxis == 0) offset.x *= scaleRatio;
                    if (scaleAxis < 0 || scaleAxis == 1) offset.y *= scaleRatio;
                    if (scaleAxis < 0 || scaleAxis == 2) offset.z *= scaleRatio;
                }
            }
            t.m[3][0] = origin.x + offset.x;
            t.m[3][1] = origin.y + offset.y;
            t.m[3][2] = origin.z + offset.z;
            SetPlacementTransform(one.section, one.placement, t);
        }
        gizmoNow_ = transform;
        return;
    }
    if (gizmoPlacement_ == kGizmoPoint) {
        if (pointSet_) pointSet_({ transform.m[3][0], transform.m[3][1], transform.m[3][2] },
                                 PointHeading(transform), false);
        gizmoNow_ = transform;
        return;
    }
    if (gizmoPlacement_ == kGizmoTool) {
        if (gizmoSection_ < tools_.size()) tools_[gizmoSection_]->GizmoChanged(transform, false, true);
        gizmoNow_ = transform;
        return;
    }
    SetPlacementTransform(gizmoSection_, gizmoPlacement_, transform);
}

float Viewport::PointHeading(const Mat4& transform) {
    const float degrees = Degrees(std::atan2(transform.m[0][1], transform.m[0][0]));
    return std::fmod(degrees + 360.0f, 360.0f);
}

void Viewport::EndGizmoDrag(bool keep) {
    if (gizmoActive_ == kGizmoNone) return;
    const int handle = gizmoActive_;
    gizmoActive_ = kGizmoNone;          // first: releasing the capture comes back here
    if (::GetCapture() == window_) ::ReleaseCapture();
    if (gizmoPlacement_ == kGizmoTool) {
        if (gizmoSection_ < tools_.size())
            tools_[gizmoSection_]->GizmoChanged(keep ? gizmoNow_ : gizmoStart_, true, keep);
        return;
    }
    if (gizmoPlacement_ == kGizmoPoint) {
        const Mat4& at = keep ? gizmoNow_ : gizmoStart_;
        if (pointSet_) pointSet_({ at.m[3][0], at.m[3][1], at.m[3][2] }, PointHeading(at), keep);
        return;
    }
    if (gizmoPlacement_ == kGizmoGroup) {
        // All of them back, or kept -- and, moved onto another section's
        // ground, handed to it, as G did.
        std::vector<std::pair<u32, int>> moved;
        for (const Moving& one : gizmoGroup_) {
            if (!keep) SetPlacementTransform(one.section, one.placement, one.start);
            moved.push_back({ one.section, one.placement });
        }
        gizmoGroup_.clear();
        if (!keep) {
            CancelDetach();
            return;
        }
        detached_.clear();
        RehomePlacements(moved);
        return;
    }
    if (!keep) {
        SetPlacementTransform(gizmoSection_, gizmoPlacement_, gizmoStart_);
        CancelDetach();
        return;
    }
    detached_.clear();
    // Moved onto another section's ground: it changes hands there.
    if (gizmoMode_ == GizmoMode::Move) RehomePlacement(gizmoSection_, gizmoPlacement_);
    (void)handle;
}

bool Viewport::TestGizmoDrag(int end) {
    u32 section = 0;
    int placement = -1;
    Mat4 transform;
    if (!GizmoTarget(section, placement, transform)) {
        LOG_WARN("gizmo test: drag: no gizmo on the selection");
        return false;
    }
    const Vec3 origin{ transform.m[3][0], transform.m[3][1], transform.m[3][2] };
    GizmoView view = CurrentGizmoView();
    SetGizmoFrame(view, transform);
    const float size = GizmoSize(origin, view);
    const Vec3 axis = GizmoHandleAxis(gizmoMode_, view, 0);
    const float ring = size * 0.85f;
    // The grab and the way the pointer goes, in the world: along the X arrow,
    // a quarter of the way round the Z ring, or the X box twice as far out.
    const auto along = [&](float t) {
        if (gizmoMode_ == GizmoMode::Move) return origin + axis * (size * 0.7f + 5.0f * t);
        if (gizmoMode_ == GizmoMode::Rotate) {
            // From 45 degrees: seen from above, the Y ring lies along the X axis.
            const float a = Radians(45.0f + 90.0f * t);
            return origin + Vec3{ std::cos(a) * ring, std::sin(a) * ring, 0.0f };
        }
        return origin + axis * (size * 0.9f);
    };
    Vec2 centre, start;
    if (!GizmoProject(view, origin, centre) || !GizmoProject(view, along(0.0f), start)) {
        LOG_WARN("gizmo test: drag: the gizmo is not in view");
        return false;
    }
    const auto pixel = [&](float t, POINT& p) {
        Vec2 at = start;
        if (gizmoMode_ == GizmoMode::Scale) at = { centre.x + (start.x - centre.x) * (1.0f + t), centre.y + (start.y - centre.y) * (1.0f + t) };
        else if (!GizmoProject(view, along(t), at)) return false;
        p = { (LONG)std::lround(at.x), (LONG)std::lround(at.y) };
        return true;
    };
    POINT from{};
    pixel(0.0f, from);
    const int wanted = gizmoMode_ == GizmoMode::Rotate ? 2 : 0;
    const int hit = GizmoHit(gizmoMode_, origin, view, (float)from.x, (float)from.y);
    if (hit != wanted) {
        LOG_WARN("gizmo test: drag: (%d, %d) is on handle %d, not %d", (int)from.x, (int)from.y, hit, wanted);
        return false;
    }

    // Ctrl held for the drag: whole 15 degree steps, and all three axes alike.
    BYTE keys[256] = {}, held[256] = {};
    ::GetKeyboardState(keys);
    std::memcpy(held, keys, sizeof(held));
    const bool ctrl = gizmoMode_ != GizmoMode::Move;
    if (ctrl) held[VK_CONTROL] |= 0x80;
    ::SetKeyboardState(held);
    const WPARAM buttons = MK_LBUTTON | (ctrl ? MK_CONTROL : 0);
    ::SendMessageW(window_, WM_MOUSEMOVE, ctrl ? MK_CONTROL : 0, MAKELPARAM(from.x, from.y));
    // A frame with the pointer resting there, as before a real click: the panels learn it is not over them.
    Tick(0.0f);
    const bool overPanel = ui_.WantsMouse();
    ::SendMessageW(window_, WM_LBUTTONDOWN, buttons, MAKELPARAM(from.x, from.y));
    const bool grabbed = GizmoDragging();
    POINT to = from;
    for (int step = 1; grabbed && step <= 8; ++step)
        if (pixel((float)step / 8.0f, to)) ::SendMessageW(window_, WM_MOUSEMOVE, buttons, MAKELPARAM(to.x, to.y));
    if (grabbed) {
        if (end == 1) ::SendMessageW(window_, WM_KEYDOWN, VK_ESCAPE, 0);
        else if (end == 2) ::SendMessageW(window_, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(to.x, to.y));
        else ::SendMessageW(window_, WM_LBUTTONUP, ctrl ? MK_CONTROL : 0, MAKELPARAM(to.x, to.y));
        if (end == 2) ::SendMessageW(window_, WM_RBUTTONUP, 0, MAKELPARAM(to.x, to.y));
    }
    ::SetKeyboardState(keys);
    LOG_INFO("gizmo test: drag %s handle %d from (%d, %d) to (%d, %d), %s; %s",
             gizmoMode_ == GizmoMode::Move ? "move" : gizmoMode_ == GizmoMode::Rotate ? "rotate" : "scale", hit,
             (int)from.x, (int)from.y, (int)to.x, (int)to.y,
             end == 1 ? "Esc" : end == 2 ? "right button" : "let go",
             grabbed ? "grabbed" : overPanel ? "NOT grabbed (a panel has the pointer)" : "NOT grabbed");
    return grabbed;
}
