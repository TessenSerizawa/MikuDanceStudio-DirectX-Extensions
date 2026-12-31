// Several scenes in one project: switching, the file beside the .pmm, loading with a
// changed model, and a new project with another model.
#include "scene_fixture.hpp"

#include "mikudancestudio/scenes.hpp"

namespace {

std::vector<std::pair<unsigned, float>> BoneKeysOf(const mdl::ModelRecord& model,
                                                   const char* bone) {
    std::vector<std::pair<unsigned, float>> keys;
    for (std::uint32_t b = 0; b < model.boneCount; ++b)
        if (std::strcmp(model.boneTable[b].name, bone) == 0) {
            std::uint32_t at = b;
            do {
                keys.push_back({model.boneKeys[at].frame, model.boneKeys[at].position[0]});
                at = model.boneKeys[at].next;
            } while (at != 0);
        }
    return keys;
}

void Register(MMDApp& app, mdl::ModelRecord& model, int frame, float x) {
    for (std::uint32_t b = 0; b < model.boneCount; ++b) {
        model.boneSelection[b] = 1;
        model.boneTable[b].trans[0] = x + static_cast<float>(b);
    }
    RegisterSelectedBoneKeys(&model, frame, 0);
    if (app.LastRegisteredFrame() < frame)
        app.LastRegisteredFrame() = frame;
}

using Expected = std::vector<std::pair<unsigned, float>>;

} // namespace

int main() {
    try {
        Fixture f(true);
        if (!f.ready)
            return 77;
        auto& app = *f.app;
        auto& model = f.LoadModel(0, 1);
        f.LoadModel(7, 2);
        app.CameraMode() = 0;
        app.SetSelectedModelSlot(0);
        f.Pick(panel::kMainComboModel, 1);
        app.CurrentFrame() = 0;
        Register(app, model, 0, 0);
        Register(app, model, 10, 5);
        app.CameraKeys()[0].next = 1;
        app.CameraKeys()[1] = app.CameraKeys()[0];
        app.CameraKeys()[1].next = 0;
        app.CameraKeys()[1].frame = 15;
        app.CameraKeys()[1].parentModel = 7;
        app.CameraKeys()[1].parentBone = 1;
        const Expected one = {{0, 1}, {10, 6}};
        Check(BoneKeysOf(model, "child") == one, "keys of scene 1");

        Check(scenes::Count() == 1 && scenes::Add(&app, false) && scenes::Count() == 2 &&
                  scenes::Current() == 1,
              "new scene");
        Check(BoneKeysOf(model, "child") == Expected{{0, 1}} && app.CameraKeys()[0].next == 0 &&
                  app.LastRegisteredFrame() == 0 && model.undoDirty == 0,
              "a new scene has the keys of frame 0");
        Register(app, model, 30, 9);
        Check(scenes::Add(&app, true) && BoneKeysOf(model, "child") == Expected{{0, 1}, {30, 10}},
              "copy of the shown scene");
        Register(app, model, 40, 2);
        scenes::Rename(&app, 2, L"\u6700\u5F8C");
        Check(scenes::Show(&app, 0) && BoneKeysOf(model, "child") == one &&
                  app.CameraKeys()[1].frame == 15,
              "back to scene 1");
        Check(scenes::Show(&app, 1) && BoneKeysOf(model, "child") == Expected{{0, 1}, {30, 10}},
              "scene 2");

        // Saved while scene 2 is shown.
        f.Save(L"scenes.pmm");
        Check(scenes::Current() == 1 && BoneKeysOf(model, "child") == Expected{{0, 1}, {30, 10}},
              "saving keeps the shown scene");
        Check(std::filesystem::exists(f.directory / L"scenes.pmm.scenes"),
              "file beside the project");
        f.Reload(L"scenes.pmm");
        Check(scenes::Count() == 3 && scenes::Current() == 0 && scenes::Name(2) == L"\u6700\u5F8C",
              "scenes after loading");
        Check(BoneKeysOf(*app.ModelSlot(0), "child") == one, "the project holds scene 1");
        Check(scenes::Show(&app, 2) &&
                  BoneKeysOf(*app.ModelSlot(0), "child") == Expected{{0, 1}, {30, 10}, {40, 3}},
              "scene 3 after loading");
        scenes::Show(&app, 0);

        // Another model for slot 7 (camera parent) in a new project: bones by name.
        const auto other = f.directory / L"other.pmx";
        WriteComplexModel(other);
        Check(
            scenes::ExportWithModel(&app, 0, other.c_str(), (f.directory / L"replaced.pmm").c_str())
                .empty(),
            "write the new project");
        Check(BoneKeysOf(*app.ModelSlot(0), "child") == one && app.ModelSlot(0)->boneCount == 2,
              "the open project is unchanged");
        f.Reload(L"replaced.pmm");
        Check(app.ModelSlot(0) != nullptr && app.ModelSlot(0)->boneCount == 7,
              "the new project has the other model");
        Check(BoneKeysOf(*app.ModelSlot(0), "root") == Expected{{0, 0}, {10, 5}},
              "keys found by name");
        Check(app.CameraKeys()[app.CameraKeys()[0].next].parentModel == 7, "camera parent kept");
        Check(scenes::Count() == 3 && scenes::Show(&app, 2) &&
                  BoneKeysOf(*app.ModelSlot(0), "root") == Expected{{0, 0}, {30, 9}, {40, 2}},
              "the other scenes found by name");

        Check(scenes::Remove(&app, 1) && scenes::Count() == 2 && scenes::Current() == 1,
              "delete a scene");
        Check(scenes::Remove(&app, 1) && scenes::Count() == 1, "delete the last further scene");
        f.Save(L"replaced.pmm");
        Check(!std::filesystem::exists(f.directory / L"replaced.pmm.scenes"),
              "no file for one scene");

        // The start of the background video is kept there too.
        scenes::g_videoOffset = -45;
        f.Save(L"replaced.pmm");
        f.Reload(L"replaced.pmm");
        Check(scenes::g_videoOffset == -45 && scenes::Count() == 1, "video start without scenes");
        f.Reload(L"scenes.pmm");
        Check(scenes::g_videoOffset == 0, "another project starts its video at 0");
        scenes::g_videoOffset = 30;
        f.Save(L"scenes.pmm");
        f.Reload(L"scenes.pmm");
        Check(scenes::g_videoOffset == 30 && scenes::Count() == 3, "video start with scenes");
        scenes::g_videoOffset = 0;
        f.Save(L"scenes.pmm");

        // A damaged file: scene 1 only.
        f.Reload(L"scenes.pmm");
        Check(scenes::Count() == 3, "scenes again");
        const auto beside = f.directory / L"scenes.pmm.scenes";
        std::vector<char> bytes;
        {
            std::ifstream in(beside, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const HHOOK hook =
            SetWindowsHookExA(WH_CBT, CloseUnexpectedDialog, nullptr, GetCurrentThreadId());
        for (std::size_t cut = 9; cut < bytes.size(); cut += bytes.size() / 7) {
            std::ofstream out(beside, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(cut));
            out.close();
            f.Reload(L"scenes.pmm");
            Check(scenes::Count() == 1 && BoneKeysOf(*app.ModelSlot(0), "child") == one,
                  "damaged file");
        }
        UnhookWindowsHookEx(hook);
        // The switch model of the package shows scene 2 from frame 20 to 29.
        std::error_code missing;
        std::filesystem::path sample = std::filesystem::path(MDS_TEST_SOURCE_DIR) / "docs/examples/scene_switch/scene_switch.pmx";
        if (!std::filesystem::exists(sample, missing)) {
            std::puts("scenes passed (without the switch model)");
            return 0;
        }
        {
            std::ofstream out(beside, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        f.Reload(L"scenes.pmm");
        auto& switcher = f.LoadModelFile(sample, 1, 3);
        Check(switcher.morphCount == 8, "switch model");
        for (const auto& [frame, value] :
             {std::pair<int, float>{20, 1.0f}, std::pair<int, float>{30, 0.0f}}) {
            switcher.morphs[0].value = value;
            RegisterMorphKeyCurrent(&switcher, 0, frame);
        }
        for (const auto& [seconds, scene] :
             {std::pair<float, int>{0.0f, 0}, std::pair<float, int>{.65f, 0},
              std::pair<float, int>{.7f, 1}, std::pair<float, int>{.95f, 1},
              std::pair<float, int>{1.0f, 0}, std::pair<float, int>{.8f, 1}}) {
            app.PlaybackActive() = 1;
            scenes::PlaybackTick(&app, seconds);
            Check(scenes::Current() == scene, "scene while playing");
        }
        Check(switcher.morphKeys[0].next != 0, "the switch model keeps its keys");
        app.PlaybackActive() = 0;
        scenes::PlaybackEnded(&app);
        Check(scenes::Current() == 0 && BoneKeysOf(*app.ModelSlot(0), "child") == one,
              "back after playing");
        std::puts("scenes passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "scenes_test: %s\n", error.what());
        return 1;
    }
    return 0;
}
