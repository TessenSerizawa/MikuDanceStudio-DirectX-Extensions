// Transparent-material sort: which materials are transparent, how far away they
// are, and the order the model pass draws them in.  See draw_order_settings.hpp.
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>

#include "draw_order_settings.hpp"
#include "draw_order_sort.hpp"
#include "mikudancestudio/accessory_layout.hpp"
#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/draw_order.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace {

constexpr std::size_t kSamples = 64;             // vertices followed per material
constexpr std::uint32_t kAlphaTriangles = 20000; // looked at per material

struct ModelOrder {
    // What the entry was made for; the memory of a deleted model is reused.
    const IDirect3DVertexBuffer9* buffer = nullptr;
    std::wstring path;
    DrawOrderSettings settings;
    bool analysed = false;
    std::vector<bool> translucentTexture;
    std::vector<std::vector<std::uint32_t>> samples;
};

std::unordered_map<const mdl::ModelRecord*, ModelOrder> g_orders;

std::wstring ModelPath(const mdl::ModelRecord* model) {
    return std::wstring(model->path, wcsnlen(model->path, 256));
}

DrawOrderSettings Load(const std::wstring& modelPath) {
    DrawOrderSettings settings;
    FILE* file = nullptr;
    if (modelPath.empty() || _wfopen_s(&file, (modelPath + L".draworder").c_str(), L"rb") != 0 || file == nullptr)
        return settings;
    char line[128];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        char* equals = std::strchr(line, '=');
        if (line[0] == '#' || equals == nullptr)
            continue;
        const std::string key(line, equals);
        const char* value = equals + 1;
        if (key == "sort")
            settings.sort = std::atoi(value) != 0;
        else if (key.compare(0, 9, "material.") == 0 && std::strncmp(value, "fixed", 5) == 0)
            settings.materials[std::atoi(key.c_str() + 9)] = MaterialRule::Fixed;
        else if (key.compare(0, 9, "material.") == 0 && std::strncmp(value, "transparent", 11) == 0)
            settings.materials[std::atoi(key.c_str() + 9)] = MaterialRule::Transparent;
    }
    std::fclose(file);
    return settings;
}

ModelOrder& OrderOf(const mdl::ModelRecord* model) {
    ModelOrder& order = g_orders[model];
    if (order.buffer != model->vertexBuffer || order.path.compare(0, std::wstring::npos, model->path,
                                                                  wcsnlen(model->path, 256)) != 0) {
        order = ModelOrder();
        order.buffer = model->vertexBuffer;
        order.path = ModelPath(model);
        order.settings = Load(order.path);
    }
    return order;
}

void ForgetDeletedModels(MMDApp* app) {
    if (g_orders.size() <= 2 * static_cast<std::size_t>(kModelSlotCount))
        return;
    for (auto i = g_orders.begin(); i != g_orders.end();) {
        bool there = false;
        for (int slot = 0; slot < kModelSlotCount && !there; ++slot)
            there = app->ModelSlot(slot) == i->first;
        i = there ? std::next(i) : g_orders.erase(i);
    }
}

bool Sortable(const mdl::ModelRecord* model) {
    // Additive models look the same in any order.
    return model->loadComplete != 0 && model->postLoadFlag2 == 0 && model->materials != nullptr &&
           model->indices != nullptr && model->boneTable != nullptr &&
           (model->physicsMode == 2 ? model->pmxVertices != nullptr : model->rawVertices != nullptr);
}

bool SphereFile(const wchar_t* path) {
    const wchar_t* dot = wcsrchr(path, L'.');
    return dot != nullptr && (_wcsicmp(dot, L".sph") == 0 || _wcsicmp(dot, L".spa") == 0);
}

IDirect3DTexture9* CachedTexture(D3DRenderer* renderer, const wchar_t* path) {
    for (int i = 0; i < 10000 && renderer->resourcePool[i].heapBuffer != nullptr; ++i)
        if (wcscmp(static_cast<const wchar_t*>(renderer->resourcePool[i].heapBuffer), path) == 0)
            return reinterpret_cast<IDirect3DTexture9*>(renderer->resourcePool[i].comObject);
    return nullptr;
}

// Reads the texture where the material's triangles use it: an atlas holds
// transparent parts that belong to other materials.
// corners(triangle, p, uv) gives the three corners, or false.
template <class Corners>
bool TranslucentTexture(IDirect3DTexture9* texture, std::uint32_t triangles, const Corners& corners) {
    D3DSURFACE_DESC desc{};
    D3DLOCKED_RECT rect{};
    if (texture == nullptr || FAILED(texture->GetLevelDesc(0, &desc)) || desc.Format != D3DFMT_A8R8G8B8 ||
        desc.Width == 0 || desc.Height == 0 || FAILED(texture->LockRect(0, &rect, nullptr, D3DLOCK_READONLY)))
        return false;
    const auto alphaAt = [&](float u, float v) {
        u -= std::floor(u);
        v -= std::floor(v);
        if (!(u >= 0 && u <= 1 && v >= 0 && v <= 1)) // not a number
            return 255u;
        const UINT x = (std::min)(static_cast<UINT>(u * desc.Width), desc.Width - 1);
        const UINT y = (std::min)(static_cast<UINT>(v * desc.Height), desc.Height - 1);
        return static_cast<unsigned>(static_cast<const unsigned char*>(rect.pBits)[std::size_t(y) * rect.Pitch + x * 4 + 3]);
    };
    draw_order::AlphaCoverage coverage;
    const std::uint32_t step = triangles / kAlphaTriangles + 1;
    for (std::uint32_t t = 0; t < triangles; t += step) {
        const float* p[3];
        const float* uv[3];
        if (!corners(t, p, uv))
            continue;
        double a[3], b[3];
        for (int c = 0; c < 3; ++c) {
            a[c] = double(p[1][c]) - p[0][c];
            b[c] = double(p[2][c]) - p[0][c];
        }
        const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
        const double area = std::sqrt(x * x + y * y + z * z);
        if (!(area > 0) || !std::isfinite(area))
            continue;
        // The centre, and towards each corner.
        static const float kPoints[4][3] = {{1 / 3.0f, 1 / 3.0f, 1 / 3.0f}, {0.7f, 0.15f, 0.15f}, {0.15f, 0.7f, 0.15f}, {0.15f, 0.15f, 0.7f}};
        for (const auto& w : kPoints)
            coverage.Add(alphaAt(uv[0][0] * w[0] + uv[1][0] * w[1] + uv[2][0] * w[2],
                                 uv[0][1] * w[0] + uv[1][1] * w[1] + uv[2][1] * w[2]),
                         area);
    }
    texture->UnlockRect(0);
    return coverage.Translucent();
}

bool TranslucentTexture(IDirect3DTexture9* texture, const mdl::ModelRecord& model, std::uint32_t first,
                        std::uint32_t count) {
    return TranslucentTexture(texture, count / 3, [&](std::uint32_t t, const float** p, const float** uv) {
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t vertex = static_cast<std::uint32_t>(model.indices[first + t * 3 + k]);
            if (vertex >= model.vertexCount)
                return false;
            p[k] = model.physicsMode == 2 ? model.pmxVertices[vertex].position : model.rawVertices[vertex].position;
            uv[k] = model.physicsMode == 2 ? model.pmxVertices[vertex].uv : model.rawVertices[vertex].uv;
        }
        return true;
    });
}

void Analyse(D3DRenderer* renderer, const mdl::ModelRecord& model, ModelOrder* order) {
    if (order->analysed)
        return;
    order->analysed = true;
    order->translucentTexture.assign(model.materialCount, false);
    order->samples.assign(model.materialCount, {});
    std::uint32_t first = 0;
    for (std::uint32_t i = 0; i < model.materialCount; ++i) {
        const mdl::ModelMaterialRecord& material = model.materials[i];
        const std::uint32_t count = static_cast<std::uint32_t>(material.faceVertexCount);
        if (count > model.indexCount || first > model.indexCount - count)
            break; // the loader checks this
        if (material.texturePath[0] != L'\0' && !SphereFile(material.texturePath))
            order->translucentTexture[i] =
                TranslucentTexture(CachedTexture(renderer, material.texturePath), model, first, count);
        const std::size_t samples = (std::min)(kSamples, static_cast<std::size_t>(count));
        for (std::size_t s = 0; s < samples; ++s) {
            const std::uint32_t vertex = static_cast<std::uint32_t>(model.indices[first + s * count / samples]);
            if (vertex < model.vertexCount)
                order->samples[i].push_back(vertex);
        }
        first += count;
    }
}

bool Transparent(const mdl::ModelRecord& model, const ModelOrder& order, std::uint32_t material) {
    switch (order.settings.Rule(static_cast<int>(material))) {
    case MaterialRule::Fixed:
        return false;
    case MaterialRule::Transparent:
        return true;
    default:
        break;
    }
    // Follows material morphs.  0.98 is MMD's "opaque, but casts no shadow".
    return model.materials[material].diffuse[3] < 0.98f || order.translucentTexture[material];
}

float Depth(const mdl::ModelRecord& model, const std::vector<std::uint32_t>& samples, const D3DMATRIX& world,
            const D3DMATRIX& view) {
    static std::vector<float> positions, depths;
    positions.resize(samples.size() * 3);
    depths.clear();
    if (!SkinModelPositions(model, samples.data(), samples.size(), positions.data()))
        return 0.0f;
    float axis[4]; // third column of world * view
    for (int r = 0; r < 4; ++r)
        axis[r] = world.m[r][0] * view.m[0][2] + world.m[r][1] * view.m[1][2] + world.m[r][2] * view.m[2][2] +
                  world.m[r][3] * view.m[3][2];
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const float* p = &positions[i * 3];
        const float depth = p[0] * axis[0] + p[1] * axis[1] + p[2] * axis[2] + axis[3];
        if (std::isfinite(depth))
            depths.push_back(depth);
    }
    return draw_order::RepresentativeDepth(depths);
}

} // namespace

const DrawOrderSettings& DrawOrderOf(const mdl::ModelRecord* model) {
    return OrderOf(model).settings;
}

void SetDrawOrder(const mdl::ModelRecord* model, const DrawOrderSettings& settings) {
    OrderOf(model).settings = settings;
}

bool SaveDrawOrder(const mdl::ModelRecord* model, const DrawOrderSettings& settings) {
    const std::wstring path = ModelPath(model) + L".draworder";
    if (settings.Default())
        return DeleteFileW(path.c_str()) != 0 || GetLastError() == ERROR_FILE_NOT_FOUND;
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr)
        return false;
    std::fprintf(file, "# MikuDanceStudio transparent draw order\r\nsort=%d\r\n", settings.sort ? 1 : 0);
    for (const auto& material : settings.materials)
        std::fprintf(file, "material.%d=%s\r\n", material.first,
                     material.second == MaterialRule::Fixed ? "fixed" : "transparent");
    return std::fclose(file) == 0;
}

std::vector<bool> TransparentMaterials(D3DRenderer* renderer, const mdl::ModelRecord* model) {
    std::vector<bool> result(model->materialCount, false);
    if (!Sortable(model))
        return result;
    ModelOrder& order = OrderOf(model);
    Analyse(renderer, *model, &order);
    for (std::uint32_t i = 0; i < model->materialCount; ++i)
        result[i] = Transparent(*model, order, i);
    return result;
}

float TranslucentShare(D3DRenderer* renderer, const mdl::ModelRecord* model) {
    const std::vector<bool> transparent = TransparentMaterials(renderer, model);
    double all = 0, seeThrough = 0;
    for (std::uint32_t i = 0; model->materials != nullptr && i < model->materialCount; ++i) {
        if (model->materials[i].diffuse[3] <= 0.0f)
            continue; // a part that is shown by a morph
        const double count = static_cast<double>(model->materials[i].faceVertexCount);
        all += count;
        if (transparent[i])
            seeThrough += count;
    }
    return all > 0 ? static_cast<float>(seeThrough / all) : 0.0f;
}

float TranslucentShare(D3DRenderer* renderer, const mdl::AccessoryRecord* accessory, const AccessoryMesh& mesh) {
    if (accessory->opacity < 0.98f)
        return 1.0f;
    double seeThrough = 0;
    for (std::uint32_t i = 0; i < accessory->materialCount; ++i) {
        std::vector<std::uint32_t> triangles;
        for (std::uint32_t t = 0; t < mesh.materials.size(); ++t)
            if (mesh.materials[t] == i)
                triangles.push_back(t);
        bool translucent = accessory->materials[i].Diffuse.a < 0.98f;
        // Texture types: 0 plain, 1 / 2 sphere, 3 screen, 4 / 5 plain and sphere.
        const std::uint8_t type = accessory->textureTypes[i];
        if (!translucent && (type == 0 || type >= 4) && accessory->texturePaths[i].primary[0] != L'\0')
            translucent = TranslucentTexture(
                CachedTexture(renderer, accessory->texturePaths[i].primary), static_cast<std::uint32_t>(triangles.size()),
                [&](std::uint32_t t, const float** p, const float** uv) {
                    for (int k = 0; k < 3; ++k) {
                        const std::uint32_t vertex = mesh.indices[triangles[t] * 3 + k];
                        if (vertex >= mesh.vertices.size())
                            return false;
                        p[k] = mesh.vertices[vertex].position;
                        uv[k] = mesh.vertices[vertex].uv;
                    }
                    return true;
                });
        if (translucent)
            seeThrough += static_cast<double>(triangles.size());
    }
    return mesh.materials.empty() ? 0.0f : static_cast<float>(seeThrough / static_cast<double>(mesh.materials.size()));
}

std::vector<MaterialRun> PlanMaterialRuns(MMDApp* app, IDirect3DDevice9* device) {
    using Key = std::pair<mdl::ModelRecord*, std::uint32_t>;
    std::vector<MaterialRun> runs;
    std::vector<Key> transparent;
    for (int place = 0; place < kModelSlotCount; ++place) {
        mdl::ModelRecord* model = nullptr;
        for (int slot = 0; slot < kModelSlotCount && model == nullptr; ++slot)
            if (mdl::ModelRecord* candidate = app->ModelSlot(slot);
                candidate != nullptr && candidate->comboSelIndex == place)
                model = candidate; // the first one, as the original does
        if (model == nullptr)
            continue;
        MaterialRun run{model, true, {}};
        if (ModelOrder& order = OrderOf(model); order.settings.sort && Sortable(model)) {
            run.all = false;
            Analyse(app->Renderer(), *model, &order);
            for (std::uint32_t i = 0; i < model->materialCount; ++i) {
                if (Transparent(*model, order, i))
                    transparent.emplace_back(model, i);
                else
                    run.materials.push_back(i);
            }
        }
        if (run.all || !run.materials.empty())
            runs.push_back(std::move(run));
    }
    ForgetDeletedModels(app);
    if (transparent.empty())
        return runs;

    D3DMATRIX world{}, view{};
    device->GetTransform(D3DTS_WORLD, &world);
    device->GetTransform(D3DTS_VIEW, &view);
    std::vector<draw_order::Item> items;
    for (const Key& key : transparent)
        items.push_back({Depth(*key.first, OrderOf(key.first).samples[key.second], world, view),
                         static_cast<std::uint32_t>(items.size())});
    // The order of the last frame, while the same materials are transparent.
    static std::vector<Key> lastKeys;
    static std::vector<std::uint32_t> lastOrder;
    if (lastKeys != transparent || !draw_order::StillGood(items, lastOrder)) {
        lastOrder = draw_order::BackToFront(items);
        lastKeys = transparent;
    }
    for (const std::uint32_t index : lastOrder) {
        const Key& key = transparent[index];
        if (runs.empty() || runs.back().all || runs.back().model != key.first)
            runs.push_back({key.first, false, {}});
        runs.back().materials.push_back(key.second);
    }
    return runs;
}

} // namespace mikudancestudio
