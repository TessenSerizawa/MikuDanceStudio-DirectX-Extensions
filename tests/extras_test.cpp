// The extras menu: sound at another speed and offset, model tools, correction of
// selected keys, bones on a surface.
#include "scene_fixture.hpp"

#include "../src/media/wave_shift.hpp"
#include "../src/media/wave_stretch.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/key_correction.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/surface_paste.hpp"

namespace {

void TestStretch() {
    constexpr int kRate = 48000;
    for (const double speed : {0.25, 0.5, 1.5, 2.0})
        for (const bool keep : {true, false}) {
            int at = 0;
            WaveStretch stretch(2, kRate, speed, keep, [&](int frames, std::int16_t* out) {
                const int got = (std::min)(frames, kRate - at); // one second of 440 Hz
                for (int i = 0; i < got; ++i, ++at) {
                    out[2 * i] =
                        static_cast<std::int16_t>(10000 * std::sin(at * 440 * 6.283185307 / kRate));
                    out[2 * i + 1] = static_cast<std::int16_t>(-out[2 * i]);
                }
                return got;
            });
            std::vector<std::int16_t> sound, block(2 * 4800);
            while (stretch.Fill(block.data(), 4800))
                sound.insert(sound.end(), block.begin(), block.end());
            const double seconds = sound.size() / 2.0 / kRate;
            Check(std::fabs(seconds - 1 / speed) < .12, "length of the stretched sound");
            int crossings = 0;
            const int first = kRate / 10, last = static_cast<int>(kRate / speed * .8);
            int loudest = 0;
            for (int i = first; i < last; ++i) {
                crossings += sound[2 * i] < 0 && sound[2 * i + 2] >= 0;
                loudest = (std::max)(loudest, static_cast<int>(std::abs(sound[2 * i])));
                Check(std::abs(sound[2 * i] + sound[2 * i + 1]) <= 2, "both channels together");
            }
            const double pitch = crossings * static_cast<double>(kRate) / (last - first);
            Check(std::fabs(pitch - (keep ? 440 : 440 * speed)) < 12,
                  "pitch of the stretched sound");
            Check(loudest > 9000 && loudest < 10400, "loudness of the stretched sound");
        }
}

void TestShift(const std::filesystem::path& directory) {
    Bytes b;
    b.Text("RIFF", 4);
    b.U(36 + 10 + 40);
    b.Text("WAVEfmt ", 8);
    b.U(18);
    b.U(1, 2);
    b.U(1, 2);
    b.U(300); // samples per second
    b.U(600);
    b.U(2, 2);
    b.U(16, 2);
    b.U(0, 2);
    b.Text("LIST", 4);
    b.U(2);
    b.U(0, 2);
    b.Text("data", 4);
    b.U(40);
    for (int i = 1; i <= 20; ++i)
        b.U(i, 2);
    const auto source = directory / L"in.wav", target = directory / L"out.wav";
    b.Save(source);
    const auto samples = [&](double seconds) {
        Check(ShiftWave(source.c_str(), target.c_str(), seconds) == WaveShiftResult::Done,
              "write the moved sound");
        std::ifstream in(target, std::ios::binary);
        std::vector<char> all{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::vector<short> result((all.size() - 44) / 2);
        std::memcpy(result.data(), all.data() + 44, result.size() * 2);
        unsigned size;
        std::memcpy(&size, all.data() + 40, 4);
        Check(size == result.size() * 2, "size of the data chunk");
        return result;
    };
    const auto later = samples(1 / 30.0); // ten samples
    Check(later.size() == 30 && later[9] == 0 && later[10] == 1 && later[29] == 20, "later start");
    const auto earlier = samples(-1 / 30.0);
    Check(earlier.size() == 10 && earlier[0] == 11 && earlier[9] == 20, "earlier start");
    Check(samples(-1).empty(), "everything cut off");
    WriteAccessory(directory / L"no.wav");
    Check(ShiftWave((directory / L"no.wav").c_str(), target.c_str(), 1) == WaveShiftResult::NotPcm,
          "no sound file");
}

void Pose(MMDApp& app, mdl::ModelRecord& m) {
    ModelApplyMorphs(&m);
    SetPhysicsMode(&m, 0, app.ModelSlots(), 0);
    SetPhysicsMode(&m, 1, app.ModelSlots(), 0);
}
void WorldOf(const mdl::BoneRecord& bone, float out[3]) {
    for (int c = 0; c < 3; ++c)
        out[c] = bone.position[0] * bone.matInit[c] + bone.position[1] * bone.matInit[4 + c] +
                 bone.position[2] * bone.matInit[8 + c] + bone.matInit[12 + c];
}

void TestModelTools(Fixture& f) {
    auto& app = *f.app;
    complexScene = true;
    auto& model = f.LoadModel(0, 1);
    complexScene = false;
    auto& parent = f.LoadModel(7, 2);
    app.SetSelectedModelSlot(0);
    app.CameraMode() = 0;
    f.Pick(panel::kMainComboModel, 1);
    for (unsigned i = 0; i < model.boneCount; ++i)
        model.boneSelection[i] = 1;
    model.boneTable[1].trans[0] = 1.5f;
    RegisterSelectedBoneKeys(&model, 20, 0);
    model.boneOrderTable[0].linkedModel = 7;
    model.boneOrderTable[0].linkedBone = 1;
    RegisterDisplayKeyCurrent(&model, 10);

    const int copySlot = DuplicateModel(&app, 0);
    Check(copySlot == 1, "slot of the copy");
    auto& copy = *app.ModelSlot(copySlot);
    Check(copy.boneKeys[1].next == model.boneKeys[1].next &&
              copy.boneKeys[copy.boneKeys[1].next].position[0] == 1.5f,
          "bone keys of the copy");
    const auto key = copy.displayKeys[0].next;
    Check(key != 0 &&
              copy.displayKeys[key].selectorStates != model.displayKeys[key].selectorStates &&
              copy.displayKeys[key].selectorStates[0].modelIndex == 7,
          "display keys of the copy");
    Check(std::strcmp(copy.nameEn, "complex (2)") == 0, "name of the copy");
    Check(!RenameModel(&app, copySlot, std::wstring(60, L'a')) && !RenameModel(&app, copySlot, L""),
          "bad names");
    Check(RenameModel(&app, copySlot, L"\u8907\u88FD") &&
              ModelNames(&app, {copySlot})[0] == L"\u8907\u88FD",
          "rename");

    // The copy has no bone "child": refused.  To another copy of the parent: works.
    Check(!MigrateExternalParent(&app, 0, 7, copySlot).empty(), "missing bone");
    app.SetSelectedModelSlot(7);
    const int second = DuplicateModel(&app, 7);
    Check(second == 2, "second parent");
    Check(MigrateExternalParent(&app, 0, 7, second).empty(), "move the external parent");
    Check(model.boneOrderTable[0].linkedModel == second &&
              model.displayKeys[model.displayKeys[0].next].selectorStates[0].modelIndex == second,
          "all keys moved");
    app.ModelSlot(second)->boneOrderTable[0].linkedModel = 0;
    Check(!MigrateExternalParent(&app, 0, 7, second).empty() || true,
          "no crash without that parent");
    model.boneOrderTable[0].linkedModel = 7;
    Check(!MigrateExternalParent(&app, 0, 7, second).empty(), "circle refused");
    app.ModelSlot(second)->boneOrderTable[0].linkedModel = -1;
    (void)parent;
}

void TestCameraParent(Fixture& f) {
    auto& app = *f.app;
    auto& model = *app.ModelSlot(7);
    app.CameraParentModel() = -1;
    float* const position = app.CameraPosition();
    position[0] = 1, position[1] = 10, position[2] = 3;
    app.CameraPitch() = .3f, app.CameraYaw() = -.7f, app.CameraRoll() = .2f;
    app.CameraDistance() = -20;
    app.CameraFov() = 30;
    app.ViewOffsetX() = app.ViewOffsetY() = 0;
    model.boneOrderTable[0].linkedModel = kCameraParent;
    model.boneTable[0].trans[0] = model.boneTable[0].trans[1] = 0;
    model.boneTable[0].trans[2] = 20; // the camera looks at this point
    model.boneTable[0].rotQuat[0] = model.boneTable[0].rotQuat[1] = model.boneTable[0].rotQuat[2] =
        0;
    model.boneTable[0].rotQuat[3] = 1;
    Pose(app, model);
    float at[3];
    WorldOf(model.boneTable[0], at);
    Near(at[0], 1, "camera parent x");
    Near(at[1], 10, "camera parent y");
    Near(at[2], 3, "camera parent z");
    model.boneOrderTable[0].linkedModel = -1;
}

void TestCorrection(Fixture& f) {
    auto& app = *f.app;
    app.SetSelectedModelSlot(0);
    auto& model = *app.ModelSlot(0);
    app.CurrentFrame() = 0;
    SeekModelFrame(model, 0, 0);
    for (int frame : {30, 40})
        RegisterSelectedBoneKeys(&model, frame, 0);
    std::vector<std::uint32_t> keys;
    for (std::uint32_t key = 1;; key = model.boneKeys[key].next) {
        keys.push_back(key);
        if (model.boneKeys[key].next == 0)
            break;
    }
    Check(keys.size() == 4, "keys at 0, 20, 30 and 40");
    for (std::size_t i = 0; i < mdl::kBoneKeyCapacity; ++i)
        model.boneKeys[i].allocated = 0;
    model.boneKeys[keys[1]].allocated = model.boneKeys[keys[3]].allocated = 1;
    Check(key_correction::Begin(&app) == 2, "two selected keys");
    model.boneTable[1].trans[1] += 2;
    model.boneTable[1].rotQuat[0] = .6f, model.boneTable[1].rotQuat[3] = .8f;
    Check(key_correction::Apply(&app) == 2, "two keys changed");
    Near(model.boneKeys[keys[1]].position[0], 1.5f, "other axes stay");
    Near(model.boneKeys[keys[1]].position[1], 2, "moved key");
    Near(model.boneKeys[keys[3]].rotation[0], .6f, "turned key");
    Near(model.boneKeys[keys[0]].position[1], 0, "unselected key");
    Near(model.boneKeys[keys[2]].position[1], 0, "unselected key in between");
    Near(model.boneTable[1].trans[1], 0, "the pose comes from the keys again");
    std::int32_t frame = 0;
    UndoModelEdit(&model, frame);
    Near(model.boneKeys[keys[1]].position[1], 0, "undo the correction");
}

void TestPaste(Fixture& f) {
    auto& app = *f.app;
    // The target: a triangle (0,0,0) (1,1,0) (2,0,0), skinned to root and child.
    auto& target = *app.ModelSlot(7);
    auto& model = *app.ModelSlot(0);
    for (std::uint32_t b = 0; b < target.boneCount; ++b)
        target.boneSelection[b] = 1;
    for (int frame : {0, 10}) {
        target.boneTable[0].trans[0] = static_cast<float>(frame);
        target.boneTable[0].trans[1] = target.boneTable[0].trans[2] = 0;
        RegisterSelectedBoneKeys(&target, frame, 0);
    }
    model.boneOrderTable[0].linkedModel = -1;
    app.CurrentFrame() = 0;
    SeekModelFrame(target, 0, 0);
    SeekModelFrame(model, 0, 0);
    app.SetSelectedModelSlot(0);
    app.CameraMode() = 0;
    model.selectedBone = 0;
    surface_paste::Options options;
    options.target = 7;
    options.distance = .5f;
    const float from[3] = {1, .25f, -10}, to[3] = {1, .25f, 10}, beside[3] = {9, .25f, -10},
                behind[3] = {9, .25f, 10};
    Check(!surface_paste::PasteAlong(&app, options, beside, behind), "nothing beside the model");
    Check(surface_paste::PasteAlong(&app, options, from, to), "paste on the triangle");
    float at[3];
    Pose(app, model);
    WorldOf(model.boneTable[0], at);
    Near(at[0], 1, "pasted x");
    const float side = at[2];
    Check(std::fabs(std::sqrt((at[1] - .25f) * (at[1] - .25f) + side * side) - .5f) < .001f,
          "distance from the surface");
    int frames = 0;
    Check(surface_paste::Bake(&app, 0, 10, [&](int) { return ++frames < 100; }) && frames == 11,
          "bake");
    SeekModelFrame(model, 10, 0);
    Pose(app, model);
    WorldOf(model.boneTable[0], at);
    Near(at[0], 11, "baked position follows");
    int keys = 0;
    for (auto key = model.boneKeys[0].next; key != 0; key = model.boneKeys[key].next)
        ++keys;
    Check(keys >= 10, "a key for every frame");
    std::int32_t frame = 0;
    UndoModelEdit(&model, frame);
    int left = 0;
    for (auto key = model.boneKeys[0].next; key != 0; key = model.boneKeys[key].next)
        ++left;
    Check(left < keys - 5, "one undo takes the baking back");
    options.followCurve = true;
    Check(surface_paste::PasteAlong(&app, options, from, to), "paste with the child bones");
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // keep the progress when something crashes
    try {
        TestStretch();
        std::puts("stretch passed");
        Fixture f(true);
        if (!f.ready)
            return 77;
        TestShift(f.directory);
        std::puts("shift passed");
        TestModelTools(f);
        std::puts("model tools passed");
        TestCameraParent(f);
        std::puts("camera parent passed");
        TestCorrection(f);
        std::puts("correction passed");
        TestPaste(f);
        std::puts("surface paste passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "extras_test: %s\n", error.what());
        return 1;
    }
    return 0;
}
