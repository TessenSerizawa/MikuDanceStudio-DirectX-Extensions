// See timeline_view.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/timeline_view.hpp"

namespace mikudancestudio {
namespace {

bool g_resizing = false;
int g_grab = 0; // from the pointer to the border
bool g_haveMove = false;
LPARAM g_move = 0;

constexpr int kBorder = 6 + 91; // the panel starts at x = 6

int X(LPARAM lParam) { return static_cast<short>(LOWORD(lParam)); }

bool OverBorder(MMDApp* app, HWND main, POINT at) {
    RECT client;
    GetClientRect(main, &client);
    const int border = kBorder + TimelineNameExtra(app);
    return at.x >= border - 3 && at.x <= border + 1 && at.y > 0xA0 && at.y < client.bottom - 0xF8 &&
           app->PlaybackActive() == 0;
}

void DeliverMove() {
    if (!g_haveMove)
        return;
    g_haveMove = false;
    HandleMouseMove(static_cast<std::uint32_t>(g_move), HIWORD(g_move));
}

void Resize(MMDApp* app, int extra) {
    const int before = TimelineNameExtra(app);
    g_timelineNameExtra = std::max(0, extra);
    if (TimelineNameExtra(app) == before)
        return;
    RebuildTimelineTrackPanel(app); // paints the keys as well
    if (app->WaveEnabled() != 0)
        TimelineDrawTicks(app->TimelineStartFrame(), app->SidebarWidth());
    RECT area{0, 95, app->SidebarWidth(), 0};
    RECT client;
    GetClientRect(static_cast<HWND>(app->Hwnd()), &client);
    area.bottom = client.bottom - 0xF8;
    InvalidateRect(static_cast<HWND>(app->Hwnd()), &area, FALSE);
}

} // namespace

bool TimelineViewMessage(MMDApp* app, HWND main, UINT message, WPARAM, LPARAM lParam) {
    switch (message) {
    case WM_SETCURSOR: {
        POINT at;
        if (LOWORD(lParam) != HTCLIENT || !GetCursorPos(&at) || !ScreenToClient(main, &at) ||
            !OverBorder(app, main, at))
            return false;
        SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32644))); // IDC_SIZEWE
        return true;
    }
    case WM_MOUSEMOVE:
        if (g_resizing) {
            Resize(app, X(lParam) + g_grab - kBorder);
            return true;
        }
        // Selecting or moving keys paints the whole timeline on every move.
        if (app->SelectionBoxDragging() != 0 || app->TimelineSelectionChanged() != 0) {
            g_haveMove = true;
            g_move = lParam;
            return true;
        }
        return false;
    case WM_LBUTTONDOWN: {
        DeliverMove();
        const POINT at{X(lParam), static_cast<short>(HIWORD(lParam))};
        if (!OverBorder(app, main, at))
            return false;
        g_resizing = true;
        g_grab = kBorder + TimelineNameExtra(app) - at.x;
        SetCapture(main);
        return true;
    }
    case WM_LBUTTONUP:
        DeliverMove();
        if (!g_resizing)
            return false;
        g_resizing = false;
        ReleaseCapture();
        return true;
    case WM_CAPTURECHANGED:
        g_resizing = false;
        return false;
    default:
        return false;
    }
}

void TimelineViewTick(MMDApp*) { DeliverMove(); }

} // namespace mikudancestudio
