// On-screen text: see overlay.h.
//
// The game creates its swap chain with D3D11CreateDeviceAndSwapChain. A throwaway device and swap chain of
// the same kind give the swap-chain vtable, whose Present (slot 8) and ResizeBuffers (slot 13) are patched
// for the whole process. Present draws the text box with its own tiny shader pass and restores every
// pipeline state it touches.
#include "overlay.h"
#include "shot.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace overlay {
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using CompileFn = decltype(&D3DCompile);

LogFn     g_log;
WriteFn   g_write;
HMODULE   g_compiler;  // d3dcompiler_47.dll, freed by Shutdown
PresentFn g_origPresent;
ResizeFn  g_origResize;
bool      g_broken;  // an exception in Draw: stop drawing

// [Test] A frame shot (RequestShot): the path and name are written before the flag is set and not again until
// PresentHook clears it, so the render thread reads them without a lock.
// A burst's frames go one per Present, in order; a frame not saved ends it.
volatile long g_shotPending;
wchar_t       g_shotDir[MAX_PATH];  // the folder, with its trailing backslash
char          g_shotNames[shot::kMaxBurst][shot::kNameMax];
int           g_shotFrames, g_shotFrame;  // the request's frames, the one taken next (render thread once pending)
wchar_t       g_shotPath[MAX_PATH];       // g_shotFrame's file
char          g_shotName[shot::kNameMax];

// A text box: the main one below the HUD, the corner one at the bottom right, the partner one right of LIFE/PP, the
// prompt, and the ping in the bottom left corner.
struct Box {
    int      sizeDiv;      // font height = screen height / sizeDiv
    int      padDiv = 2;   // the box's padding = font height / padDiv
    char     text[1024];
    uint32_t rgb = 0xFFFFFF;  // the text's colour (0xRRGGBB)
    unsigned version;
    unsigned drawnVersion = ~0u;
    int      w, h, drawnForHeight;
    ID3D11ShaderResourceView* srv;
};
SRWLOCK g_textLock = SRWLOCK_INIT;
constexpr int kBoxes = 5;  // main, corner, partner, prompt, ping
Box     g_boxes[kBoxes] = {{28}, {28}, {40}, {30}, {54, 8}};  // (the ping: a thin box for its corner)
volatile bool g_hidden;  // SetHidden: draw nothing
const char* volatile g_font = "Segoe UI";  // SetFont
// The prompt box's anchor on screen (fractions of the width and height; x < 0: none, the box is centred).
volatile float g_promptX = -1.0f, g_promptY = -1.0f;

// Device-side objects (created on the first frame with text).
ID3D11Device*             g_dev;
ID3D11DeviceContext*      g_ctx;
ID3D11VertexShader*       g_vs;
ID3D11PixelShader*        g_ps;
ID3D11Buffer*             g_cb;
ID3D11SamplerState*       g_sampler;
ID3D11BlendState*         g_blend;
ID3D11RasterizerState*    g_raster;
ID3D11DepthStencilState*  g_depth;
ID3D11Texture2D*          g_rtvTex;  // back buffer the RTV was made for (not referenced)
ID3D11RenderTargetView*   g_rtv;

const char kShader[] = R"(
cbuffer C : register(b0) { float4 rect; };  // left, top, right, bottom in clip space
Texture2D tex : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID)
{
    float2 uv = float2(id & 1, id >> 1);
    V o;
    o.pos = float4(lerp(rect.x, rect.z, uv.x), lerp(rect.y, rect.w, uv.y), 0, 1);
    o.uv = uv;
    return o;
}
float4 ps(V i) : SV_Target { return tex.Sample(smp, i.uv); }
)";

template <class T> void Release(T*& p)
{
    if (p) p->Release();
    p = nullptr;
}

bool CreateDeviceObjects(IDXGISwapChain* sc)
{
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_dev)))) return false;
    g_dev->GetImmediateContext(&g_ctx);

    if (!g_compiler) g_compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto compile = g_compiler ? reinterpret_cast<CompileFn>(GetProcAddress(g_compiler, "D3DCompile")) : nullptr;
    if (!compile) {
        g_log("overlay: d3dcompiler_47.dll not available; no on-screen text");
        return false;
    }
    ID3DBlob *vsb = nullptr, *psb = nullptr;
    bool ok = SUCCEEDED(compile(kShader, sizeof(kShader) - 1, "overlay", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vsb, nullptr)) &&
              SUCCEEDED(compile(kShader, sizeof(kShader) - 1, "overlay", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &psb, nullptr)) &&
              SUCCEEDED(g_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &g_vs)) &&
              SUCCEEDED(g_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &g_ps));
    Release(vsb);
    Release(psb);
    if (!ok) return false;

    D3D11_BUFFER_DESC cb = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;  // premultiplied alpha
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd = {};  // depth and stencil off
    return SUCCEEDED(g_dev->CreateBuffer(&cb, nullptr, &g_cb)) && SUCCEEDED(g_dev->CreateSamplerState(&sd, &g_sampler)) &&
           SUCCEEDED(g_dev->CreateBlendState(&bd, &g_blend)) && SUCCEEDED(g_dev->CreateRasterizerState(&rd, &g_raster)) &&
           SUCCEEDED(g_dev->CreateDepthStencilState(&dd, &g_depth));
}

// Renders text into a texture: in the box's colour (white by default), anti-aliased, on a translucent black box. Font
// size follows the screen height.
bool RenderText(Box& box, const char* text, int screenH, uint32_t rgb)
{
    Release(box.srv);
    box.w = box.h = 0;
    if (!text[0]) return true;

    int px = screenH / box.sizeDiv > 14 ? screenH / box.sizeDiv : 14;
    wchar_t wtext[sizeof(box.text)];
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, wtext, int(sizeof(box.text)))) wtext[0] = 0;
    int pad = px / box.padDiv;
    HDC dc = CreateCompatibleDC(nullptr);
    HFONT font = CreateFontA(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH, g_font);
    HGDIOBJ oldFont = SelectObject(dc, font);
    RECT r = {0, 0, 0, 0};
    DrawTextW(dc, wtext, -1, &r, DT_CALCRECT | DT_NOPREFIX);
    int w = r.right + pad * 2, h = r.bottom + pad * 2;

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        memset(bits, 0, size_t(w) * h * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT tr = {pad, pad, w - pad, h - pad};
        DrawTextW(dc, wtext, -1, &tr, DT_CENTER | DT_NOPREFIX);
        GdiFlush();
        // Coverage (white on black) -> premultiplied BGRA: the text's colour over a 60% black box.
        const uint32_t cr = rgb >> 16 & 0xFF, cg = rgb >> 8 & 0xFF, cb = rgb & 0xFF;
        uint32_t* p = static_cast<uint32_t*>(bits);
        for (int i = 0; i < w * h; ++i) {
            uint32_t c = p[i] & 0xFF;
            uint32_t a = c > 150 ? c : 150;
            p[i] = (a << 24) | (c * cr / 255 << 16) | (c * cg / 255 << 8) | (c * cb / 255);
        }
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = UINT(w);
        td.Height = UINT(h);
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = {bits, UINT(w * 4), 0};
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(g_dev->CreateTexture2D(&td, &init, &tex))) {
            ok = SUCCEEDED(g_dev->CreateShaderResourceView(tex, nullptr, &box.srv));
            tex->Release();
        }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    if (ok) {
        box.w = w;
        box.h = h;
    }
    if (!ok) g_log("overlay: could not render text: %.60s", text);
    return ok;
}

DXGI_FORMAT ViewFormat(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return f;
    }
}

struct SavedState {
    D3D11_PRIMITIVE_TOPOLOGY topo;
    ID3D11InputLayout* layout;
    ID3D11VertexShader* vs;
    ID3D11HullShader* hs;
    ID3D11DomainShader* ds;
    ID3D11GeometryShader* gs;
    ID3D11PixelShader* ps;
    ID3D11Buffer* vsCb;
    ID3D11ShaderResourceView* psSrv;
    ID3D11SamplerState* psSampler;
    ID3D11RasterizerState* raster;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    UINT viewportCount;
    ID3D11BlendState* blend;
    FLOAT blendFactor[4];
    UINT sampleMask;
    ID3D11DepthStencilState* depth;
    UINT stencilRef;
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ID3D11DepthStencilView* dsv;
};

void Save(SavedState& s)
{
    g_ctx->IAGetPrimitiveTopology(&s.topo);
    g_ctx->IAGetInputLayout(&s.layout);
    g_ctx->VSGetShader(&s.vs, nullptr, nullptr);
    g_ctx->HSGetShader(&s.hs, nullptr, nullptr);
    g_ctx->DSGetShader(&s.ds, nullptr, nullptr);
    g_ctx->GSGetShader(&s.gs, nullptr, nullptr);
    g_ctx->PSGetShader(&s.ps, nullptr, nullptr);
    g_ctx->VSGetConstantBuffers(0, 1, &s.vsCb);
    g_ctx->PSGetShaderResources(0, 1, &s.psSrv);
    g_ctx->PSGetSamplers(0, 1, &s.psSampler);
    g_ctx->RSGetState(&s.raster);
    s.viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    g_ctx->RSGetViewports(&s.viewportCount, s.viewports);
    g_ctx->OMGetBlendState(&s.blend, s.blendFactor, &s.sampleMask);
    g_ctx->OMGetDepthStencilState(&s.depth, &s.stencilRef);
    g_ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtvs, &s.dsv);
}

void Restore(SavedState& s)
{
    g_ctx->IASetPrimitiveTopology(s.topo);
    g_ctx->IASetInputLayout(s.layout);
    g_ctx->VSSetShader(s.vs, nullptr, 0);
    g_ctx->HSSetShader(s.hs, nullptr, 0);
    g_ctx->DSSetShader(s.ds, nullptr, 0);
    g_ctx->GSSetShader(s.gs, nullptr, 0);
    g_ctx->PSSetShader(s.ps, nullptr, 0);
    g_ctx->VSSetConstantBuffers(0, 1, &s.vsCb);
    g_ctx->PSSetShaderResources(0, 1, &s.psSrv);
    g_ctx->PSSetSamplers(0, 1, &s.psSampler);
    g_ctx->RSSetState(s.raster);
    g_ctx->RSSetViewports(s.viewportCount, s.viewports);
    g_ctx->OMSetBlendState(s.blend, s.blendFactor, s.sampleMask);
    g_ctx->OMSetDepthStencilState(s.depth, s.stencilRef);
    g_ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, s.rtvs, s.dsv);
    Release(s.layout);
    Release(s.vs);
    Release(s.hs);
    Release(s.ds);
    Release(s.gs);
    Release(s.ps);
    Release(s.vsCb);
    Release(s.psSrv);
    Release(s.psSampler);
    Release(s.raster);
    Release(s.blend);
    Release(s.depth);
    for (auto& v : s.rtvs) Release(v);
    Release(s.dsv);
}

void DrawBox(const Box& box, float sw, float sh, float left, float top)
{
    float rect[4] = {left / sw * 2 - 1, 1 - top / sh * 2, (left + box.w) / sw * 2 - 1, 1 - (top + box.h) / sh * 2};
    g_ctx->UpdateSubresource(g_cb, 0, nullptr, rect, 0, 0);
    g_ctx->PSSetShaderResources(0, 1, &box.srv);
    g_ctx->Draw(4, 0);
}

void Draw(IDXGISwapChain* sc)
{
    if (g_hidden) return;
    char text[kBoxes][sizeof(g_boxes[0].text)];
    unsigned version[kBoxes];
    uint32_t rgb[kBoxes];
    bool any = false;
    AcquireSRWLockShared(&g_textLock);
    for (int i = 0; i < kBoxes; ++i) {
        memcpy(text[i], g_boxes[i].text, sizeof(text[i]));
        version[i] = g_boxes[i].version;
        rgb[i] = g_boxes[i].rgb;
        any = any || text[i][0] || g_boxes[i].srv;
    }
    ReleaseSRWLockShared(&g_textLock);
    if (!any) return;

    if (!g_dev && !CreateDeviceObjects(sc)) {
        g_broken = true;
        g_log("overlay: device objects failed; no on-screen text");
        return;
    }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb)))) return;
    D3D11_TEXTURE2D_DESC bd;
    bb->GetDesc(&bd);
    if (bb != g_rtvTex || !g_rtv) {
        Release(g_rtv);
        D3D11_RENDER_TARGET_VIEW_DESC rd = {};
        rd.Format = ViewFormat(bd.Format);
        rd.ViewDimension = bd.SampleDesc.Count > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(g_dev->CreateRenderTargetView(bb, &rd, &g_rtv))) {
            bb->Release();
            return;
        }
        g_rtvTex = bb;
        g_log("overlay: drawing on a %ux%u back buffer (format %d)", bd.Width, bd.Height, int(bd.Format));
    }
    bb->Release();

    for (int i = 0; i < kBoxes; ++i) {
        Box& box = g_boxes[i];
        if (version[i] != box.drawnVersion || int(bd.Height) != box.drawnForHeight) {
            box.drawnVersion = version[i];
            box.drawnForHeight = int(bd.Height);
            if (!RenderText(box, text[i], int(bd.Height), rgb[i])) return;
        }
    }
    bool shown = false;
    for (const Box& box : g_boxes) shown = shown || box.srv;
    if (!shown) return;

    float sw = float(bd.Width), sh = float(bd.Height);
    SavedState s = {};
    Save(s);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->HSSetShader(nullptr, nullptr, 0);
    g_ctx->DSSetShader(nullptr, nullptr, 0);
    g_ctx->GSSetShader(nullptr, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->VSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetSamplers(0, 1, &g_sampler);
    g_ctx->RSSetState(g_raster);
    D3D11_VIEWPORT vp = {0, 0, sw, sh, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    const float factor[4] = {};
    g_ctx->OMSetBlendState(g_blend, factor, 0xFFFFFFFF);
    g_ctx->OMSetDepthStencilState(g_depth, 0);
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    if (g_boxes[0].srv) DrawBox(g_boxes[0], sw, sh, (sw - g_boxes[0].w) / 2, sh * 0.21f);  // below the LIFE/PP panel
    float margin = sh * 0.04f;
    if (g_boxes[1].srv) DrawBox(g_boxes[1], sw, sh, sw - g_boxes[1].w - margin, sh - g_boxes[1].h - margin);
    // Just right of the LIFE/PP panel (it scales with the height; its right edge is at about 0.435 sh), not top
    // right, where it covered the item slots.
    if (g_boxes[2].srv) DrawBox(g_boxes[2], sw, sh, sh * 0.45f, sh * 0.045f);
    // The prompt: its bottom centre on its anchor (kept on the screen), or centred with none.
    if (g_boxes[3].srv) {
        const float ax = g_promptX, ay = g_promptY;
        float left = (sw - g_boxes[3].w) / 2, top = sh * 0.56f;
        if (ax >= 0.0f) {
            left = ax * sw - g_boxes[3].w / 2.0f;
            top = ay * sh - g_boxes[3].h;
            const float maxLeft = sw - g_boxes[3].w - margin, maxTop = sh - g_boxes[3].h - margin;
            left = left < margin ? margin : left > maxLeft ? maxLeft : left;
            top = top < margin ? margin : top > maxTop ? maxTop : top;
        }
        DrawBox(g_boxes[3], sw, sh, left, top);
    }
    // The ping: tight in the bottom left corner (the owner, 12-03: the top right is the item box and the weapon select),
    // thin, below and left of the ringing transceiver's icon (its left edge is at about 0.12 sh, its foot 0.97 sh).
    if (g_boxes[4].srv) DrawBox(g_boxes[4], sw, sh, sh * 0.012f, sh - g_boxes[4].h - sh * 0.008f);
    Restore(s);
}

int Fault(unsigned code)
{
    g_broken = true;
    g_log("overlay: exception 0x%08x while drawing; on-screen text off", code);
    return EXCEPTION_EXECUTE_HANDLER;
}

// Writes a shot's BMP bytes to a new file (an existing one is never overwritten; a part-written one is deleted).
const char* WriteShotFile(const uint8_t* bytes, size_t len, HRESULT& hr)
{
    HANDLE f = CreateFileW(g_shotPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        return "CreateFile";
    }
    DWORD wrote = 0;
    const bool ok = WriteFile(f, bytes, DWORD(len), &wrote, nullptr) && wrote == len;
    if (!ok) hr = HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(f);
    if (!ok) DeleteFileW(g_shotPath);
    return ok ? nullptr : "WriteFile";
}

// [Test] The frame shot, after Draw: back buffer 0 (resolved into a plain texture first when multisampled) is copied
// into a staging texture, mapped, converted and box-scaled (shot::Encode) and written as a 24-bit BMP. Only
// ResolveSubresource, CopyResource, Map and Unmap reach the context: no pipeline state changes. Its own device and
// context references (Draw's may not exist yet); nothing is kept, so ResizeBuffers and Shutdown need nothing (a burst
// makes its textures and buffers again each frame). true: the file was written.
bool TakeShot(IDXGISwapChain* sc)
{
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D *bb = nullptr, *resolved = nullptr, *staging = nullptr;
    uint8_t *bytes = nullptr, *row = nullptr;
    uint32_t* sums = nullptr;
    D3D11_TEXTURE2D_DESC d = {};
    shot::Format f = shot::Format::None;
    size_t size = 0;
    HRESULT hr = S_OK;
    const char* failed = nullptr;
    bool mapped = false;  // staging is mapped (a fault between Map and Unmap)
    bool saved = false;
    // (a fault in the body: the outer __except logs it, this __finally still releases everything)
    __try {
        if (FAILED(hr = sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev)))) failed = "GetDevice";
        else if (FAILED(hr = sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))))
            failed = "GetBuffer";
        if (!failed) {
            dev->GetImmediateContext(&ctx);
            bb->GetDesc(&d);
            f = shot::FormatOf(uint32_t(d.Format));
            size = shot::BmpSize(int(d.Width), int(d.Height));
        }
        if (!failed && (f == shot::Format::None || !size)) {
            g_log("overlay: shot %s not saved: back buffer format %d, %ux%u, not supported", g_shotName, int(d.Format),
                  d.Width, d.Height);
        } else if (!failed) {
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = d.Width;
            td.Height = d.Height;
            td.MipLevels = td.ArraySize = 1;
            td.Format = d.Format;
            td.SampleDesc.Count = 1;
            ID3D11Texture2D* from = bb;
            if (d.SampleDesc.Count > 1) {
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_RENDER_TARGET;  // (as the back buffer; the staging copy below has none)
                if (FAILED(hr = dev->CreateTexture2D(&td, nullptr, &resolved))) {
                    failed = "CreateTexture2D (resolve)";
                } else {
                    ctx->ResolveSubresource(resolved, 0, bb, 0, ViewFormat(d.Format));
                    from = resolved;
                }
            }
            td.Usage = D3D11_USAGE_STAGING;
            td.BindFlags = 0;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (!failed && FAILED(hr = dev->CreateTexture2D(&td, nullptr, &staging)))
                failed = "CreateTexture2D (staging)";
            if (!failed) {
                ctx->CopyResource(staging, from);
                bytes = static_cast<uint8_t*>(malloc(size));
                row = static_cast<uint8_t*>(malloc(size_t(d.Width) * 3));
                sums = static_cast<uint32_t*>(malloc(size_t(d.Width) * 3 * sizeof(uint32_t)));
                if (!bytes || !row || !sums) {
                    hr = E_OUTOFMEMORY;
                    failed = "malloc";
                }
            }
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (!failed) {
                if (FAILED(hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) failed = "Map";
                else mapped = true;
            }
            if (!failed) {
                const bool encoded = shot::Encode(f, static_cast<const uint8_t*>(m.pData), m.RowPitch, int(d.Width),
                                                  int(d.Height), bytes, row, sums);
                ctx->Unmap(staging, 0);
                mapped = false;
                if (!encoded) {
                    hr = E_FAIL;
                    failed = "Encode";
                }
            }
            if (!failed) failed = WriteShotFile(bytes, size, hr);
            if (!failed) {
                saved = true;
                QueryPerformanceCounter(&t1);
                QueryPerformanceFrequency(&freq);
                const int factor = shot::Factor(int(d.Width));
                g_log("overlay: shot %s saved: %ux%u -> %dx%d (format %d, %u samples), %u ms", g_shotName, d.Width,
                      d.Height, shot::Scaled(int(d.Width), factor), shot::Scaled(int(d.Height), factor), int(d.Format),
                      d.SampleDesc.Count, unsigned((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart));
            }
        }
        if (failed) g_log("overlay: shot %s failed: %s (hr 0x%08lx)", g_shotName, failed, hr);
    } __finally {
        if (mapped) ctx->Unmap(staging, 0);
        free(sums);
        free(row);
        free(bytes);
        Release(staging);
        Release(resolved);
        Release(bb);
        Release(ctx);
        Release(dev);
    }
    return saved;
}

int ShotFault(unsigned code)
{
    g_log("overlay: exception 0x%08x while taking shot %s; no file", code, g_shotName);
    return EXCEPTION_EXECUTE_HANDLER;
}

// g_shotFrame's file name and path.
void SetShotFrame(int k)
{
    g_shotFrame = k;
    memcpy(g_shotName, g_shotNames[k], sizeof(g_shotName));
    wcscpy_s(g_shotPath, g_shotDir);  // (RequestShot checked that the folder and each name fit)
    const size_t at = wcslen(g_shotPath);
    for (size_t i = 0; g_shotName[i] && at + i + 1 < MAX_PATH; ++i) {
        g_shotPath[at + i] = static_cast<wchar_t>(g_shotName[i]);
        g_shotPath[at + i + 1] = 0;
    }
}

// [Test] One frame of the pending request: saved, the next frame of a burst set up; the request ends with its last
// frame, or with a frame not saved (a fault included), logged when that cuts a burst short.
void ShotFrame(IDXGISwapChain* sc)
{
    bool saved = false;
    __try {
        saved = TakeShot(sc);
    } __except (ShotFault(GetExceptionCode())) {
    }
    if (saved && g_shotFrame + 1 < g_shotFrames) {
        SetShotFrame(g_shotFrame + 1);
        return;
    }
    if (!saved && g_shotFrames > 1)
        g_log("overlay: burst ended at frame %d of %d (%s not saved)", g_shotFrame + 1, g_shotFrames, g_shotName);
    InterlockedExchange(&g_shotPending, 0);
}

#ifndef DRCOOP_PUBLIC
volatile long    g_presentN;    // (PresentCount)
volatile LONG64  g_presentQpc;
#endif

HRESULT STDMETHODCALLTYPE PresentHook(IDXGISwapChain* sc, UINT sync, UINT flags)
{
    if (!(flags & DXGI_PRESENT_TEST)) {
#ifndef DRCOOP_PUBLIC
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        InterlockedExchange64(&g_presentQpc, qpc.QuadPart);
        InterlockedIncrement(&g_presentN);
#endif
        if (!g_broken) {
            __try {
                Draw(sc);
            } __except (Fault(GetExceptionCode())) {
            }
        }
#ifndef DRCOOP_PUBLIC  // (the SHOT test step: no frame shots in the public build)
        // [Test] A pending shot, after the text is drawn (one read when none is). A fault leaves the overlay on.
        if (g_shotPending) ShotFrame(sc);
#endif
    }
    return g_origPresent(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE ResizeHook(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags)
{
    Release(g_rtv);  // holds a reference to the back buffer
    g_rtvTex = nullptr;
    return g_origResize(sc, n, w, h, f, flags);
}

bool PatchSlot(void** vtbl, int slot, void* hook, void** orig, const char* what)
{
    *orig = vtbl[slot];  // (before the slot points at the hook)
    return g_write(&vtbl[slot], &hook, sizeof(hook), false, what);
}

}  // namespace

bool Install(LogFn log, WriteFn write)
{
    g_log = log;
    g_write = write;
    HWND wnd = CreateWindowExA(0, "STATIC", "DRCoop overlay probe", WS_OVERLAPPED, 0, 0, 8, 8, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    if (!wnd) return false;
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = wnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        void** vtbl = *reinterpret_cast<void***>(sc);
        ok = PatchSlot(vtbl, 8, reinterpret_cast<void*>(&PresentHook), reinterpret_cast<void**>(&g_origPresent),
                       "swap chain Present") &&
             PatchSlot(vtbl, 13, reinterpret_cast<void*>(&ResizeHook), reinterpret_cast<void**>(&g_origResize),
                       "swap chain ResizeBuffers");
    }
    if (sc) sc->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    DestroyWindow(wnd);
    log(ok ? "overlay: ready" : "overlay: could not hook Present (hr 0x%08lx); no on-screen text", hr);
    return ok;
}

static void SetBox(Box& box, const char* text)
{
    AcquireSRWLockExclusive(&g_textLock);
    if (strcmp(box.text, text) != 0) {
        strncpy_s(box.text, text, _TRUNCATE);
        ++box.version;
    }
    ReleaseSRWLockExclusive(&g_textLock);
}

void Shutdown()
{
    for (Box& box : g_boxes) {
        Release(box.srv);
        box.drawnVersion = ~0u;
    }
    Release(g_rtv);
    g_rtvTex = nullptr;
    Release(g_depth);
    Release(g_raster);
    Release(g_blend);
    Release(g_sampler);
    Release(g_cb);
    Release(g_ps);
    Release(g_vs);
    Release(g_ctx);
    Release(g_dev);
    if (g_compiler) FreeLibrary(g_compiler);
    g_compiler = nullptr;
}

void SetFont(const char* face) { g_font = face; }
void SetText(const char* text) { SetBox(g_boxes[0], text); }
void SetCornerText(const char* text) { SetBox(g_boxes[1], text); }
void SetPartnerText(const char* text) { SetBox(g_boxes[2], text); }
void SetPromptText(const char* text) { SetBox(g_boxes[3], text); }
void SetPingText(const char* text, uint32_t rgb)
{
    AcquireSRWLockExclusive(&g_textLock);
    Box& box = g_boxes[4];
    if (strcmp(box.text, text) != 0 || box.rgb != rgb) {
        strncpy_s(box.text, text, _TRUNCATE);
        box.rgb = rgb;
        ++box.version;
    }
    ReleaseSRWLockExclusive(&g_textLock);
}
void SetPromptAnchor(float x, float y)
{
    g_promptX = x;
    g_promptY = y;
}
void SetHidden(bool hidden) { g_hidden = hidden; }

uint32_t PresentCount(uint64_t* lastQpc)
{
#ifndef DRCOOP_PUBLIC
    *lastQpc = static_cast<uint64_t>(InterlockedCompareExchange64(&g_presentQpc, 0, 0));
    return static_cast<uint32_t>(g_presentN);
#else
    *lastQpc = 0;
    return 0;
#endif
}

const char* RequestShot(const wchar_t* dir, const char (*names)[shot::kNameMax], int frames)
{
    if (!g_origPresent) return "Present is not hooked";
    if (g_shotPending) return "the last shot is still pending (no frame presented since)";
    if (frames < 1 || frames > shot::kMaxBurst) return "not 1 to 8 frames";
    const size_t dirLen = wcslen(dir);
    for (int k = 0; k < frames; ++k)
        if (dirLen + strnlen(names[k], shot::kNameMax) >= MAX_PATH || strnlen(names[k], shot::kNameMax) == shot::kNameMax)
            return "the path is too long";
    wcscpy_s(g_shotDir, dir);
    memcpy(g_shotNames, names, sizeof(names[0]) * size_t(frames));
    g_shotFrames = frames;
    SetShotFrame(0);
    InterlockedExchange(&g_shotPending, 1);
    return nullptr;
}

}  // namespace overlay
