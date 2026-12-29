// Probe NV12 and P010 luma and chroma through two shader views. DepthPitch is not
// the allocation size of a 2D texture. Only map the packed RGBA result.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <vector>
#include <algorithm>
#include <utility>
#include <cstring>
using Microsoft::WRL::ComPtr;
#define TRY(x)                                                                                     \
    do {                                                                                           \
        HRESULT r_ = (x);                                                                          \
        if (FAILED(r_)) {                                                                          \
            printf("failure line=%u hr=%08lx %s\n", __LINE__, r_, #x);                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
static const char shader[] = R"(
Texture2D<float> Y : register(t0);
Texture2D<float2> UV : register(t1);
struct Out { float4 pos:SV_Position;float2 uv:TEXCOORD0; };
Out vs(uint i:SV_VertexID) {
  Out o;
  o.uv=float2(i==2?2:0,i==1?2:0);
  o.pos=float4(o.uv.x*2-1,1-o.uv.y*2,0,1);
  return o;
}
SamplerState nearest:register(s0);
float4 ps(Out i):SV_Target {
  return float4(Y.SampleLevel(nearest,i.uv,0),UV.SampleLevel(nearest,i.uv,0),1);
}
)";
static int check(ID3D11Device *d, ID3D11DeviceContext *c, UINT w, UINT h, bool split, bool ten) {
    const DXGI_FORMAT fmt = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    UINT supports = 0;
    HRESULT support = d->CheckFormatSupport(fmt, &supports);
    printf("format=%d size=%ux%u support=%08lx mask=%08x\n", fmt, w, h, support, supports);
    const UINT pitch = (w + 16) * (ten ? 2 : 1);
    std::vector<BYTE> mem(pitch * (h + h / 2), 0);
    for (UINT y = 0; y < h + h / 2; y++)
        for (UINT x = 0; x < w; x++) {
            BYTE val = (y < h) ? (17 + x * 3 + y * 13) % 220 + 16
                               : (x % 2 ? 159 : 31) + (x / 2 + y * 7) % 60;
            if (ten) {
                // Pick a 10-bit value that rounds back to val on the RGBA8 target.
                const UINT16 code = UINT16(((UINT(val) * 1024 + 127) / 255) << 6);
                memcpy(mem.data() + pitch * y + x * 2, &code, 2);
            } else {
                mem[pitch * y + x] = val;
            }
        }
    D3D11_TEXTURE2D_DESC desc = {
        w, h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA data = {mem.data(), pitch, (UINT)mem.size()};
    ComPtr<ID3D11Texture2D> video, second;
    if (split)
        desc.Format = DXGI_FORMAT_R8_UNORM;
    TRY(d->CreateTexture2D(&desc, &data, &video));
    D3D11_SHADER_RESOURCE_VIEW_DESC s = {};
    s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    s.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> luma, chroma;
    s.Format = ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    TRY(d->CreateShaderResourceView(video.Get(), &s, &luma));
    s.Format = ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    if (split) {
        desc.Format = s.Format;
        desc.Width = w / 2;
        desc.Height = h / 2;
        data.pSysMem = mem.data() + pitch * h;
        data.SysMemSlicePitch = pitch * h / 2;
        TRY(d->CreateTexture2D(&desc, &data, &second));
        desc.Width = w;
        desc.Height = h;
    }
    TRY(d->CreateShaderResourceView(split ? second.Get() : video.Get(), &s, &chroma));
    ComPtr<ID3DBlob> vs, ps;
    TRY(D3DCompile(shader, strlen(shader), nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vs,
                   nullptr));
    TRY(D3DCompile(shader, strlen(shader), nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &ps,
                   nullptr));
    ComPtr<ID3D11VertexShader> v;
    ComPtr<ID3D11PixelShader> p;
    TRY(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &v));
    TRY(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &p));
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> tex, stage;
    ComPtr<ID3D11RenderTargetView> target;
    TRY(d->CreateTexture2D(&desc, nullptr, &tex));
    TRY(d->CreateRenderTargetView(tex.Get(), nullptr, &target));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    TRY(d->CreateTexture2D(&desc, nullptr, &stage));
    D3D11_VIEWPORT viewport = {0, 0, (float)w, (float)h, 0, 1};
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    rs.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    TRY(d->CreateRasterizerState(&rs, &state));
    c->RSSetState(state.Get());
    c->RSSetViewports(1, &viewport);
    float clear[] = {1, 0, 1, 1};
    c->ClearRenderTargetView(target.Get(), clear);
    c->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(v.Get(), nullptr, 0);
    c->PSSetShader(p.Get(), nullptr, 0);
    ID3D11ShaderResourceView *both[] = {luma.Get(), chroma.Get()};
    c->PSSetShaderResources(0, 2, both);
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = 0;
    sd.MaxAnisotropy = 1;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ComPtr<ID3D11SamplerState> sampler;
    TRY(d->CreateSamplerState(&sd, &sampler));
    c->PSSetSamplers(0, 1, sampler.GetAddressOf());
    c->Draw(3, 0);
    c->OMSetRenderTargets(0, nullptr, nullptr);
    c->CopyResource(stage.Get(), tex.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    HRESULT mh = c->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(mh)) {
        printf("Map=%08lx device=%08lx\n", mh, d->GetDeviceRemovedReason());
        return 3;
    }
    unsigned bad[4] = {};
    for (UINT y = 0; y < h; y++)
        for (UINT x = 0; x < w; x++) {
            BYTE *pix = (BYTE *)map.pData + y * map.RowPitch + x * 4;
            auto value = [&](UINT col, UINT row) {
                if (ten) {
                    UINT16 code;
                    memcpy(&code, mem.data() + row * pitch + col * 2, 2);
                    return int((UINT(code) * 255 + 32767) / 65535);
                }
                BYTE b = mem[row * pitch + col];
                return int(b);
            };
            int want[] = {value(x, y), value(x & ~1u, h + y / 2), value(x | 1u, h + y / 2), 255};
            for (int k = 0; k < 4; k++)
                if (int(pix[k]) != want[k])
                    bad[k]++;
        }

    c->Unmap(stage.Get(), 0);
    printf("pixels=%u mismatched Y=%u U=%u V=%u A=%u\n", w * h, bad[0], bad[1], bad[2], bad[3]);
    return (bad[0] | bad[1] | bad[2] | bad[3]) ? 2 : 0;
}
#undef TRY
// The staging checks require the tested driver layout. DepthPitch is
// checked conservatively before reads. It is not a generic size query.
#define TRY(x)                                                                                     \
    do {                                                                                           \
        HRESULT hr_ = (x);                                                                         \
        if (FAILED(hr_)) {                                                                         \
            printf("line %d error=%08lx %s\n", __LINE__, hr_, #x);                                 \
            return false;                                                                          \
        }                                                                                          \
    } while (0)
static bool probe(ID3D11Device *d, ID3D11DeviceContext *c, unsigned w, unsigned h, bool ten) {
    const unsigned step = ten ? 2 : 1, row = w * step;
    const unsigned pitch = row + 64, rows = h + h / 2;
    std::vector<unsigned char> src(pitch * rows), expected(pitch * rows);
    for (unsigned y = 0; y < rows; ++y)
        for (unsigned x = 0; x < row; ++x)
            src[y * pitch + x] = (x * 3 + 17 * y + 1) % 251;
    D3D11_TEXTURE2D_DESC desc = {
        w, h, 1, 1, ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE,
        0, 0};
    ComPtr<ID3D11Texture2D> a, b, stage;
    TRY(d->CreateTexture2D(&desc, nullptr, &a));
    TRY(d->CreateTexture2D(&desc, nullptr, &b));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    TRY(d->CreateTexture2D(&desc, nullptr, &stage));
    D3D11_MAPPED_SUBRESOURCE m{};
    auto verify = [&](const char *op) {
        c->CopyResource(stage.Get(), b.Get());
        TRY(c->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m));
        bool ok = m.RowPitch >= row && (size_t)m.DepthPitch >= size_t(m.RowPitch) * rows;
        for (unsigned i = 0; i < rows && ok; i++)
            if (memcmp((BYTE *)m.pData + size_t(m.RowPitch) * i,
                       expected.data() + size_t(pitch) * i, row)) {
                ok = false;
                printf("%s mismatch row %u\n", op, i);
            }
        c->Unmap(stage.Get(), 0);
        printf("%ux%u %s %s\n", w, h, op, ok ? "pass" : "fail");
        return ok;
    };
    c->UpdateSubresource(a.Get(), 0, nullptr, src.data(), pitch, 0);
    c->CopyResource(b.Get(), a.Get());
    expected = src;
    if (!verify("upload-copy"))
        return false;
    D3D11_BOX box = {6, 8, 0, 36, 28, 1};
    c->CopySubresourceRegion(b.Get(), 0, 18, 14, 0, a.Get(), 0, &box);
    for (unsigned i = 0; i < 30; i++) {
        unsigned from = i < 20 ? 8 + i : h + 4 + i - 20, to = i < 20 ? 14 + i : h + 7 + i - 20;
        memcpy(&expected[to * pitch + 18 * step], &src[from * pitch + 6 * step], 30 * step);
    }
    if (!verify("region-copy"))
        return false;
    std::vector<unsigned char> patch(96 * 30, 127);
    std::fill(patch.begin() + 96 * 20, patch.end(), 57);
    c->UpdateSubresource(b.Get(), 0, &box, patch.data(), 96, 0);
    for (unsigned i = 0; i < 30; i++) {
        unsigned to = i < 20 ? 8 + i : h + 4 + i - 20;
        memcpy(&expected[to * pitch + 6 * step], &patch[96 * i], 30 * step);
    }
    if (!verify("region-update"))
        return false;
    TRY(c->Map(stage.Get(), 0, D3D11_MAP_READ_WRITE, 0, &m));
    if (m.RowPitch < row || (size_t)m.DepthPitch < size_t(m.RowPitch) * rows) {
        c->Unmap(stage.Get(), 0);
        return false;
    }
    for (unsigned i = 0; i < rows; i++) {
        ((BYTE *)m.pData)[size_t(m.RowPitch) * i + row - 1] ^= 0x53;
        expected[pitch * i + row - 1] ^= 0x53;
    }
    c->Unmap(stage.Get(), 0);
    c->CopyResource(b.Get(), stage.Get());
    return verify("map-read-write");
}
#undef TRY
int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc != 2) {
        puts("usage: nv12.exe split|warp|native|p010");
        return 2;
    }
    const char *mode = argv[1];
    bool warp = !strcmp(mode, "warp");
    bool split = !strcmp(mode, "split");
    bool ten = !strcmp(mode, "p010");
    if (!warp && !split && !ten && strcmp(mode, "native"))
        return 2;
    if (!warp && !split) {
        char enabled[2] = {};
        if (ten && (GetEnvironmentVariableA("D3D10UMD_YTTRIUM_HEVC", enabled, 2) != 1 ||
                    enabled[0] != '1')) {
            puts("p010 requires D3D10UMD_YTTRIUM_HEVC=1");
            return 2;
        }
        if (GetEnvironmentVariableA("D3D10UMD_YTTRIUM_NV12", enabled, 2) != 1 ||
            enabled[0] != '1') {
            puts("native requires the patched driver and D3D10UMD_YTTRIUM_NV12=1");
            return 2;
        }
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL level;
    printf("mode=%s\n", mode);
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                                 nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &ctx)))
        return 3;
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc = {};
    if (FAILED(device.As(&dx)) || FAILED(dx->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&desc)))
        return 3;
    printf("adapter=%04x:%04x\n", desc.VendorId, desc.DeviceId);
    ComPtr<ID3D11VideoDevice> vid;
    auto hr = device.As(&vid);
    printf("level=%04x video=%08lx profiles=%u\n", level, hr,
           vid ? vid->GetVideoDecoderProfileCount() : 0u);
    for (const auto &wh : {std::pair<UINT, UINT>{640, 360}, {1280, 720}, {1920, 1080}}) {
        if (check(device.Get(), ctx.Get(), wh.first, wh.second, split, ten))
            return 1;
        if (FAILED(device->GetDeviceRemovedReason()))
            return 4;
    }
    if (warp || split)
        return 0;
    for (const auto &wh : {std::pair<UINT, UINT>{318, 178}, {1280, 720}, {1920, 1080}}) {
        if (!probe(device.Get(), ctx.Get(), wh.first, wh.second, ten))
            return 5;
    }
    return 0;
}
