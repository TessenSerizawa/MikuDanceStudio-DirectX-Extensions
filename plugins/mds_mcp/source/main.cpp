// MikuDanceStudio MCP plug-in: lets server.py (an MCP server on the same PC)
// look at and operate the application.  Off until the user turns it on.
//
// Transport: the named pipe \\.\pipe\MikuDanceStudio-MCP-<process id>, for the
// same Windows user on the same PC only.  A message is a 32-bit length and
// UTF-8 text; a request is a command and its arguments separated by U+001F, a
// reply is one JSON object.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <sddl.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

#include "mds_plugin.h"

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 2
#endif

namespace {

constexpr int32_t kCommandEnable = 1;
constexpr DWORD kMaxRequest = 1024 * 1024;

const MdsHost* g_host = nullptr;
HWND g_main = nullptr;
HANDLE g_thread = nullptr, g_stop = nullptr;
std::atomic<unsigned> g_frames{0};
std::atomic<float> g_fps{0.0f};

// ---- text -------------------------------------------------------------------

std::string Utf8(const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring Wide(const std::string& text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], n);
    return out;
}

std::string Quote(const std::wstring& text) {
    std::string out = "\"";
    for (const char c : Utf8(text)) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + '"';
}

std::string Number(double value) {
    if (!std::isfinite(value))
        return "null";
    char text[40];
    std::snprintf(text, sizeof(text), "%.7g", value);
    return text;
}

std::string Numbers(const float* values, int count) {
    std::string out = "[";
    for (int i = 0; i < count; ++i)
        out += (i ? "," : "") + Number(values[i]);
    return out + "]";
}

std::string Error(const std::wstring& text) { return "{\"error\":" + Quote(text) + "}"; }

std::string Result(int32_t code) {
    switch (code) {
    case MDS_E_ARGUMENT: return Error(L"invalid argument");
    case MDS_E_NOT_FOUND: return Error(L"not found (file, model, accessory, bone, morph or material)");
    case MDS_E_BUSY: return Error(L"busy: playing, recording, saving a picture, or effects are off");
    case MDS_E_UNSAVED: return Error(L"the project has unsaved changes; pass discard_changes to lose them");
    default: break;
    }
    return code < 0 ? Error(L"failed (" + std::to_wstring(code) + L")") : "{\"ok\":true}";
}

using Arguments = std::vector<std::wstring>;
const std::wstring& Argument(const Arguments& a, size_t i) {
    static const std::wstring none;
    return i < a.size() ? a[i] : none;
}
int Integer(const Arguments& a, size_t i, int missing = 0) {
    const std::wstring& text = Argument(a, i);
    return text.empty() ? missing : static_cast<int>(std::wcstol(text.c_str(), nullptr, 10));
}
float Float(const Arguments& a, size_t i) { return static_cast<float>(std::wcstod(Argument(a, i).c_str(), nullptr)); }

// ---- windows (any thread) -------------------------------------------------------

std::wstring WindowText(HWND window) {
    // The main thread may be busy: do not wait for it for long.
    DWORD_PTR length = 0;
    if (!SendMessageTimeoutW(window, WM_GETTEXTLENGTH, 0, 0, SMTO_ABORTIFHUNG, 500, &length) || length > 0x10000)
        return {};
    std::vector<wchar_t> text(length + 1, L'\0');
    SendMessageTimeoutW(window, WM_GETTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()), SMTO_ABORTIFHUNG, 500,
                        &length);
    text.back() = L'\0';
    return text.data();
}

std::wstring ClassOf(HWND window) {
    wchar_t name[64] = {};
    GetClassNameW(window, name, 64);
    return name;
}

bool Own(HWND window) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return IsWindow(window) && process == GetCurrentProcessId();
}

struct Controls {
    std::string json;
    HWND parent;
};

BOOL CALLBACK AddControl(HWND child, LPARAM data) {
    auto& out = *reinterpret_cast<Controls*>(data);
    if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE))
        return TRUE;
    const std::wstring name = ClassOf(child), text = WindowText(child);
    const int id = GetDlgCtrlID(child);
    if (text.empty() && (id == 0 || id == -1 || id == 0xFFFF))
        return TRUE;
    std::string item = "{\"id\":" + std::to_string(id) + ",\"class\":" + Quote(name) + ",\"text\":" + Quote(text);
    if (!IsWindowEnabled(child))
        item += ",\"enabled\":false";
    if (_wcsicmp(name.c_str(), L"Button") == 0) {
        DWORD_PTR state = 0;
        SendMessageTimeoutW(child, BM_GETCHECK, 0, 0, SMTO_ABORTIFHUNG, 500, &state);
        if (state != 0)
            item += ",\"checked\":true";
    }
    out.json += (out.json.empty() ? "" : ",") + item + "}";
    return TRUE;
}

std::string Describe(HWND window) {
    Controls controls{{}, window};
    EnumChildWindows(window, AddControl, reinterpret_cast<LPARAM>(&controls));
    return "{\"window\":" + std::to_string(reinterpret_cast<UINT_PTR>(window)) + ",\"title\":" + Quote(WindowText(window)) +
           ",\"controls\":[" + controls.json + "]}";
}

BOOL CALLBACK AddDialog(HWND window, LPARAM data) {
    if (Own(window) && IsWindowVisible(window) && ClassOf(window) == L"#32770")
        reinterpret_cast<std::vector<HWND>*>(data)->push_back(window);
    return TRUE;
}

std::vector<HWND> Dialogs() {
    std::vector<HWND> found;
    EnumWindows(AddDialog, reinterpret_cast<LPARAM>(&found));
    return found;
}

std::string DialogList() {
    std::string out;
    for (HWND window : Dialogs())
        out += (out.empty() ? "" : ",") + Describe(window);
    return "[" + out + "]";
}

HWND Target(const Arguments& a) { // argument 1: a window, empty for the main one
    const std::wstring& text = Argument(a, 1);
    return text.empty() ? g_main : reinterpret_cast<HWND>(static_cast<UINT_PTR>(_wcstoui64(text.c_str(), nullptr, 10)));
}

std::string Press(const Arguments& a) {
    HWND window = Target(a);
    HWND control = Own(window) ? GetDlgItem(window, Integer(a, 2)) : nullptr;
    if (control == nullptr)
        return Error(L"no such window or control");
    if (!IsWindowEnabled(control))
        return Error(L"the control is disabled");
    const LONG type = GetWindowLongW(control, GWL_STYLE) & BS_TYPEMASK;
    if (_wcsicmp(ClassOf(control).c_str(), L"Button") == 0 && type != BS_PUSHBUTTON && type != BS_DEFPUSHBUTTON)
        PostMessageW(control, BM_CLICK, 0, 0);
    else // works in windows that are not active, too
        PostMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), BN_CLICKED), reinterpret_cast<LPARAM>(control));
    return "{\"ok\":true}";
}

std::string SetText(const Arguments& a) {
    HWND window = Target(a);
    HWND control = Own(window) ? GetDlgItem(window, Integer(a, 2)) : nullptr;
    DWORD_PTR result = 0;
    if (control == nullptr)
        return Error(L"no such window or control");
    if (!SendMessageTimeoutW(control, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(Argument(a, 3).c_str()), SMTO_ABORTIFHUNG,
                             2000, &result))
        return Error(L"the window does not answer");
    return "{\"ok\":true}";
}

void AddMenu(HMENU menu, const std::wstring& path, std::string* out) {
    for (int i = 0, n = GetMenuItemCount(menu); i < n; ++i) {
        wchar_t text[256] = {};
        MENUITEMINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_ID | MIIM_STATE | MIIM_SUBMENU | MIIM_STRING | MIIM_FTYPE;
        info.dwTypeData = text;
        info.cch = 256;
        if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info) || (info.fType & MFT_SEPARATOR) != 0)
            continue;
        const std::wstring name = path + (path.empty() ? L"" : L" > ") + text;
        if (info.hSubMenu != nullptr) {
            AddMenu(info.hSubMenu, name, out);
            continue;
        }
        *out += (out->empty() ? "" : ",") + ("{\"id\":" + std::to_string(info.wID)) + ",\"path\":" + Quote(name) +
                ((info.fState & MFS_CHECKED) != 0 ? ",\"checked\":true" : "") +
                ((info.fState & MFS_DISABLED) != 0 ? ",\"enabled\":false}" : "}");
    }
}

// ---- pictures (pipe thread, COM initialised) ----------------------------------------

template <typename T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (p != nullptr)
            p->Release();
    }
    T* operator->() const { return p; }
};

HRESULT Factory(Com<IWICImagingFactory>& factory) {
    return CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                            reinterpret_cast<void**>(&factory.p));
}

// Writes `source` as an opaque PNG, at most `limit` pixels wide and high.
HRESULT WritePng(IWICImagingFactory* factory, IWICBitmapSource* source, const std::wstring& path, UINT limit, UINT* width,
                 UINT* height) {
    HRESULT hr = source->GetSize(width, height);
    if (FAILED(hr) || *width == 0 || *height == 0)
        return FAILED(hr) ? hr : E_FAIL;
    const UINT longest = (std::max)(*width, *height);
    if (limit != 0 && longest > limit) {
        *width = (std::max)(1u, static_cast<UINT>(static_cast<unsigned long long>(*width) * limit / longest));
        *height = (std::max)(1u, static_cast<UINT>(static_cast<unsigned long long>(*height) * limit / longest));
    }
    Com<IWICFormatConverter> converted;
    Com<IWICBitmapScaler> scaled;
    Com<IWICStream> stream;
    Com<IWICBitmapEncoder> encoder;
    Com<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr = factory->CreateFormatConverter(&converted.p)))
        hr = converted->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = factory->CreateBitmapScaler(&scaled.p)))
        hr = scaled->Initialize(converted.p, *width, *height, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = factory->CreateStream(&stream.p)))
        hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder.p)))
        hr = encoder->Initialize(stream.p, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = encoder->CreateNewFrame(&frame.p, nullptr)))
        hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = frame->SetSize(*width, *height)) && SUCCEEDED(hr = frame->SetPixelFormat(&format)))
        hr = frame->WriteSource(scaled.p, nullptr);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = frame->Commit()))
        hr = encoder->Commit();
    return hr;
}

std::string PictureReply(HRESULT hr, UINT width, UINT height) {
    if (FAILED(hr)) {
        wchar_t text[64];
        std::swprintf(text, 64, L"could not write the picture (0x%08lX)", static_cast<unsigned long>(hr));
        return Error(text);
    }
    return "{\"ok\":true,\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + "}";
}

std::string ScalePicture(const Arguments& a) { // from, to, limit
    Com<IWICImagingFactory> factory;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    UINT width = 0, height = 0;
    HRESULT hr = Factory(factory);
    if (SUCCEEDED(hr))
        hr = factory->CreateDecoderFromFilename(Argument(a, 1).c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder.p);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = decoder->GetFrame(0, &frame.p)))
        hr = WritePng(factory.p, frame.p, Argument(a, 2), static_cast<UINT>(Integer(a, 3)), &width, &height);
    return PictureReply(hr, width, height);
}

HRESULT LoadPicture(IWICImagingFactory* factory, const std::wstring& path, std::vector<uint8_t>& bgra, UINT* width,
                    UINT* height) {
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> converted;
    HRESULT hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                    &decoder.p);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = decoder->GetFrame(0, &frame.p)) &&
        SUCCEEDED(hr = factory->CreateFormatConverter(&converted.p)) &&
        SUCCEEDED(hr = converted->Initialize(frame.p, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                             0.0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(hr = converted->GetSize(width, height))) {
        bgra.resize(static_cast<size_t>(*width) * *height * 4);
        hr = converted->CopyPixels(nullptr, *width * 4, static_cast<UINT>(bgra.size()), bgra.data());
    }
    return hr;
}

HRESULT WritePixels(std::vector<uint8_t>& bgra, UINT w, UINT h, const std::wstring& path, UINT limit, UINT* width,
                    UINT* height) {
    Com<IWICImagingFactory> factory;
    Com<IWICBitmap> bitmap;
    HRESULT hr = Factory(factory);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGR, w * 4,
                                                                        static_cast<UINT>(bgra.size()), bgra.data(),
                                                                        &bitmap.p)))
        hr = WritePng(factory.p, bitmap.p, path, limit, width, height);
    return hr;
}

std::string ComparePictures(const Arguments& a) { // one, other, picture of the difference, limit, threshold
    std::vector<uint8_t> one, other;
    UINT w = 0, h = 0, w2 = 0, h2 = 0, width = 0, height = 0;
    {
        Com<IWICImagingFactory> factory;
        HRESULT hr = Factory(factory);
        if (SUCCEEDED(hr))
            hr = LoadPicture(factory.p, Argument(a, 1), one, &w, &h);
        if (SUCCEEDED(hr))
            hr = LoadPicture(factory.p, Argument(a, 2), other, &w2, &h2);
        if (FAILED(hr))
            return Error(L"a picture cannot be read");
    }
    if (w != w2 || h != h2)
        return Error(L"the pictures have different sizes: " + std::to_wstring(w) + L"x" + std::to_wstring(h) + L" and " +
                     std::to_wstring(w2) + L"x" + std::to_wstring(h2));
    const int threshold = Integer(a, 5);
    unsigned long long different = 0, sum = 0;
    int most = 0, most_x = 0, most_y = 0;
    UINT left = w, top = h, right = 0, bottom = 0;
    for (size_t i = 0; i < one.size(); i += 4) {
        int largest = 0;
        for (size_t c = 0; c < 3; ++c) {
            const int d = std::abs(one[i + c] - other[i + c]);
            one[i + c] = static_cast<uint8_t>(d);
            sum += static_cast<unsigned>(d);
            largest = (std::max)(largest, d);
        }
        if (largest <= threshold)
            continue;
        const UINT x = static_cast<UINT>(i / 4 % w), y = static_cast<UINT>(i / 4 / w);
        ++different;
        left = (std::min)(left, x), right = (std::max)(right, x);
        top = (std::min)(top, y), bottom = (std::max)(bottom, y);
        if (largest > most)
            most = largest, most_x = static_cast<int>(x), most_y = static_cast<int>(y);
    }
    const int gain = most > 0 ? (std::max)(1, 255 / most) : 1;
    for (auto& value : one)
        value = static_cast<uint8_t>((std::min)(255, value * gain));
    const HRESULT hr = WritePixels(one, w, h, Argument(a, 3), static_cast<UINT>(Integer(a, 4)), &width, &height);
    if (FAILED(hr))
        return PictureReply(hr, 0, 0);
    const double pixels = static_cast<double>(w) * h;
    std::string out = "{\"width\":" + std::to_string(w) + ",\"height\":" + std::to_string(h) +
                      ",\"different_pixels\":" + std::to_string(different) +
                      ",\"different_percent\":" + Number(100.0 * static_cast<double>(different) / pixels) +
                      ",\"mean_difference\":" + Number(static_cast<double>(sum) / pixels / 3) +
                      ",\"largest_difference\":" + std::to_string(most);
    if (different != 0)
        out += ",\"largest_at\":[" + std::to_string(most_x) + "," + std::to_string(most_y) + "],\"area\":[" +
               std::to_string(left) + "," + std::to_string(top) + "," + std::to_string(right) + "," +
               std::to_string(bottom) + "]";
    return out + ",\"brightened\":" + std::to_string(gain) + "}";
}

std::string CaptureWindow(const Arguments& a) { // window, to, limit, screen: 1 copies it from the screen
    HWND window = Target(a);
    RECT bounds{};
    DWORD_PTR result = 0;
    if (!Own(window) || !GetWindowRect(window, &bounds) || IsIconic(window))
        return Error(L"no such window, or it is minimised");
    if (!SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 3000, &result))
        return Error(L"the window does not answer");
    const int w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
    const bool copy = Integer(a, 4) != 0;
    if (copy) { // nothing may cover it
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        Sleep(300);
    }
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ previous = SelectObject(memory, bitmap);
    BOOL drawn = !copy && PrintWindow(window, memory, PW_RENDERFULLCONTENT);
    if (!drawn)
        drawn = BitBlt(memory, 0, 0, w, h, screen, bounds.left, bounds.top, SRCCOPY);
    if (copy)
        SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SelectObject(memory, previous);
    UINT width = 0, height = 0;
    HRESULT hr = drawn ? S_OK : E_FAIL;
    {
        Com<IWICImagingFactory> factory;
        Com<IWICBitmap> source;
        if (SUCCEEDED(hr) && SUCCEEDED(hr = Factory(factory)) &&
            SUCCEEDED(hr = factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &source.p)))
            hr = WritePng(factory.p, source.p, Argument(a, 2), static_cast<UINT>(Integer(a, 3)), &width, &height);
    }
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return PictureReply(hr, width, height);
}

// ---- the scene (main thread) ----------------------------------------------------------

std::string EffectJson(int32_t object, int32_t slot) {
    MdsEffectInfo info{};
    info.size = sizeof(info);
    if (g_host->effect_info(g_host, object, slot, -1, &info) != MDS_OK || info.path[0] == L'\0')
        return "null";
    return "{\"path\":" + Quote(info.path) + ",\"loaded\":" + (info.loaded ? "true}" : "false}");
}

std::string LightJson();
std::string AccessoryJson(int32_t slot);

std::string Status() {
    const auto* h = g_host;
    std::string out = "{\"version\":" + Quote(h->app_version) + ",\"renderer\":\"dx" + std::to_string(h->renderer) + "\"";
    out += ",\"frame\":" + std::to_string(h->current_frame(h));
    out += std::string(",\"playing\":") + (h->is_playing(h) > 0 ? "true" : "false");
    out += ",\"fps\":" + Number(g_fps.load());
    out += std::string(",\"unsaved_changes\":") + (h->modified(h) > 0 ? "true" : "false");
    const int32_t selected = h->selected_model(h);
    out += ",\"selected_model\":" + (selected < 0 ? "null" : std::to_string(selected));
    MdsView view{};
    view.size = sizeof(view);
    if (h->view(h, &view) == MDS_OK)
        out += ",\"view\":{\"center\":" + Numbers(view.center, 3) + ",\"rotation\":" + Numbers(view.rotation, 3) +
               ",\"distance\":" + Number(view.distance) + ",\"fov\":" + Number(view.fov) + "}";
    out += LightJson();
    int32_t slots[256];
    std::string list;
    int32_t count = (std::min)(h->models(h, slots, 256), 256);
    for (int32_t i = 0; i < count; ++i) {
        MdsModelInfo info{};
        info.size = sizeof(info);
        if (h->model_info(h, slots[i], &info) != MDS_OK)
            continue;
        list += (list.empty() ? "" : ",") + ("{\"slot\":" + std::to_string(slots[i])) + ",\"name\":" + Quote(info.name) +
                ",\"path\":" + Quote(info.path) + ",\"last_frame\":" + std::to_string(info.last_frame) +
                ",\"effect\":" + EffectJson(MDS_OBJECT_MODEL, slots[i]) + "}";
    }
    out += ",\"models\":[" + list + "]";
    list.clear();
    count = (std::min)(h->accessories(h, slots, 256), 256);
    for (int32_t i = 0; i < count; ++i) {
        MdsAccessoryInfo info{};
        info.size = sizeof(info);
        if (h->accessory_info(h, slots[i], &info) != MDS_OK)
            continue;
        list += (list.empty() ? "" : ",") + ("{\"slot\":" + std::to_string(slots[i])) + ",\"name\":" + Quote(info.name) +
                ",\"path\":" + Quote(info.path) + ",\"visible\":" + (info.visible ? "true" : "false") +
                ",\"materials\":" + std::to_string(info.material_count) + AccessoryJson(slots[i]) +
                ",\"effect\":" + EffectJson(MDS_OBJECT_ACCESSORY, slots[i]) + "}";
    }
    return out + ",\"accessories\":[" + list + "]}";
}

std::string SetView(const Arguments& a) { // center[3], rotation[3], distance, fov; empty: as it is
    MdsView view{};
    view.size = sizeof(view);
    if (const int32_t code = g_host->view(g_host, &view); code != MDS_OK)
        return Result(code);
    float* const fields[] = {&view.center[0],   &view.center[1],   &view.center[2], &view.rotation[0],
                             &view.rotation[1], &view.rotation[2], &view.distance,  &view.fov};
    for (size_t i = 0; i < 8; ++i)
        if (!Argument(a, i + 1).empty())
            *fields[i] = Float(a, i + 1);
    return Result(g_host->set_view(g_host, &view));
}

std::string Names(const Arguments& a) { // model: every bone and morph
    const int32_t slot = Integer(a, 1);
    MdsModelInfo model{};
    model.size = sizeof(model);
    if (const int32_t code = g_host->model_info(g_host, slot, &model); code != MDS_OK)
        return Result(code);
    std::string bones, morphs;
    for (int32_t i = 0; i < model.bone_count; ++i) {
        MdsBoneInfo info{};
        info.size = sizeof(info);
        if (g_host->bone_info(g_host, slot, i, &info) == MDS_OK)
            bones += (bones.empty() ? "" : ",") + Quote(info.name);
    }
    for (int32_t i = 0; i < model.morph_count; ++i) {
        MdsMorphInfo info{};
        info.size = sizeof(info);
        if (g_host->morph_info(g_host, slot, i, &info) == MDS_OK)
            morphs += (morphs.empty() ? "" : ",") + ("{\"name\":" + Quote(info.name)) + ",\"value\":" + Number(info.value) + "}";
    }
    return "{\"bones\":[" + bones + "],\"morphs\":[" + morphs + "]}";
}

std::string SetBone(const Arguments& a) { // model, bone, position[3], quaternion[4]
    MdsBoneKey pose{};
    const int32_t slot = Integer(a, 1);
    pose.bone = g_host->find_bone(g_host, slot, Argument(a, 2).c_str());
    if (pose.bone < 0)
        return Result(pose.bone);
    for (int i = 0; i < 3; ++i)
        pose.position[i] = Float(a, 3 + static_cast<size_t>(i));
    for (int i = 0; i < 4; ++i)
        pose.rotation[i] = Float(a, 6 + static_cast<size_t>(i));
    return Result(g_host->set_bone_poses(g_host, slot, &pose, 1));
}

std::string SetMorph(const Arguments& a) { // model, morph, value
    const int32_t slot = Integer(a, 1), morph = g_host->find_morph(g_host, slot, Argument(a, 2).c_str());
    return morph < 0 ? Result(morph) : Result(g_host->set_morph_value(g_host, slot, morph, Float(a, 3)));
}

std::string Log(const Arguments& a) { // from: the effect log, its newest 60000 characters at most
    const int32_t length = g_host->effect_log(g_host, 0, nullptr, 0);
    if (length < 0)
        return Result(length);
    const int32_t from = (std::max)((std::min)((std::max)(Integer(a, 1), 0), length), length - 60000);
    std::vector<wchar_t> text(static_cast<size_t>(length - from) + 1, L'\0');
    g_host->effect_log(g_host, from, text.data(), static_cast<int32_t>(text.size()));
    return "{\"length\":" + std::to_string(length) + ",\"text\":" + Quote(text.data()) + "}";
}

// The tabs of the effect assignment with their rows: every model and accessory,
// and the materials that differ from their object.
std::string TabRows(int32_t tab, int32_t object, int32_t slot, const std::wstring& name) {
    MdsTabEffect whole{};
    whole.size = sizeof(whole);
    if (g_host->tab_effect(g_host, tab, object, slot, -1, &whole) != MDS_OK)
        return {};
    const auto fields = [](const MdsTabEffect& e) {
        return std::string("\"shown\":") + (e.shown ? "true" : "false") + ",\"path\":" + Quote(e.path) +
               ",\"loaded\":" + (e.loaded ? "true" : "false");
    };
    std::string different;
    for (int32_t i = 0;; ++i) {
        MdsTabEffect one{};
        one.size = sizeof(one);
        if (g_host->tab_effect(g_host, tab, object, slot, i, &one) != MDS_OK)
            break; // after the last material
        if (one.shown != whole.shown || std::wcscmp(one.path, whole.path) != 0)
            different += (different.empty() ? "" : ",") + ("{\"material\":" + std::to_string(i)) + "," + fields(one) + "}";
    }
    return std::string("{\"object\":") + (object == MDS_OBJECT_MODEL ? "\"model\"" : "\"accessory\"") +
           ",\"slot\":" + std::to_string(slot) + ",\"name\":" + Quote(name) + "," + fields(whole) +
           (different.empty() ? "}" : ",\"materials\":[" + different + "]}");
}

std::string Tabs() {
    const auto* h = g_host;
    const int32_t count = h->effect_tab(h, 0, nullptr);
    if (count < 0)
        return Result(count);
    std::string out;
    for (int32_t tab = 0; tab < count; ++tab) {
        MdsEffectTab info{};
        info.size = sizeof(info);
        if (h->effect_tab(h, tab, &info) < 0)
            continue;
        out += (out.empty() ? "" : ",") + ("{\"tab\":" + std::to_string(tab)) + ",\"name\":" + Quote(info.name) +
               ",\"description\":" + Quote(info.description) + ",\"defaults\":" + Quote(info.defaults);
        if (info.owner >= 0)
            out += std::string(",\"owner\":{\"object\":") +
                   (info.owner == MDS_OBJECT_MODEL ? "\"model\"" : "\"accessory\"") +
                   ",\"slot\":" + std::to_string(info.owner_slot) + "}";
        std::string rows;
        const auto add = [&rows](const std::string& row) {
            if (!row.empty())
                rows += (rows.empty() ? "" : ",") + row;
        };
        int32_t slots[256];
        int32_t objects = (std::min)(h->models(h, slots, 256), 256);
        for (int32_t i = 0; i < objects; ++i) {
            MdsModelInfo model{};
            model.size = sizeof(model);
            if (h->model_info(h, slots[i], &model) == MDS_OK)
                add(TabRows(tab, MDS_OBJECT_MODEL, slots[i], model.name));
        }
        objects = (std::min)(h->accessories(h, slots, 256), 256);
        for (int32_t i = 0; i < objects; ++i) {
            MdsAccessoryInfo accessory{};
            accessory.size = sizeof(accessory);
            if (h->accessory_info(h, slots[i], &accessory) == MDS_OK)
                add(TabRows(tab, MDS_OBJECT_ACCESSORY, slots[i], accessory.name));
        }
        out += ",\"objects\":[" + rows + "]}";
    }
    return "{\"tabs\":[" + out + "]}";
}

std::string SetTab(const Arguments& a) { // tab, object, slot, material, action, path
    const int32_t code = g_host->set_tab_effect(g_host, Integer(a, 1), Integer(a, 2), Integer(a, 3), Integer(a, 4, -1),
                                                Integer(a, 5), Argument(a, 6).c_str());
    if (code == MDS_E_ARGUMENT)
        return Error(L"pre- and post-effects (and objects with one) cannot be assigned in this tab, and .emd is for whole objects");
    if (code == MDS_E_FAILED)
        return "{\"failed\":true}";
    return Result(code);
}

// Values as the camera, light and accessory panels show them.
constexpr float kDegree = 180.0f / 3.14159265f;

std::string AccessoryJson(int32_t slot) {
    MdsAccessoryState s{};
    s.size = sizeof(s);
    if (g_host->size < sizeof(MdsHost) || g_host->accessory_state(g_host, slot, &s) != MDS_OK)
        return {};
    for (float& angle : s.rotation)
        angle *= kDegree;
    return ",\"position\":" + Numbers(s.position, 3) + ",\"rotation\":" + Numbers(s.rotation, 3) +
           ",\"si\":" + Number(s.scale) + ",\"tr\":" + Number(s.opacity) + ",\"shadow\":" + (s.shadow ? "true" : "false");
}

std::string SetAccessory(const Arguments& a) { // slot, position[3], rotation[3], si, tr, visible, shadow
    MdsAccessoryState s{};
    s.size = sizeof(s);
    const int32_t slot = Integer(a, 1);
    if (const int32_t code = g_host->accessory_state(g_host, slot, &s); code != MDS_OK)
        return Result(code);
    float* const fields[] = {&s.position[0], &s.position[1], &s.position[2], &s.rotation[0],
                             &s.rotation[1], &s.rotation[2], &s.scale,       &s.opacity};
    for (size_t i = 0; i < 8; ++i)
        if (!Argument(a, i + 2).empty())
            *fields[i] = Float(a, i + 2) / (i >= 3 && i < 6 ? kDegree : 1.0f);
    s.visible = Integer(a, 10, s.visible);
    s.shadow = Integer(a, 11, s.shadow);
    return Result(g_host->set_accessory_state(g_host, slot, &s));
}

std::string LightJson() {
    MdsLight light{};
    light.size = sizeof(light);
    if (g_host->size < sizeof(MdsHost) || g_host->light(g_host, &light) != MDS_OK)
        return {};
    for (float& c : light.color)
        c *= 256.0f;
    return ",\"light\":{\"color\":" + Numbers(light.color, 3) + ",\"direction\":" + Numbers(light.direction, 3) + "}";
}

std::string SetLight(const Arguments& a) { // color[3], direction[3]
    MdsLight light{};
    light.size = sizeof(light);
    if (const int32_t code = g_host->light(g_host, &light); code != MDS_OK)
        return Result(code);
    for (size_t i = 0; i < 3; ++i) {
        if (!Argument(a, i + 1).empty())
            light.color[i] = Float(a, i + 1) / 256.0f;
        if (!Argument(a, i + 4).empty())
            light.direction[i] = Float(a, i + 4);
    }
    return Result(g_host->set_light(g_host, &light));
}

std::string Describe(const Arguments& a) { // tab, object, slot, material
    std::vector<wchar_t> text(1, L'\0');
    for (;;) {
        const int32_t length = g_host->describe_effect(g_host, Integer(a, 1), Integer(a, 2), Integer(a, 3),
                                                       Integer(a, 4, -1), text.data(), static_cast<int32_t>(text.size()));
        if (length == MDS_E_NOT_FOUND)
            return Error(L"no effect is in use there");
        if (length < 0)
            return Result(length);
        if (static_cast<size_t>(length) < text.size())
            return Utf8(text.data());
        text.assign(static_cast<size_t>(length) + 64, L'\0');
    }
}

std::string Check(const Arguments& a) { // path
    std::vector<wchar_t> text(1, L'\0');
    for (;;) {
        int32_t compiled = 0;
        const int32_t length =
            g_host->check_effect(g_host, Argument(a, 1).c_str(), &compiled, text.data(), static_cast<int32_t>(text.size()));
        if (length < 0)
            return Result(length);
        if (static_cast<size_t>(length) < text.size())
            return std::string("{\"compiled\":") + (compiled ? "true" : "false") + ",\"effect\":" + Utf8(text.data()) + "}";
        text.assign(static_cast<size_t>(length) + 64, L'\0');
    }
}

// tab, object, slot, material, name, level, face, to, limit, low, high, channel, points "x,y;..."
std::string Texture(const Arguments& a) {
    MdsTexture info{};
    info.size = sizeof(info);
    std::vector<float> pixels;
    for (int step = 0; step < 2; ++step) { // the size, then the pixels
        const int32_t code = g_host->read_texture(
            g_host, Integer(a, 1), Integer(a, 2), Integer(a, 3), Integer(a, 4, -1), Argument(a, 5).c_str(), Integer(a, 6),
            Integer(a, 7), &info, step != 0 ? pixels.data() : nullptr, static_cast<int32_t>(pixels.size()));
        if (code == MDS_E_FAILED)
            return Error(L"textures of the format " + std::wstring(info.format) + L" cannot be read");
        if (code == MDS_E_NOT_FOUND)
            return Error(L"no such texture, mipmap level or face; see effect_details");
        if (code != MDS_OK)
            return Result(code);
        if (step == 0)
            pixels.resize(static_cast<size_t>(info.width) * static_cast<size_t>(info.height) * 4);
    }
    float low[4], high[4];
    double sum[4] = {};
    unsigned long long count[4] = {}, invalid = 0;
    std::fill(low, low + 4, INFINITY);
    std::fill(high, high + 4, -INFINITY);
    for (size_t i = 0; i < pixels.size(); ++i) {
        const float value = pixels[i];
        if (!std::isfinite(value)) {
            ++invalid;
            continue;
        }
        low[i % 4] = (std::min)(low[i % 4], value);
        high[i % 4] = (std::max)(high[i % 4], value);
        sum[i % 4] += value;
        ++count[i % 4];
    }
    float mean[4];
    for (int c = 0; c < 4; ++c)
        mean[c] = count[c] != 0 ? static_cast<float>(sum[c] / static_cast<double>(count[c])) : NAN;
    std::string out = "{\"width\":" + std::to_string(info.width) + ",\"height\":" + std::to_string(info.height) +
                      ",\"format\":" + Quote(info.format) + ",\"minimum\":" + Numbers(low, 4) +
                      ",\"maximum\":" + Numbers(high, 4) + ",\"mean\":" + Numbers(mean, 4) +
                      ",\"not_finite\":" + std::to_string(invalid);
    std::string values;
    const wchar_t* at = Argument(a, 13).c_str();
    while (*at != L'\0') {
        wchar_t* end = nullptr;
        const long x = std::wcstol(at, &end, 10);
        const long y = *end == L',' ? std::wcstol(end + 1, &end, 10) : -1;
        if (x >= 0 && y >= 0 && x < info.width && y < info.height)
            values += (values.empty() ? "" : ",") +
                      Numbers(&pixels[(static_cast<size_t>(y) * static_cast<size_t>(info.width) + static_cast<size_t>(x)) * 4], 4);
        else
            values += values.empty() ? "null" : ",null";
        at = *end != L'\0' ? end + 1 : end;
    }
    if (!values.empty())
        out += ",\"values\":[" + values + "]";

    const float from = Argument(a, 10).empty() ? 0.0f : Float(a, 10), to = Argument(a, 11).empty() ? 1.0f : Float(a, 11);
    const int channel = Integer(a, 12, -1); // -1: RGB
    std::vector<uint8_t> bgra(pixels.size());
    for (size_t i = 0; i < pixels.size(); i += 4)
        for (size_t c = 0; c < 3; ++c) {
            const float value = (pixels[i + (channel < 0 ? c : static_cast<size_t>(channel))] - from) / (to - from);
            bgra[i + 2 - c] = static_cast<uint8_t>(value > 0.0f ? (std::min)(value, 1.0f) * 255.0f + 0.5f : 0.0f);
        }
    UINT width = 0, height = 0;
    const HRESULT hr = WritePixels(bgra, static_cast<UINT>(info.width), static_cast<UINT>(info.height), Argument(a, 8),
                                   static_cast<UINT>(Integer(a, 9)), &width, &height);
    return FAILED(hr) ? PictureReply(hr, 0, 0) : out + "}";
}

std::string OnMainThread(const Arguments& a) {
    const std::wstring& command = a[0];
    const auto* h = g_host;
    if (command == L"status")
        return Status();
    if (command == L"open")
        return Result(h->open_file(h, Argument(a, 1).c_str(), Integer(a, 2)));
    if (command == L"new")
        return Result(h->new_project(h, Integer(a, 1)));
    if (command == L"frame")
        return Result(h->set_current_frame(h, Integer(a, 1)));
    if (command == L"play")
        return Result(h->play(h, Integer(a, 1)));
    if (command == L"view")
        return SetView(a);
    if (command == L"effect") // object, slot, material, path
        return Result(h->set_effect(h, Integer(a, 1), Integer(a, 2), Integer(a, 3, -1), Argument(a, 4).c_str()));
    if (command == L"effect_info") {
        MdsEffectInfo info{};
        info.size = sizeof(info);
        const int32_t code = h->effect_info(h, Integer(a, 1), Integer(a, 2), Integer(a, 3, -1), &info);
        return code != MDS_OK ? Result(code)
                              : "{\"path\":" + Quote(info.path) + ",\"loaded\":" + (info.loaded ? "true}" : "false}");
    }
    static const struct {
        const wchar_t* name;
        std::string (*run)(const Arguments&);
    } inspection[] = {{L"tabs", [](const Arguments&) { return Tabs(); }},
                      {L"tab", SetTab},
                      {L"describe", Describe},
                      {L"redraw", [](const Arguments&) { return Result(g_host->redraw(g_host)); }},
                      {L"check", Check},
                      {L"texture", Texture},
                      {L"accessory", SetAccessory},
                      {L"light", SetLight}};
    for (const auto& entry : inspection)
        if (command == entry.name)
            return h->size < sizeof(MdsHost) ? Error(L"the application is older than this plug-in; build it again")
                                             : entry.run(a);
    if (command == L"reload")
        return Result(h->reload_effects(h));
    if (command == L"log")
        return Log(a);
    if (command == L"picture") // path, width, height
        return Result(h->save_picture(h, Argument(a, 1).c_str(), Integer(a, 2), Integer(a, 3)));
    if (command == L"saving")
        return h->saving_picture(h) > 0 ? "{\"saving\":true}" : "{\"saving\":false}";
    if (command == L"names")
        return Names(a);
    if (command == L"bone")
        return SetBone(a);
    if (command == L"morph")
        return SetMorph(a);
    return Error(L"unknown command");
}

// ---- pipe thread ------------------------------------------------------------------------

struct Job {
    enum State { Waiting, Started, Withdrawn };
    std::atomic<int> state{Waiting};
    Arguments arguments;
    std::string reply;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Job() = default;
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    ~Job() { CloseHandle(done); }
};

void MDS_CALL RunJob(void* data) {
    const std::unique_ptr<std::shared_ptr<Job>> job(static_cast<std::shared_ptr<Job>*>(data));
    int waiting = Job::Waiting;
    if (!(*job)->state.compare_exchange_strong(waiting, Job::Started))
        return;
    (*job)->reply = OnMainThread((*job)->arguments);
    SetEvent((*job)->done);
}

std::shared_ptr<Job> g_job; // the last one; pipe thread only

// Waits for the last command.  When it shows a dialog, the reply says so
// instead: it goes on once the dialog is closed, and "wait" gives its result.
std::string Wait() {
    const std::shared_ptr<Job> job = g_job;
    if (job == nullptr)
        return Error(L"there is no command to wait for");
    const HANDLE events[] = {job->done, g_stop};
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const DWORD result = WaitForMultipleObjects(2, events, FALSE, 200);
        if (result == WAIT_OBJECT_0)
            return job->reply;
        if (result != WAIT_TIMEOUT)
            return Error(L"the plug-in is being turned off");
        const ULONGLONG waited = GetTickCount64() - start;
        const bool modal = !IsWindowEnabled(g_main) && waited > 500;
        if (!modal && waited <= 120000)
            continue;
        int waiting = Job::Waiting;
        if (job->state.compare_exchange_strong(waiting, Job::Withdrawn)) {
            g_job.reset();
            return Error(modal ? L"not done: a dialog is open; see dialogs" : L"not done: the application does not answer");
        }
        return std::string("{\"waiting\":") +
               Quote(modal ? L"a dialog is open; the command goes on when it is closed"
                           : L"still working after 120 seconds") +
               ",\"dialogs\":" + DialogList() + "}";
    }
}

// Runs the command on the main thread.
std::string OnMain(const Arguments& arguments) {
    auto job = std::make_shared<Job>();
    job->arguments = arguments;
    auto* const data = new std::shared_ptr<Job>(job);
    if (g_host->post(g_host, RunJob, data) != MDS_OK) {
        delete data;
        return Error(L"the application does not take commands now");
    }
    g_job = std::move(job);
    return Wait();
}

std::string Execute(const Arguments& a) {
    const std::wstring& command = a[0];
    if (command == L"hello")
        return "{\"process\":" + std::to_string(GetCurrentProcessId()) + ",\"protocol\":1}";
    if (command == L"frames")
        return "{\"frames\":" + std::to_string(g_frames.load()) +
               ",\"modal\":" + (IsWindowEnabled(g_main) ? "false}" : "true}");
    if (command == L"wait")
        return Wait();
    if (command == L"dialogs")
        return "{\"dialogs\":" + DialogList() + "}";
    if (command == L"controls")
        return Own(Target(a)) ? Describe(Target(a)) : Error(L"no such window");
    if (command == L"press")
        return Press(a);
    if (command == L"text")
        return SetText(a);
    if (command == L"menu") {
        std::string items;
        if (HMENU menu = GetMenu(g_main))
            AddMenu(menu, L"", &items);
        return "{\"items\":[" + items + "]}";
    }
    if (command == L"command") {
        if (!IsWindowEnabled(g_main))
            return Error(L"a dialog is open");
        PostMessageW(g_main, WM_COMMAND, static_cast<WPARAM>(Integer(a, 1)) & 0xFFFF, 0);
        return "{\"ok\":true}";
    }
    if (command == L"close") {
        PostMessageW(g_main, WM_CLOSE, 0, 0);
        return "{\"ok\":true}";
    }
    if (command == L"capture")
        return CaptureWindow(a);
    if (command == L"compare")
        return ComparePictures(a);
    if (command == L"scale")
        return ScalePicture(a);
    return OnMain(a);
}

// Overlapped, so that turning the plug-in off ends every wait.
bool Finish(HANDLE pipe, OVERLAPPED* io, BOOL started, DWORD* count) {
    if (!started && GetLastError() != ERROR_IO_PENDING)
        return false;
    const HANDLE events[] = {io->hEvent, g_stop};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, io);
        GetOverlappedResult(pipe, io, count, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, io, count, FALSE) != FALSE;
}

bool Transfer(HANDLE pipe, HANDLE event, void* data, DWORD size, bool write) {
    auto* at = static_cast<char*>(data);
    while (size != 0) {
        OVERLAPPED io{};
        io.hEvent = event;
        ResetEvent(event);
        DWORD count = 0;
        const BOOL started = write ? WriteFile(pipe, at, size, nullptr, &io) : ReadFile(pipe, at, size, nullptr, &io);
        if (!Finish(pipe, &io, started, &count) || count == 0)
            return false;
        at += count;
        size -= count;
    }
    return true;
}

void Serve(HANDLE pipe, HANDLE event) {
    for (;;) {
        DWORD size = 0;
        if (!Transfer(pipe, event, &size, sizeof(size), false) || size == 0 || size > kMaxRequest)
            return;
        std::string request(size, '\0');
        if (!Transfer(pipe, event, &request[0], size, false))
            return;
        Arguments arguments(1);
        for (const wchar_t c : Wide(request)) {
            if (c == L'\x1F')
                arguments.emplace_back();
            else
                arguments.back() += c;
        }
        std::string reply = Execute(arguments);
        size = static_cast<DWORD>(reply.size());
        if (!Transfer(pipe, event, &size, sizeof(size), true) || !Transfer(pipe, event, &reply[0], size, true))
            return;
    }
}

// Only for the user who runs the application.
PSECURITY_DESCRIPTOR OwnerOnly() {
    HANDLE token = nullptr;
    BYTE data[256];
    DWORD size = 0;
    LPWSTR sid = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return nullptr;
    if (GetTokenInformation(token, TokenUser, data, sizeof(data), &size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data)->User.Sid, &sid)) {
        const std::wstring text = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
        ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1, &descriptor, nullptr);
        LocalFree(sid);
    }
    CloseHandle(token);
    return descriptor;
}

DWORD WINAPI PipeThread(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SECURITY_ATTRIBUTES security{sizeof(security), OwnerOnly(), FALSE};
    const std::wstring name = L"\\\\.\\pipe\\MikuDanceStudio-MCP-" + std::to_wstring(GetCurrentProcessId());
    HANDLE pipe = INVALID_HANDLE_VALUE;
    if (security.lpSecurityDescriptor != nullptr)
        pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536,
                                65536, 0, &security);
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (pipe == INVALID_HANDLE_VALUE)
        g_host->log(g_host, (L"could not create the pipe: error " + std::to_wstring(GetLastError())).c_str());
    else
        g_host->log(g_host, (L"waiting for commands at " + name).c_str());
    while (pipe != INVALID_HANDLE_VALUE && WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) {
        OVERLAPPED io{};
        io.hEvent = event;
        ResetEvent(event);
        DWORD count = 0;
        const BOOL started = ConnectNamedPipe(pipe, &io);
        if (!started && GetLastError() == ERROR_PIPE_CONNECTED) {
            Serve(pipe, event);
        } else if (Finish(pipe, &io, started, &count)) {
            Serve(pipe, event);
        } else {
            WaitForSingleObject(g_stop, 100); // a client that left at once
        }
        DisconnectNamedPipe(pipe);
    }
    if (pipe != INVALID_HANDLE_VALUE)
        CloseHandle(pipe);
    CloseHandle(event);
    LocalFree(security.lpSecurityDescriptor);
    CoUninitialize();
    return 0;
}

void Start() {
    if (g_thread != nullptr)
        return;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, PipeThread, nullptr, 0, nullptr);
}

void Stop() {
    if (g_thread == nullptr)
        return;
    SetEvent(g_stop);
    // The thread may be asking a window of this thread for its text.
    while (MsgWaitForMultipleObjects(1, &g_thread, FALSE, INFINITE, QS_SENDMESSAGE) != WAIT_OBJECT_0) {
        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | (QS_SENDMESSAGE << 16));
    }
    CloseHandle(g_thread);
    CloseHandle(g_stop);
    g_thread = g_stop = nullptr;
}

// ---- plug-in ------------------------------------------------------------------------------

std::wstring SettingsPath() { return std::wstring(g_host->folder) + L"mds_mcp.ini"; }

void MDS_CALL OnCommand(void*, int32_t command) {
    if (command != kCommandEnable)
        return;
    const bool enable = g_thread == nullptr;
    if (enable)
        Start();
    else
        Stop();
    WritePrivateProfileStringW(L"MCP", L"Enabled", enable ? L"1" : L"0", SettingsPath().c_str());
    g_host->set_command(g_host, kCommandEnable, enable ? 1 : 0, 1);
}

void MDS_CALL OnIdle(void*, float) {
    static ULONGLONG since = GetTickCount64();
    static unsigned frames = 0;
    ++g_frames;
    ++frames;
    const ULONGLONG now = GetTickCount64();
    if (now - since >= 1000) {
        g_fps = static_cast<float>(frames * 1000.0 / static_cast<double>(now - since));
        since = now;
        frames = 0;
    }
}

void MDS_CALL OnUnload(void*) { Stop(); }

} // namespace

MDS_PLUGIN_EXPORT int MDS_CALL MdsPluginMain(const MdsHost* host, MdsPlugin* plugin) {
    if (host->api < 2)
        return 0; // no files, effects and pictures
    g_host = host;
    g_main = static_cast<HWND>(host->window(host));
    plugin->api = 2;
    plugin->name = L"MCP";
    plugin->version = L"1.0";
    plugin->author = L"MikuDanceStudio DirectX Extensions";
    plugin->description = L"Operates the application from an MCP client on this PC";
    plugin->command = OnCommand;
    plugin->idle = OnIdle;
    plugin->unload = OnUnload;
    host->add_command(host, kCommandEnable,
                      host->english(host) ? L"Accept commands from this PC (MCP)"
                                          : L"\u3053\u306E PC \u304B\u3089\u306E\u64CD\u4F5C\u3092\u53D7\u3051\u4ED8\u3051\u308B (MCP)");
    // app_start of server.py sets the variable for the process it starts.
    wchar_t variable[4] = {};
    const bool asked = GetEnvironmentVariableW(L"MDS_MCP", variable, 4) == 1 && variable[0] == L'1';
    if (asked || GetPrivateProfileIntW(L"MCP", L"Enabled", 0, SettingsPath().c_str()) == 1) {
        Start();
        host->set_command(host, kCommandEnable, 1, 1);
    }
    return 1;
}
