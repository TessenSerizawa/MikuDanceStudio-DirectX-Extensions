// Render backend selection: command-line parsing and the D3D9On12 bring-up.
// Returns 77 (skipped) for the device part when the system has no
// D3D12 / D3D9On12 support.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <cstdio>
#include <cstring>

#include "mikudancestudio/render_backend.hpp"

using namespace mikudancestudio;

namespace {
int g_failures = 0;

void Expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

void ExpectConsume(const char* input, bool expectFound, RenderBackend expectBackend,
                   const char* expectRest) {
    char buffer[256];
    strcpy_s(buffer, sizeof(buffer), input);
    RenderBackend backend = RenderBackend::D3D9;
    const bool found = ConsumeRenderBackendOptions(buffer, &backend);
    char label[400];
    std::snprintf(label, sizeof(label), "consume(\"%s\") -> \"%s\"", input, buffer);
    Expect(found == expectFound, label);
    if (expectFound)
        Expect(backend == expectBackend, label);
    Expect(std::strcmp(buffer, expectRest) == 0, label);
}
} // namespace

int main() {
    RenderBackend b{};
    Expect(ParseRenderBackend("dx12", &b) && b == RenderBackend::D3D12, "dx12");
    Expect(ParseRenderBackend("D3D11", &b) && b == RenderBackend::D3D11, "D3D11");
    Expect(ParseRenderBackend("9on12", &b) && b == RenderBackend::D3D9On12, "9on12");
    Expect(ParseRenderBackend("dx9", &b) && b == RenderBackend::D3D9, "dx9");
    Expect(!ParseRenderBackend("vulkan", &b), "vulkan rejected");

    ExpectConsume("", false, RenderBackend::D3D9, "");
    ExpectConsume("\"C:\\a b\\scene.pmm\"", false, RenderBackend::D3D9, "\"C:\\a b\\scene.pmm\"");
    ExpectConsume("--renderer=dx12 \"C:\\a b\\scene.pmm\"", true, RenderBackend::D3D12,
                  "\"C:\\a b\\scene.pmm\"");
    ExpectConsume("/renderer:dx11 C:\\x.pmx", true, RenderBackend::D3D11, "C:\\x.pmx");
    ExpectConsume("--dx12", true, RenderBackend::D3D12, "");
    ExpectConsume("-dx9  --dx12 model.pmd", true, RenderBackend::D3D12, "model.pmd");
    ExpectConsume("/d3d9on12 a.pmm", true, RenderBackend::D3D9On12, "a.pmm");
    // Unknown leading options are left for the original path handling.
    ExpectConsume("-foo a.pmm", false, RenderBackend::D3D9, "-foo a.pmm");

    if (g_failures != 0)
        return 1;

    // Device part: request DX12 and make sure Direct3D 9 objects come up
    // through D3D9On12 (or we cleanly fall back to DX9).
    char commandLine[] = "--renderer=dx12";
    SelectRenderBackend(commandLine);
    Expect(RequestedRenderBackend() == RenderBackend::D3D12, "requested dx12");
    IDirect3D9* d3d = CreateDirect3D9ForSelectedBackend();
    if (d3d == nullptr) {
        std::printf("SKIP: no Direct3D 9 available\n");
        return 77;
    }
    // Native DX12 (D3D9 emulated on the RHI) first, D3D9On12 second.
    const bool native12 = ActiveRenderBackend() == RenderBackend::D3D12;
    const bool on12 = native12 || ActiveRenderBackend() == RenderBackend::D3D9On12;
    if (ActiveRenderBackend() == RenderBackend::D3D9On12)
        Expect(RenderBackendD3D12Device() != nullptr, "D3D12 device kept for interop");
    if (!on12)
        std::printf("note: fell back to DX9: %s\n", RenderBackendFallbackReason());
    d3d->Release();
    ShutdownRenderBackend();
    Expect(RenderBackendD3D12Device() == nullptr, "D3D12 device released");

    if (g_failures != 0)
        return 1;
    if (!on12)
        return 77;
    std::printf("PASS (active %s)\n", RenderBackendName(ActiveRenderBackend()));
    return 0;
}
