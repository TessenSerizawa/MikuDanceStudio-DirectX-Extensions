// While a model or project is being loaded, message boxes and file dialogs still
// deliver messages to the main window.  Painting or editing the half-built scene
// then reads tables that do not exist yet.
#pragma once

#include <Windows.h>

namespace mikudancestudio {

class LoadGuard {
public:
    explicit LoadGuard(HWND main) : main_(main) { ++Depth(); }
    ~LoadGuard() {
        if (--Depth() == 0 && main_ != nullptr)
            InvalidateRect(main_, nullptr, FALSE); // what was not painted meanwhile
    }
    LoadGuard(const LoadGuard&) = delete;
    LoadGuard& operator=(const LoadGuard&) = delete;

    static bool Active() { return Depth() != 0; }
    // Handles the messages that have to wait.
    static bool Swallow(HWND window, UINT message, LPARAM lParam) {
        if (!Active())
            return false;
        switch (message) {
        case WM_PAINT:
            ValidateRect(window, nullptr);
            return true;
        case WM_SIZE: // the loaders lay the window out at the end
        case WM_TIMER:
        case WM_DROPFILES:
        case WM_CLOSE:
            return true;
        case WM_COMMAND:
            return lParam == 0; // menus and shortcuts, not the notifications the loaders cause
        default:
            return (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
                   (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST);
        }
    }

private:
    static int& Depth() {
        static int depth = 0;
        return depth;
    }
    HWND main_;
};

} // namespace mikudancestudio
