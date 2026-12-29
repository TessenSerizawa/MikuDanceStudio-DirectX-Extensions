// MikuDanceStudio のプラグインの見本（docs/PLUGINS.md）。UTF-8 で保存すること。
//
//   構図ガイド      画面に三分割線を重ねる（描画コールバックの例）
//   キーをなめらかに 選択中のボーンのキーを、前後のキーと平均する（キー編集の例。元に戻せる）
//   モデルの情報    選択中のモデルの内容を表示する（読み取りの例）
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <cmath>
#include <string>
#include <vector>

#include "mikudancestudio/plugin/mds_plugin.h"

namespace {

enum Command { kGuide = 1, kSmooth, kInfo };

const MdsHost* g_host = nullptr;
bool g_guide = false;

const wchar_t* Text(const wchar_t* japanese, const wchar_t* english) {
    return g_host->english(g_host) ? english : japanese;
}

void Message(const std::wstring& text) {
    MessageBoxW(static_cast<HWND>(g_host->window(g_host)), text.c_str(), Text(L"構図とキーの道具", L"Composition tools"),
                MB_OK | MB_ICONINFORMATION);
}

// ---- 描画 --------------------------------------------------------------------

void MDS_CALL Render(void*, const MdsRender* info) {
    if (!g_guide || info->recording) // 動画や画像には写さない
        return;
    auto* device = static_cast<IDirect3DDevice9*>(info->device);
    // 呼ばれた時点の設定は決まっていないので、使うものはすべて指定する。後で元に戻す必要はない。
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    device->SetTexture(0, nullptr);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);

    struct Vertex {
        float x, y, z, w;
        DWORD color;
    };
    const float left = static_cast<float>(info->left), top = static_cast<float>(info->top);
    const float right = static_cast<float>(info->right), bottom = static_cast<float>(info->bottom);
    std::vector<Vertex> lines;
    // 明るい背景でも暗い背景でも見えるように、黒と白の線を 1 ピクセルずらして引く
    for (int pass = 0; pass < 2; ++pass) {
        const DWORD color = pass == 0 ? D3DCOLOR_ARGB(140, 0, 0, 0) : D3DCOLOR_ARGB(200, 255, 255, 255);
        const float shift = pass == 0 ? 1.0f : 0.0f;
        for (int i = 1; i <= 2; ++i) {
            const float x = std::floor(left + (right - left) * i / 3) + shift;
            const float y = std::floor(top + (bottom - top) * i / 3) + shift;
            lines.push_back({x, top, 0, 1, color});
            lines.push_back({x, bottom, 0, 1, color});
            lines.push_back({left, y, 0, 1, color});
            lines.push_back({right, y, 0, 1, color});
        }
    }
    device->DrawPrimitiveUP(D3DPT_LINELIST, static_cast<UINT>(lines.size() / 2), lines.data(), sizeof(Vertex));
}

// ---- キーの編集 ----------------------------------------------------------------

// 前後のキーと 1:2:1 で平均する。最初と最後のキーは変えない。
void Smooth() {
    const int slot = g_host->selected_model(g_host);
    MdsModelInfo model{sizeof(model)};
    if (slot < 0 || g_host->model_info(g_host, slot, &model) != MDS_OK) {
        Message(Text(L"モデルを選択してください。", L"Select a model first."));
        return;
    }
    std::vector<MdsBoneKey> changed;
    for (int bone = 0; bone < model.bone_count; ++bone) {
        MdsBoneInfo info{sizeof(info)};
        if (g_host->bone_info(g_host, slot, bone, &info) != MDS_OK || !info.selected || !info.can_key)
            continue;
        std::vector<MdsBoneKey> keys(g_host->bone_keys(g_host, slot, bone, nullptr, 0));
        g_host->bone_keys(g_host, slot, bone, keys.data(), static_cast<int>(keys.size()));
        for (std::size_t i = 1; i + 1 < keys.size(); ++i) {
            MdsBoneKey key = keys[i];
            for (int k = 0; k < 3; ++k)
                key.position[k] = (keys[i - 1].position[k] + 2 * keys[i].position[k] + keys[i + 1].position[k]) / 4;
            for (int k = 0; k < 4; ++k)
                key.rotation[k] = 2 * keys[i].rotation[k];
            for (const MdsBoneKey* other : {&keys[i - 1], &keys[i + 1]}) {
                float dot = 0;
                for (int k = 0; k < 4; ++k)
                    dot += other->rotation[k] * keys[i].rotation[k];
                for (int k = 0; k < 4; ++k) // q と -q は同じ回転なので、近いほうを足す
                    key.rotation[k] += dot < 0 ? -other->rotation[k] : other->rotation[k];
            }
            changed.push_back(key); // 長さは本体がそろえる
        }
    }
    if (changed.empty()) {
        Message(Text(L"キーが 3 つ以上あるボーンを選択してください。", L"Select bones with three or more keys."));
        return;
    }
    // まとめて渡すと、「元に戻す」1 回で戻せる
    const int result = g_host->set_bone_keys(g_host, slot, changed.data(), static_cast<int>(changed.size()));
    if (result == MDS_E_BUSY)
        Message(Text(L"再生を止めてから実行してください。", L"Stop the playback first."));
    else if (result < 0)
        Message(Text(L"キーを書き込めませんでした。", L"The keys could not be written."));
    else
        g_host->log(g_host, (L"smoothed " + std::to_wstring(result) + L" keys").c_str());
}

void ShowInfo() {
    const int slot = g_host->selected_model(g_host);
    MdsModelInfo model{sizeof(model)};
    if (slot < 0 || g_host->model_info(g_host, slot, &model) != MDS_OK) {
        Message(Text(L"モデルを選択してください。", L"Select a model first."));
        return;
    }
    int keys = 0;
    for (int bone = 0; bone < model.bone_count; ++bone)
        keys += g_host->bone_keys(g_host, slot, bone, nullptr, 0);
    std::wstring text = std::wstring(model.name) + L"\n" + model.path + L"\n\n";
    text += Text(L"ボーン: ", L"Bones: ") + std::to_wstring(model.bone_count);
    text += Text(L"\n表情: ", L"\nMorphs: ") + std::to_wstring(model.morph_count);
    text += Text(L"\nボーンのキー: ", L"\nBone keys: ") + std::to_wstring(keys);
    text += Text(L"\n最後のフレーム: ", L"\nLast frame: ") + std::to_wstring(model.last_frame);
    text += Text(L"\n描画: DirectX ", L"\nRenderer: DirectX ") + std::to_wstring(g_host->renderer);
    Message(text);
}

// ---- 呼び出し口 ------------------------------------------------------------------

void MDS_CALL OnCommand(void*, int32_t command) {
    if (command == kGuide) {
        g_guide = !g_guide;
        g_host->set_command(g_host, kGuide, g_guide, 1);
    } else if (command == kSmooth) {
        Smooth();
    } else if (command == kInfo) {
        ShowInfo();
    }
}

void AddMenu() { // 同じ番号でもう一度呼ぶと、名前だけが変わる
    g_host->add_command(g_host, kGuide, Text(L"構図ガイドを表示", L"Show the rule of thirds"));
    g_host->add_command(g_host, kSmooth, Text(L"選択ボーンのキーをなめらかに", L"Smooth the keys of the selected bones"));
    g_host->add_command(g_host, kInfo, Text(L"モデルの情報...", L"Model information..."));
}

void MDS_CALL OnEvent(void*, int32_t event, int32_t) {
    if (event == MDS_EVENT_LANGUAGE_CHANGED)
        AddMenu();
}

} // namespace

MDS_PLUGIN_EXPORT int MDS_CALL MdsPluginMain(const MdsHost* host, MdsPlugin* plugin) {
    if (host->api < MDS_PLUGIN_API)
        return 0; // 古い本体
    g_host = host;
    plugin->api = MDS_PLUGIN_API;
    plugin->name = Text(L"構図とキーの道具（見本）", L"Composition tools (sample)");
    plugin->version = L"1.0";
    plugin->author = L"MikuDanceStudio";
    plugin->description = L"Sample plug-in: rule of thirds, key smoothing, model information";
    plugin->command = OnCommand;
    plugin->render = Render;
    plugin->event = OnEvent;
    AddMenu();
    return 1;
}
