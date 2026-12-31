// Damaged project files: loading may fail, but never crash, hang or leave key
// tables whose links leave the table.  Every case is reproducible by its number
// (argument 1 = first case, argument 2 = one past the last).
#include "scene_fixture.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <random>

namespace {
// Answers every dialog with Cancel, and message boxes that only have it with OK.
BOOL CALLBACK CancelDialog(HWND window, LPARAM) {
    char name[32]{};
    DWORD process = 0;
    GetClassNameA(window, name, sizeof name);
    GetWindowThreadProcessId(window, &process);
    if (process == GetCurrentProcessId() && std::strcmp(name, "#32770") == 0) {
        PostMessageA(window, WM_COMMAND, IDCANCEL, 0);
        PostMessageA(window, WM_COMMAND, IDOK, 0);
    }
    return TRUE;
}

DWORD WINAPI CancelDialogs(void*) {
    for (;;) {
        EnumWindows(CancelDialog, 0);
        Sleep(20);
    }
}

std::vector<char> ReadAll(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

template <class Key> void CheckChain(const Key* keys, std::size_t first, std::size_t capacity) {
    std::size_t at = first, steps = 0;
    while ((at = static_cast<std::uint32_t>(keys[at].next)) != 0) {
        Check(at < capacity, "key link inside the table");
        Check(++steps <= capacity, "key chain ends");
    }
}

void Inspect(Fixture& f) {
    auto& app = *f.app;
    for (int slot = 0; slot < kModelSlotCount; ++slot) {
        const auto* model = app.ModelSlot(slot);
        if (model == nullptr)
            continue;
        for (std::uint32_t i = 0; i < model->boneCount; ++i)
            CheckChain(model->boneKeys, i, mdl::kBoneKeyCapacity);
        for (std::uint32_t i = 0; i < model->morphCount; ++i)
            CheckChain(model->morphKeys, i, mdl::kMorphKeyCapacity);
        CheckChain(model->displayKeys, 0, mdl::kDisplayKeyCapacity);
    }
    for (int frame : {0, 24, 1000}) {
        app.CurrentFrame() = frame;
        for (int slot = 0; slot < kModelSlotCount; ++slot)
            if (auto* model = app.ModelSlot(slot))
                SeekModelFrame(*model, frame, app.PlaybackPhysicsMode());
        ReloadModels(&app);
        for (int slot = 0; slot < mdl::kAccessorySlotCount; ++slot)
            if (app.AccessorySlot(slot) != nullptr)
                ApplyAccessoryTrack(&app, slot);
    }
}

// Text that does not fit ends a release build without a message.
int currentCase = -1;
void __cdecl InvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    std::fprintf(stderr, "case %d: invalid parameter in a CRT function\n", currentCase);
    std::_Exit(1);
}
} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    _set_invalid_parameter_handler(InvalidParameter);
    const int first = argc > 1 ? std::atoi(argv[1]) : 0, last = argc > 2 ? std::atoi(argv[2]) : 150;
    try {
        Fixture f(true);
        if (!f.ready)
            return 77;
        auto& app = *f.app;
        complexScene = true;
        f.LoadModel(0, 1);
        complexScene = false;
        auto& model = *app.ModelSlot(0);
        f.LoadModel(7, 2);
        for (std::uint32_t i = 0; i < model.boneCount; ++i)
            model.boneSelection[i] = 1;
        for (int frame : {24, 48}) {
            RegisterSelectedBoneKeys(&model, frame, 0);
            for (std::uint32_t i = 0; i < model.morphCount; ++i)
                RegisterMorphKeyCurrent(&model, i, frame);
        }
        const auto accessoryPath = f.directory / L"triangle.x";
        WriteAccessory(accessoryPath);
        auto* accessory = new mdl::AccessoryRecord{};
        app.AccessorySlot(3) = accessory;
        InitAccessoryRecord(accessory);
        Check(LoadAccessoryObject(&app, accessory, accessoryPath.c_str()), "load accessory");
        strcpy_s(accessory->name, "triangle");
        SendDlgItemMessageA(f.window, panel::kAccessoryCombo, CB_ADDSTRING, 0,
                            reinterpret_cast<LPARAM>("triangle"));
        app.SelectedAccessorySlot() = 3;
        RegisterAccessoryKey(&app, 24, 3);
        f.Save(L"good.pmm");
        const std::vector<char> good = ReadAll(f.directory / L"good.pmm");
        WriteLegacyScene(f.directory / L"legacy.pmm", f.directory / L"second.pmd");
        const std::vector<char> legacy = ReadAll(f.directory / L"legacy.pmm");

        CloseHandle(CreateThread(nullptr, 0, CancelDialogs, nullptr, 0, nullptr));
        int loaded = 0;
        for (int number = first; number < last; ++number) {
            currentCase = number;
            std::mt19937 random(static_cast<unsigned>(number));
            std::vector<char> bytes = number % 5 == 4 ? legacy : good;
            const int kind = number % 4;
            for (int change = 0; change < (number == 0 ? 0 : 1 + kind); ++change) {
                const std::size_t at = 30 + random() % (bytes.size() - 34);
                static const std::int32_t values[] = {-1,     0x7FFFFFFF, INT_MIN,    255,
                                                      600000, 20000,      0x10000000, 7};
                if (kind == 0)
                    bytes[at] = static_cast<char>(random());
                else
                    std::memcpy(bytes.data() + at, &values[random() % 8], 4);
            }
            if (number % 7 == 6)
                bytes.resize(30 + random() % (bytes.size() - 30));
            {
                std::ofstream out(f.directory / L"damaged.pmm", std::ios::binary);
                out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            }
            if (argc > 1)
                std::printf("case %d\n", number);
            wcscpy_s(app.EnvFileName(), 256, (f.directory / L"damaged.pmm").c_str());
            const auto start = std::chrono::steady_clock::now();
            LoadSceneFile(app);
            if (app.ModelSlot(0) != nullptr || app.ModelSlot(7) != nullptr)
                ++loaded;
            Inspect(f);
            const auto took = std::chrono::steady_clock::now() - start;
            if (took > std::chrono::seconds(10)) {
                std::fprintf(stderr, "case %d took too long\n", number);
                return 1;
            }
        }
        std::printf("%d of %d damaged projects loaded, none crashed\n", loaded, last - first);
        f.Reload(L"good.pmm");
        Check(app.ModelSlot(0) != nullptr && app.ModelSlot(7) != nullptr,
              "an intact project still loads");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "pmm_damaged_test: %s\n", error.what());
        return 1;
    }
    return 0;
}
