// ValidateModelData accepts well formed PMX / PMD data and rejects data the
// loaders would crash on. No window, device or Windows headers needed.
#include "mikudancestudio/model_validate.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using mikudancestudio::ModelDataProblem;
using mikudancestudio::ValidateModelData;

namespace {

struct Bytes {
    std::vector<std::uint8_t> data;
    template <class T>
    std::size_t Put(T value) {
        const std::size_t at = data.size();
        data.resize(at + sizeof(T));
        std::memcpy(data.data() + at, &value, sizeof(T));
        return at;
    }
    void Zero(std::size_t n) { data.resize(data.size() + n, 0); }
    void I32(std::int32_t v) { Put(v); }
    void U8(int v) { Put(static_cast<std::uint8_t>(v)); }
    void U16(int v) { Put(static_cast<std::uint16_t>(v)); }
};

// Offsets of the values the cases below corrupt.
struct Marks {
    std::size_t vertexCount, face, boneParent, ikTarget, morphVertex, jointRigid, textLength;
    std::size_t rigidStart, jointStart;
};

std::vector<std::uint8_t> MakePmx(Marks* m) {
    Bytes b;
    b.data = {'P', 'M', 'X', ' '};
    b.Put(2.0f);
    b.U8(8);
    for (int v : {0, 0, 2, 1, 1, 2, 1, 1}) // encoding, addl UV, index sizes
        b.U8(v);
    m->textLength = b.data.size();
    for (int i = 0; i < 4; ++i)
        b.I32(0);
    m->vertexCount = b.data.size();
    b.I32(3);
    for (int i = 0; i < 3; ++i) {
        b.Zero(32);
        b.U8(0);  // BDEF1
        b.U16(0); // bone
        b.Put(1.0f);
    }
    b.I32(3);
    m->face = b.data.size();
    for (int i = 0; i < 3; ++i)
        b.U16(i);
    b.I32(0); // textures
    b.I32(1); // material
    b.I32(0);
    b.I32(0);
    b.Zero(65);
    b.U8(0xFF); // texture
    b.U8(0xFF); // sphere
    b.U8(0);    // sphere mode
    b.U8(1);    // shared toon
    b.U8(0);
    b.I32(0); // memo
    b.I32(3); // face vertices
    b.I32(1); // bone (IK, pointing at itself)
    b.I32(0);
    b.I32(0);
    b.Zero(12);
    m->boneParent = b.Put<std::int16_t>(-1);
    b.I32(0);
    b.U16(0x0021); // tail is a bone, IK
    b.U16(0xFFFF); // tail
    m->ikTarget = b.Put<std::int16_t>(0);
    b.I32(1);
    b.Put(0.5f);
    b.I32(1); // one link
    b.U16(0);
    b.U8(0);
    b.I32(1); // vertex morph
    b.I32(0);
    b.I32(0);
    b.U8(1);
    b.U8(1);
    b.I32(1);
    m->morphVertex = b.Put<std::uint16_t>(2);
    b.Zero(12);
    b.I32(2); // display frames
    for (int f = 0; f < 2; ++f) {
        b.I32(0);
        b.I32(0);
        b.U8(1);
        b.I32(1);
        b.U8(f); // bone, then morph
        if (f)
            b.U8(0);
        else
            b.U16(0);
    }
    m->rigidStart = b.data.size();
    b.I32(1);
    b.I32(0);
    b.I32(0);
    b.U16(0);
    b.Zero(61);
    m->jointStart = b.data.size();
    b.I32(1);
    b.I32(0);
    b.I32(0);
    b.U8(0);
    m->jointRigid = b.data.size();
    b.U8(0);
    b.U8(0);
    b.Zero(96);
    return b.data;
}

struct PmdMarks {
    std::size_t face, english, toon, rigid, joint, morphEntry;
};

std::vector<std::uint8_t> MakePmd(PmdMarks* m) {
    Bytes b;
    b.data = {'P', 'm', 'd'};
    b.Put(1.0f);
    b.Zero(20 + 256);
    b.I32(3);
    b.Zero(3 * 38);
    b.I32(3);
    m->face = b.data.size();
    for (int i = 0; i < 3; ++i)
        b.U16(i);
    b.I32(1); // material
    b.Zero(46);
    b.I32(3);
    b.Zero(20);
    b.U16(1); // bone
    b.Zero(20);
    b.U16(0xFFFF);
    b.U16(0);
    b.U8(0);
    b.U16(0);
    b.Zero(12);
    b.U16(1); // IK
    b.U16(0);
    b.U16(0);
    b.U8(1);
    b.Zero(6);
    b.U16(0);
    b.U16(2); // morphs: base + one
    for (int i = 0; i < 2; ++i) {
        b.Zero(20);
        b.I32(1);
        b.U8(i);
        if (i)
            m->morphEntry = b.Put<std::uint32_t>(0);
        else
            b.I32(1);
        b.Zero(12);
    }
    b.U8(1); // facial list
    b.U16(1);
    b.U8(1); // bone groups
    b.Zero(50);
    b.I32(1);
    b.U16(0);
    b.U8(0);
    m->english = b.data.size();
    b.U8(1);
    b.Zero(20 + 256 + 20 + 20 + 50);
    m->toon = b.data.size();
    b.Zero(1000);
    m->rigid = b.data.size();
    b.I32(1);
    b.Zero(20);
    b.U16(0);
    b.Zero(61);
    m->joint = b.data.size();
    b.I32(1);
    b.Zero(20);
    b.I32(0);
    b.I32(0);
    b.Zero(96);
    return b.data;
}

int failures = 0;

void Expect(const std::string& name, const std::vector<std::uint8_t>& data, bool valid) {
    // Copy to an exact-size allocation so a read past the end is visible to
    // memory checkers.
    const std::vector<std::uint8_t> exact(data.begin(), data.end());
    ModelDataProblem problem;
    const bool got = ValidateModelData(exact.data(), exact.size(), &problem);
    if (got == valid)
        return;
    ++failures;
    std::printf("FAIL %s: expected %s (offset %zu, element %lld)\n", name.c_str(),
                valid ? "valid" : "broken", problem.offset,
                static_cast<long long>(problem.index));
}

template <class T>
std::vector<std::uint8_t> With(std::vector<std::uint8_t> data, std::size_t at, T value) {
    std::memcpy(data.data() + at, &value, sizeof(T));
    return data;
}

// Cutting the file anywhere is an error, except where an optional part starts.
void Truncations(const char* name, const std::vector<std::uint8_t>& data,
                 const std::vector<std::size_t>& optional) {
    for (std::size_t n = 3; n < data.size(); ++n) {
        bool boundary = false;
        for (std::size_t at : optional)
            boundary = boundary || at == n;
        Expect(std::string(name) + " cut at " + std::to_string(n),
               {data.begin(), data.begin() + static_cast<std::ptrdiff_t>(n)}, boundary);
    }
}

// Any single damaged byte must be judged without reading out of bounds.
void Damage(const std::vector<std::uint8_t>& data) {
    for (std::size_t at = 0; at < data.size(); ++at)
        for (int value : {0x00, 0x01, 0x05, 0x7F, 0x80, 0xFF}) {
            auto copy = data;
            copy[at] = static_cast<std::uint8_t>(value);
            ModelDataProblem problem;
            ValidateModelData(copy.data(), copy.size(), &problem);
        }
}

} // namespace

int main(int argc, char** argv) {
    // model_validate_test <files...> prints the verdict for real models.
    if (argc > 1) {
        for (int i = 1; i < argc; ++i) {
            std::FILE* f = std::fopen(argv[i], "rb");
            if (f == nullptr)
                return 2;
            std::vector<std::uint8_t> data;
            for (int c; (c = std::fgetc(f)) != EOF;)
                data.push_back(static_cast<std::uint8_t>(c));
            std::fclose(f);
            ModelDataProblem problem;
            const bool valid = ValidateModelData(data.data(), data.size(), &problem);
            std::printf("%s: %s", argv[i], valid ? "ok\n" : "broken");
            if (!valid)
                std::printf(" (%ls, element %lld, offset %zu)\n", problem.section,
                            static_cast<long long>(problem.index), problem.offset);
            failures += valid ? 0 : 1;
        }
        return failures != 0;
    }

    Marks m{};
    const auto pmx = MakePmx(&m);
    Expect("pmx", pmx, true);
    Expect("pmx huge vertex count", With<std::int32_t>(pmx, m.vertexCount, 0x7FFFFFF0), false);
    Expect("pmx negative vertex count", With<std::int32_t>(pmx, m.vertexCount, -1), false);
    Expect("pmx face index", With<std::uint16_t>(pmx, m.face, 3), false);
    Expect("pmx bone parent", With<std::int16_t>(pmx, m.boneParent, 1), false);
    Expect("pmx IK target", With<std::int16_t>(pmx, m.ikTarget, -1), false);
    Expect("pmx morph vertex", With<std::uint16_t>(pmx, m.morphVertex, 500), false);
    Expect("pmx joint body", With<std::int8_t>(pmx, m.jointRigid, 4), false);
    Expect("pmx text length", With<std::int32_t>(pmx, m.textLength, -1), false);
    Truncations("pmx", pmx, {m.rigidStart, m.jointStart});
    Damage(pmx);

    PmdMarks d{};
    const auto pmd = MakePmd(&d);
    Expect("pmd", pmd, true);
    Expect("pmd face index", With<std::uint16_t>(pmd, d.face, 9), false);
    Expect("pmd morph entry", With<std::uint32_t>(pmd, d.morphEntry, 1), false);
    Truncations("pmd", pmd, {d.english, d.toon, d.rigid, d.joint});
    Damage(pmd);

    Expect("not a model", {'a', 'b', 'c', 'd'}, true);
    std::printf(failures ? "model_validate: %d failure(s)\n" : "model_validate: PASS\n", failures);
    return failures != 0;
}
