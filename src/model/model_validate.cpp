// Structural check of PMX / PMD data (see model_validate.hpp). Every read
// mirrors pmx_load.cpp / pmd_load.cpp; keep them in step.
#include "mikudancestudio/model_validate.hpp"

#include <cstring>
#include <vector>

namespace mikudancestudio {
namespace {

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size, ModelDataProblem* problem)
        : data_(data), size_(size), problem_(problem) {}

    bool ok() const { return ok_; }
    bool atEnd() const { return pos_ >= size_; }
    std::size_t remaining() const { return size_ - pos_; }

    void Section(const wchar_t* en, const wchar_t* ja) {
        section_ = en;
        sectionJa_ = ja;
        index_ = -1;
    }
    void Element(std::int64_t index) { index_ = index; }

    bool Fail(const wchar_t* en, const wchar_t* ja) {
        if (ok_ && problem_ != nullptr)
            *problem_ = {section_, sectionJa_, en, ja, index_, pos_};
        ok_ = false;
        return false;
    }
    bool Truncated() {
        return Fail(L"the file ends in the middle of the data", L"データの途中でファイルが終わっています");
    }

    bool Skip(std::uint64_t bytes) {
        if (!ok_)
            return false;
        if (bytes > remaining())
            return Truncated();
        pos_ += static_cast<std::size_t>(bytes);
        return true;
    }
    template <class T>
    T Get() {
        T value{};
        if (ok_ && sizeof(T) <= remaining()) {
            std::memcpy(&value, data_ + pos_, sizeof(T));
            pos_ += sizeof(T);
        } else if (ok_) {
            Truncated();
        }
        return value;
    }

    // Signed index as the loaders read it (any size but 1 and 2 means 4).
    std::int32_t Index(int bytes) {
        if (bytes == 1)
            return Get<std::int8_t>();
        if (bytes == 2)
            return Get<std::int16_t>();
        return Get<std::int32_t>();
    }
    // PMX vertex index: unsigned for 1 and 2 bytes.
    std::int32_t VertexIndex(int bytes) {
        if (bytes == 1)
            return Get<std::uint8_t>();
        if (bytes == 2)
            return Get<std::uint16_t>();
        return Get<std::int32_t>();
    }

    // An element count: not negative, and small enough to fit in what is left.
    bool Count(std::int64_t count, std::uint64_t minimumBytes) {
        if (!ok_)
            return false;
        if (count < 0 || static_cast<std::uint64_t>(count) > remaining() / minimumBytes)
            return Fail(L"impossible element count", L"要素数が不正です");
        return true;
    }
    bool Range(std::int64_t value, std::int64_t low, std::int64_t end) {
        if (!ok_)
            return false;
        if (value < low || value >= end)
            return Fail(L"index out of range", L"番号が範囲外です");
        return true;
    }

    // u32 byte length + UTF-16 text.
    bool Text() {
        const std::uint32_t length = Get<std::uint32_t>();
        if (length == 1) // the loader's buffer would have no terminator
            return Fail(L"bad text length", L"文字列の長さが不正です");
        return Skip(length);
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    ModelDataProblem* problem_;
    const wchar_t* section_ = L"header";
    const wchar_t* sectionJa_ = L"ヘッダー";
    std::int64_t index_ = -1;
    bool ok_ = true;
};

bool ValidatePmx(Reader& r) {
    r.Skip(4); // "PMX "
    const float version = r.Get<float>();
    if (!r.ok())
        return false;
    if (version != 2.0f)
        return true; // the loader explains this one
    r.Skip(1);
    const int encoding = r.Get<std::uint8_t>();
    const int additionalUv = r.Get<std::uint8_t>();
    const int vertexSize = r.Get<std::uint8_t>();
    const int textureSize = r.Get<std::uint8_t>();
    const int materialSize = r.Get<std::uint8_t>();
    const int boneSize = r.Get<std::uint8_t>();
    const int morphSize = r.Get<std::uint8_t>();
    const int rigidSize = r.Get<std::uint8_t>();
    if (!r.ok())
        return false;
    if (encoding != 0)
        return true; // UTF-8: the loader explains this one
    if (additionalUv > 4)
        return r.Fail(L"more than 4 additional UVs", L"追加UVが4を超えています");

    r.Section(L"model information", L"モデル情報");
    for (int i = 0; i < 4; ++i)
        r.Text();

    // Bone indices of the vertices are checked by skinning itself.
    r.Section(L"vertex", L"頂点");
    const std::int32_t vertexCount = r.Get<std::int32_t>();
    r.Count(vertexCount, 0x20 + 1 + 4);
    for (std::int32_t i = 0; r.ok() && i < vertexCount; ++i) {
        r.Element(i);
        r.Skip(0x20 + 16u * additionalUv);
        const int weightType = r.Get<std::uint8_t>();
        const std::uint64_t bone = boneSize == 1 ? 1 : boneSize == 2 ? 2 : 4;
        switch (weightType) {
        case 0: r.Skip(bone); break;
        case 1: r.Skip(2 * bone + 4); break;
        case 2: r.Skip(4 * bone + 16); break;
        case 3: r.Skip(2 * bone + 4 + 36); break;
        default: break; // the loader reads nothing for these
        }
        r.Skip(4); // edge scale
    }

    r.Section(L"face", L"面");
    const std::int32_t indexCount = r.Get<std::int32_t>();
    r.Count(indexCount, vertexSize == 1 ? 1 : vertexSize == 2 ? 2 : 4);
    for (std::int32_t i = 0; r.ok() && i < indexCount; ++i) {
        r.Element(i);
        r.Range(r.VertexIndex(vertexSize), 0, vertexCount);
    }

    r.Section(L"texture", L"テクスチャ");
    const std::int32_t textureCount = r.Get<std::int32_t>();
    r.Count(textureCount, 4);
    for (std::int32_t i = 0; r.ok() && i < textureCount; ++i) {
        r.Element(i);
        const std::int32_t length = r.Get<std::int32_t>();
        if (length == 1)
            r.Fail(L"bad text length", L"文字列の長さが不正です");
        else if (length > 0)
            r.Skip(length);
    }

    r.Section(L"material", L"材質");
    const std::int32_t materialCount = r.Get<std::int32_t>();
    r.Count(materialCount, 4 + 4 + 65);
    std::int64_t faceVertices = 0;
    for (std::int32_t i = 0; r.ok() && i < materialCount; ++i) {
        r.Element(i);
        r.Text();
        r.Text();
        r.Skip(16 + 12 + 4 + 12 + 1 + 16 + 4); // colours, flags, edge
        r.Index(textureSize);                  // texture
        r.Index(textureSize);                  // sphere
        r.Skip(1);                             // sphere mode
        if (r.Get<std::uint8_t>() == 0)        // own toon
            r.Index(textureSize);
        else
            r.Skip(1);
        r.Text(); // memo
        const std::int32_t count = r.Get<std::int32_t>();
        faceVertices += count;
        if (r.ok() && (count < 0 || faceVertices > indexCount))
            r.Fail(L"materials use more faces than the model has", L"材質の面数が面の総数を超えています");
    }

    r.Section(L"bone", L"ボーン");
    const std::int32_t boneCount = r.Get<std::int32_t>();
    r.Count(boneCount, 4 + 4 + 12 + 1 + 4 + 2 + 1);
    if (r.ok() && boneCount < 1)
        r.Fail(L"the model has no bones", L"ボーンがありません");
    for (std::int32_t i = 0; r.ok() && i < boneCount; ++i) {
        r.Element(i);
        r.Text();
        r.Text();
        r.Skip(12);
        r.Range(r.Index(boneSize), -1, boneCount); // parent
        r.Skip(4);                                 // layer
        const std::uint16_t flags = r.Get<std::uint16_t>();
        if (flags & 0x0001) // tail is a bone
            r.Range(r.Index(boneSize), -1, boneCount);
        else
            r.Skip(12);
        if (flags & 0x0300) { // rotation / translation inherit
            r.Range(r.Index(boneSize), -1, boneCount);
            r.Skip(4);
        }
        if (flags & 0x0400) // fixed axis
            r.Skip(12);
        if (flags & 0x0800) // local axes
            r.Skip(24);
        if (flags & 0x2000) // external parent
            r.Skip(4);
        if (flags & 0x0020) { // IK
            r.Range(r.Index(boneSize), 0, boneCount);
            r.Skip(8);
            const std::int32_t links = r.Get<std::int32_t>();
            r.Count(links, 2);
            for (std::int32_t l = 0; r.ok() && l < links; ++l) {
                r.Range(r.Index(boneSize), 0, boneCount);
                if (r.Get<std::uint8_t>() == 1)
                    r.Skip(24);
            }
        }
    }

    r.Section(L"morph", L"モーフ");
    const std::int32_t morphCount = r.Get<std::int32_t>();
    r.Count(morphCount, 4 + 4 + 1 + 1 + 4);
    for (std::int32_t i = 0; r.ok() && i < morphCount; ++i) {
        r.Element(i);
        r.Text();
        r.Text();
        r.Skip(1); // panel
        const int type = r.Get<std::uint8_t>();
        const std::int32_t count = r.Get<std::int32_t>();
        if (!r.ok() || count == 0 || type > 8)
            continue;
        r.Count(count, 1);
        for (std::int32_t o = 0; r.ok() && o < count; ++o) {
            if (type == 0) { // group (negative: the loader warns and uses 0)
                const std::int32_t target = r.Index(morphSize);
                if (target >= 0)
                    r.Range(target, 0, morphCount);
                r.Skip(4);
            } else if (type == 1) { // vertex
                r.Range(r.VertexIndex(vertexSize), 0, vertexCount);
                r.Skip(12);
            } else if (type == 2) { // bone (negative: as group)
                const std::int32_t target = r.Index(boneSize);
                if (target >= 0)
                    r.Range(target, 0, boneCount);
                r.Skip(28);
            } else if (type <= 7) { // UV and additional UV
                r.Range(r.VertexIndex(vertexSize), 0, vertexCount);
                r.Skip(16);
            } else { // material (-1: all)
                r.Range(r.Index(materialSize), -1, materialCount);
                r.Skip(1 + 28 * 4);
            }
        }
    }

    // The loader drops display-frame entries that point nowhere.
    r.Section(L"display frame", L"表示枠");
    const std::uint32_t frameCount = r.Get<std::uint32_t>();
    r.Count(frameCount, 4 + 4 + 1 + 4);
    for (std::uint32_t f = 0; r.ok() && f < frameCount; ++f) {
        r.Element(f);
        r.Text();
        r.Text();
        r.Skip(1);
        const std::int32_t count = r.Get<std::int32_t>();
        if (count <= 0)
            continue;
        r.Count(count, 2);
        for (std::int32_t e = 0; r.ok() && e < count; ++e)
            r.Index(r.Get<std::uint8_t>() ? morphSize : boneSize);
    }

    r.Section(L"rigid body", L"剛体");
    if (r.ok() && r.atEnd())
        return true;
    const std::int32_t rigidCount = r.Get<std::int32_t>();
    r.Count(rigidCount, 4 + 4 + 1 + 61);
    for (std::int32_t i = 0; r.ok() && i < rigidCount; ++i) {
        r.Element(i);
        r.Text();
        r.Text();
        const std::int32_t bone = r.Index(boneSize); // negative: not attached
        if (bone >= 0)
            r.Range(bone, 0, boneCount);
        r.Skip(1 + 2 + 1 + 36 + 20 + 1);
    }
    if (!r.ok() || rigidCount <= 0)
        return r.ok();

    r.Section(L"joint", L"ジョイント");
    if (r.atEnd())
        return true;
    const std::int32_t jointCount = r.Get<std::int32_t>();
    r.Count(jointCount, 4 + 4 + 1 + 2 + 96);
    for (std::int32_t i = 0; r.ok() && i < jointCount; ++i) {
        r.Element(i);
        r.Text();
        r.Text();
        r.Skip(1);
        r.Range(r.Index(rigidSize), 0, rigidCount);
        r.Range(r.Index(rigidSize), 0, rigidCount);
        r.Skip(96);
    }
    return r.ok();
}

bool ValidatePmd(Reader& r) {
    r.Skip(3 + 4 + 20 + 256); // magic, version, name, comment

    r.Section(L"vertex", L"頂点");
    const std::uint32_t vertexCount = r.Get<std::uint32_t>();
    r.Count(vertexCount, 38);
    r.Skip(38ull * vertexCount);

    r.Section(L"face", L"面");
    const std::uint32_t indexCount = r.Get<std::uint32_t>();
    r.Count(indexCount, 2);
    for (std::uint32_t i = 0; r.ok() && i < indexCount; ++i) {
        r.Element(i);
        r.Range(r.Get<std::uint16_t>(), 0, vertexCount);
    }

    r.Section(L"material", L"材質");
    const std::uint32_t materialCount = r.Get<std::uint32_t>();
    r.Count(materialCount, 70);
    std::uint64_t faceVertices = 0;
    for (std::uint32_t i = 0; r.ok() && i < materialCount; ++i) {
        r.Element(i);
        r.Skip(46);
        faceVertices += r.Get<std::uint32_t>();
        if (r.ok() && faceVertices > indexCount)
            r.Fail(L"materials use more faces than the model has", L"材質の面数が面の総数を超えています");
        r.Skip(20);
    }

    r.Section(L"bone", L"ボーン");
    const std::int32_t boneCount = r.Get<std::uint16_t>();
    r.Count(boneCount, 39);
    if (r.ok() && boneCount < 1)
        r.Fail(L"the model has no bones", L"ボーンがありません");
    for (std::int32_t i = 0; r.ok() && i < boneCount; ++i) {
        r.Element(i);
        r.Skip(20);
        const std::int32_t parent = r.Get<std::int16_t>();
        if (parent >= 0)
            r.Range(parent, 0, boneCount);
        const std::int32_t tail = r.Get<std::int16_t>();
        if (tail >= 0)
            r.Range(tail, 0, boneCount);
        r.Skip(1);
        const std::int32_t ikParent = r.Get<std::int16_t>();
        if (ikParent >= 0)
            r.Range(ikParent, 0, boneCount);
        r.Skip(12);
    }

    r.Section(L"IK", L"IK");
    const std::uint32_t ikCount = r.Get<std::uint16_t>();
    for (std::uint32_t i = 0; r.ok() && i < ikCount; ++i) {
        r.Element(i);
        r.Range(r.Get<std::uint16_t>(), 0, boneCount);
        r.Range(r.Get<std::uint16_t>(), 0, boneCount);
        const int links = r.Get<std::uint8_t>();
        r.Skip(6);
        for (int l = 0; r.ok() && l < links; ++l)
            r.Range(r.Get<std::uint16_t>(), 0, boneCount);
    }

    r.Section(L"morph", L"モーフ");
    const std::uint32_t morphCount = r.Get<std::uint16_t>();
    std::uint32_t baseCount = 0;
    for (std::uint32_t i = 0; r.ok() && i < morphCount; ++i) {
        r.Element(i);
        r.Skip(20);
        const std::uint32_t count = r.Get<std::uint32_t>();
        r.Skip(1);
        r.Count(count, 16);
        if (i == 0)
            baseCount = count;
        for (std::uint32_t o = 0; r.ok() && o < count; ++o) {
            // morph 0 lists vertices; the others list entries of morph 0
            r.Range(r.Get<std::uint32_t>(), 0, i == 0 ? vertexCount : baseCount);
            r.Skip(12);
        }
    }

    r.Section(L"display list", L"表示枠");
    const std::uint32_t facialCount = r.Get<std::uint8_t>();
    for (std::uint32_t i = 0; r.ok() && i < facialCount; ++i) {
        r.Element(i);
        r.Range(r.Get<std::uint16_t>(), 0, morphCount);
    }
    r.Element(-1);
    const std::uint32_t frameCount = r.Get<std::uint8_t>();
    if (r.ok() && frameCount > 252) // the loader adds up to 3 in a byte
        r.Fail(L"impossible element count", L"要素数が不正です");
    r.Skip(50ull * frameCount);
    const std::uint32_t entryCount = r.Get<std::uint32_t>();
    r.Count(entryCount, 3);
    for (std::uint32_t i = 0; r.ok() && i < entryCount; ++i) {
        r.Element(i);
        r.Range(r.Get<std::uint16_t>(), 0, boneCount);
        r.Skip(1);
    }

    // Everything from here on is optional in old files.
    if (!r.ok() || r.atEnd())
        return r.ok();
    r.Section(L"English names", L"英語名");
    if (r.Get<std::uint8_t>() != 0) {
        r.Skip(20 + 256);
        r.Skip(20ull * boneCount);
        r.Skip(20ull * (morphCount > 0 ? morphCount - 1 : 0));
        r.Skip(50ull * frameCount);
    }
    if (!r.ok() || r.atEnd())
        return r.ok();
    r.Section(L"toon list", L"トゥーン");
    r.Skip(1000);

    if (!r.ok() || r.atEnd())
        return r.ok();
    r.Section(L"rigid body", L"剛体");
    const std::uint32_t rigidCount = r.Get<std::uint32_t>();
    r.Count(rigidCount, 83);
    for (std::uint32_t i = 0; r.ok() && i < rigidCount; ++i) {
        r.Element(i);
        r.Skip(20);
        const std::int32_t bone = r.Get<std::int16_t>(); // negative: not attached
        if (bone >= 0)
            r.Range(bone, 0, boneCount);
        r.Skip(61);
    }

    if (!r.ok() || r.atEnd())
        return r.ok();
    r.Section(L"joint", L"ジョイント");
    const std::uint32_t jointCount = r.Get<std::uint32_t>();
    r.Count(jointCount, 124);
    for (std::uint32_t i = 0; r.ok() && i < jointCount; ++i) {
        r.Element(i);
        r.Skip(20);
        r.Range(r.Get<std::uint32_t>(), 0, rigidCount);
        r.Range(r.Get<std::uint32_t>(), 0, rigidCount);
        r.Skip(96);
    }
    return r.ok();
}

} // namespace

bool ValidateModelData(const std::uint8_t* data, std::size_t size, ModelDataProblem* problem) {
    Reader r(data, size, problem);
    if (size >= 3 && std::memcmp(data, "PMX", 3) == 0)
        return ValidatePmx(r) && r.ok();
    if (size >= 3 && std::memcmp(data, "Pmd", 3) == 0)
        return ValidatePmd(r) && r.ok();
    return true; // "not a model" is the loader's message
}

} // namespace mikudancestudio
