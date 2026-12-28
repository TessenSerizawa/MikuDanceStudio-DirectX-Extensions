// ===========================================================================
// MikuDanceStudio - ID3DXEffect implemented on FxEffect (SM6 effects)
// ===========================================================================
// D3DX cannot compile Shader Model 6.  For effects whose passes use *_6_x
// profiles, MMEffect creates this ID3DXEffect instead of calling
// D3DXCreateEffectFromFile; everything MMEffect does through the
// ID3DXEffect interface (parameters by semantic/annotation, techniques,
// Begin/BeginPass/CommitChanges/EndPass/End) is served by FxEffect, and the
// passes draw through the emulated D3D9 device's native-pass hook.
//
// SM6 effects require the emulated D3D12 device (--renderer=dx12) with shader
// model 6.0; SM4 / SM5 effects run on the emulated D3D11 or D3D12 device.
// ===========================================================================
#pragma once

#include <string>

#include <Windows.h>
#include <d3dx9.h>

namespace mikudancestudio::effect {

// True when the file's raw text compiles a pass with a *_4_x / *_5_x / *_6_x
// profile, i.e. an effect D3DX9 cannot compile.
bool IsNativeEffectFile(const wchar_t* path);
// Same as IsNativeEffectFile (the name predates SM5 support).
bool IsShaderModel6EffectFile(const wchar_t* path);

// SM4 / SM5 effects (FXC): DX11 or DX12.  SM6 effects (DXC): DX12 only.
// `pool` holds the effect's `shared` parameters: pass the pool the host gives
// D3DXCreateEffect so SM2/SM3 and SM4-SM6 effects share them (null: no sharing).
HRESULT CreateNativeEffect(IDirect3DDevice9* device, const wchar_t* path,
                           const D3DXMACRO* defines, ID3DXEffect** effect, std::string* errors,
                           ID3DXEffectPool* pool = nullptr);

// Creates the effect.  On failure returns an HRESULT error and fills `errors`
// with the compiler / runtime messages (MMEffect shows them like D3DX errors).
HRESULT CreateShaderModel6Effect(IDirect3DDevice9* device, const wchar_t* path,
                                 const D3DXMACRO* defines, ID3DXEffect** effect,
                                 std::string* errors, ID3DXEffectPool* pool = nullptr);

// Problems found while an effect runs (a compute pass that cannot write its
// target, a pass whose pipeline cannot be built, ...).  Each distinct message
// is reported once per effect; MMEffect installs a sink that writes its log
// and shows a message box.  Without a sink they go to OutputDebugString.
using EffectMessageSink = void (*)(const wchar_t* effectPath, const char* message);
void SetEffectMessageSink(EffectMessageSink sink);

} // namespace mikudancestudio::effect
