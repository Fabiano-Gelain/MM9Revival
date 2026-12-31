#pragma once

// Method names of the DirectDraw 7 / Direct3D 7 COM interfaces in vtable order (ddraw.h, d3d.h of the
// Windows SDK). Slot n is at vtable offset 4*n. tools/d3d7_calls.py reads these tables, so the static scan
// and the runtime meter use the same names.

namespace core::d3d7 {

// BEGIN_TABLE IDirectDraw7
inline const char* const kDirectDraw7[] = {
    "QueryInterface", "AddRef", "Release", "Compact", "CreateClipper", "CreatePalette", "CreateSurface",
    "DuplicateSurface", "EnumDisplayModes", "EnumSurfaces", "FlipToGDISurface", "GetCaps", "GetDisplayMode",
    "GetFourCCCodes", "GetGDISurface", "GetMonitorFrequency", "GetScanLine", "GetVerticalBlankStatus", "Initialize",
    "RestoreDisplayMode", "SetCooperativeLevel", "SetDisplayMode", "WaitForVerticalBlank", "GetAvailableVidMem",
    "GetSurfaceFromDC", "RestoreAllSurfaces", "TestCooperativeLevel", "GetDeviceIdentifier", "StartModeTest",
    "EvaluateMode",
};
// END_TABLE

// BEGIN_TABLE IDirectDrawSurface7
inline const char* const kDirectDrawSurface7[] = {
    "QueryInterface", "AddRef", "Release", "AddAttachedSurface", "AddOverlayDirtyRect", "Blt", "BltBatch", "BltFast",
    "DeleteAttachedSurface", "EnumAttachedSurfaces", "EnumOverlayZOrders", "Flip", "GetAttachedSurface",
    "GetBltStatus", "GetCaps", "GetClipper", "GetColorKey", "GetDC", "GetFlipStatus", "GetOverlayPosition",
    "GetPalette", "GetPixelFormat", "GetSurfaceDesc", "Initialize", "IsLost", "Lock", "ReleaseDC", "Restore",
    "SetClipper", "SetColorKey", "SetOverlayPosition", "SetPalette", "Unlock", "UpdateOverlay",
    "UpdateOverlayDisplay", "UpdateOverlayZOrder", "GetDDInterface", "PageLock", "PageUnlock", "SetSurfaceDesc",
    "SetPrivateData", "GetPrivateData", "FreePrivateData", "GetUniquenessValue", "ChangeUniquenessValue",
    "SetPriority", "GetPriority", "SetLOD", "GetLOD",
};
// END_TABLE

// BEGIN_TABLE IDirect3D7
inline const char* const kDirect3D7[] = {
    "QueryInterface", "AddRef", "Release", "EnumDevices", "CreateDevice", "CreateVertexBuffer", "EnumZBufferFormats",
    "EvictManagedTextures",
};
// END_TABLE

// BEGIN_TABLE IDirect3DDevice7
inline const char* const kDirect3DDevice7[] = {
    "QueryInterface", "AddRef", "Release", "GetCaps", "EnumTextureFormats", "BeginScene", "EndScene", "GetDirect3D",
    "SetRenderTarget", "GetRenderTarget", "Clear", "SetTransform", "GetTransform", "SetViewport",
    "MultiplyTransform", "GetViewport", "SetMaterial", "GetMaterial", "SetLight", "GetLight", "SetRenderState",
    "GetRenderState", "BeginStateBlock", "EndStateBlock", "PreLoad", "DrawPrimitive", "DrawIndexedPrimitive",
    "SetClipStatus", "GetClipStatus", "DrawPrimitiveStrided", "DrawIndexedPrimitiveStrided", "DrawPrimitiveVB",
    "DrawIndexedPrimitiveVB", "ComputeSphereVisibility", "GetTexture", "SetTexture", "GetTextureStageState",
    "SetTextureStageState", "ValidateDevice", "ApplyStateBlock", "CaptureStateBlock", "DeleteStateBlock",
    "CreateStateBlock", "Load", "LightEnable", "GetLightEnable", "SetClipPlane", "GetClipPlane", "GetInfo",
};
// END_TABLE

// BEGIN_TABLE IDirect3DVertexBuffer7
inline const char* const kDirect3DVertexBuffer7[] = {
    "QueryInterface", "AddRef", "Release", "Lock", "Unlock", "ProcessVertices", "GetVertexBufferDesc", "Optimize",
    "ProcessVerticesStrided",
};
// END_TABLE

// BEGIN_TABLE IDirectDrawClipper
inline const char* const kDirectDrawClipper[] = {
    "QueryInterface", "AddRef", "Release", "GetClipList", "GetHWnd", "Initialize", "IsClipListChanged",
    "SetClipList", "SetHWnd",
};
// END_TABLE

// BEGIN_TABLE IDirectDrawPalette
inline const char* const kDirectDrawPalette[] = {
    "QueryInterface", "AddRef", "Release", "GetCaps", "GetEntries", "Initialize", "SetEntries",
};
// END_TABLE

}  // namespace core::d3d7
