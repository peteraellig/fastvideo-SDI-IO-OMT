// Standards conversion on the graphics processor (Direct3D 11): size, fields, colours and frame rate. Included from main.cpp after capture.h.
//   picture in (UYVY) -> two pictures per interlaced frame -> [smaller: scaled] -> picture for the asked time -> [larger: scaled] -> UYVY out
// The card's time decides: the output asks for the picture at a source time, so sound that is read at the same time stays in step.
// The Mac version (engine/convert.h there, Metal) has the same programs in the same order: change a filter in both.
#pragma once

enum class Fit { Bars, Crop, Stretch }; // 4:3 and 16:9: black bars, cut off, or distorted

Fit parseFit(const std::string& text) {
    if (text == "bars") return Fit::Bars;
    if (text == "crop") return Fit::Crop;
    if (text == "stretch") return Fit::Stretch;
    throw std::runtime_error("Fit must be bars, crop or stretch");
}

// NTSC (486 lines) starts with the lower field, everything else with the upper one.
bool lowerFirst(int height) { return height == 486; }
bool sdColours(int height) { return height < 720; }

// UYVY pictures are textures of half the width: x = U, y = first brightness, z = V, w = second brightness, 0 to 1.
// Two literals: the compiler allows only 16 KB in one.
static const char* const convertShaders[] = {R"hlsl(
SamplerState S : register(s0);
typedef Texture2D<float4> T;
static const float FAR = 0.002; // small movements first: a regular pattern fits again one stripe further
int2 sizeOf(T t) { uint w, h; t.GetDimensions(w, h); return int2(w, h); }

#ifdef LOAD
// ---- UYVY in. Pairs of pixels share one colour sample that sits on the left one.
cbuffer K : register(b0) { int width, height, built, second, interlaced; }; // built: the lines (0 even, 1 odd) this field has; second: it is the later field of the frame
T now : register(t0); T before : register(t1);
RWTexture2D<unorm float> yOut : register(u0); RWTexture2D<unorm float2> cOut : register(u1);
float luma(T b, int x, int y) {
    x = clamp(x, 0, width - 1); y = clamp(y, 0, height - 1);
    const float4 q = b.Load(int3(x >> 1, y, 0));
    return (x & 1) ? q.w : q.y;
}
float2 colour(T b, int x, int y) { return b.Load(int3(clamp(x, 0, width / 2 - 1), clamp(y, 0, height - 1), 0)).xz; }
// A missing line: where nothing moves it is taken from the other field, otherwise made from the lines above and below, along edges.
[numthreads(8, 8, 1)] void load(uint3 id : SV_DispatchThreadID) {
    const uint2 g = id.xy;
    const int row = g.y, cx = g.x;
    if (!interlaced || (row & 1) == built) {
        const float4 q = now.Load(int3(g, 0));
        yOut[uint2(cx * 2, row)] = q.y; yOut[uint2(cx * 2 + 1, row)] = q.w; cOut[g] = q.xz;
        return;
    }
    static const int lean[5] = {0, -1, 1, -2, 2};
    float moving = 0;
    for (int i = 0; i < 2; i++) {
        const int x = cx * 2 + i;
        float m = 0;
        for (int n = -1; n <= 1; n++)
            m = max(m, max(abs(luma(now, x + n, row) - luma(before, x + n, row)),
                           max(abs(luma(now, x + n, row - 1) - luma(before, x + n, row - 1)), abs(luma(now, x + n, row + 1) - luma(before, x + n, row + 1)))));
        const float other = second ? luma(now, x, row) : (luma(now, x, row) + luma(before, x, row)) * 0.5;
        const float up = luma(now, x, row - 1), down = luma(now, x, row + 1);
        float made = clamp((up + down) * 0.5625 - (luma(now, x, row - 3) + luma(now, x, row + 3)) * 0.0625, min(up, down) - 0.02, max(up, down) + 0.02), best = 1e9;
        for (int o = 0; o < 5; o++) {
            const int d = lean[o];
            float s = abs(d) * 0.012;
            for (int j = -1; j <= 1; j++) s += abs(luma(now, x + d + j, row - 1) - luma(now, x - d + j, row + 1));
            if (s < best) { best = s; if (d) made = (luma(now, x + d, row - 1) + luma(now, x - d, row + 1)) * 0.5; }
        }
        const float w = smoothstep(0.02, 0.05, m);
        moving = max(moving, w);
        yOut[uint2(x, row)] = lerp(other, made, w);
    }
    const float2 a = colour(now, cx, row), b = colour(before, cx, row), above = colour(now, cx, row - 1), below = colour(now, cx, row + 1);
    const float2 e = max(abs(a - b), max(abs(above - colour(before, cx, row - 1)), abs(below - colour(before, cx, row + 1))));
    const float f = max(moving, smoothstep(0.02, 0.05, max(e.x, e.y)));
    cOut[g] = lerp(second ? a : (a + b) * 0.5, (above + below) * 0.5, f);
}
#endif

#if defined(ACROSS) || defined(DOWNWARDS) || defined(DOWNWARDS_FINE)
// ---- size. Two passes with ready weights; `first` is the first source sample of each output sample.
struct Weights { int first; float w[40]; };
cbuffer K : register(b0) { int taps, left, top, right, bottom, pad; float2 empty; };
T source : register(t0); StructuredBuffer<Weights> weights : register(t1);
#ifdef DOWNWARDS
RWTexture2D<unorm float2> target : register(u0);
#else
RWTexture2D<float2> target : register(u0);
#endif
[numthreads(8, 8, 1)] void across(uint3 id : SV_DispatchThreadID) {
    const int first = weights[id.x].first, last = sizeOf(source).x - 1; float2 s = 0;
    [loop] for (int i = 0; i < taps; i++) s += weights[id.x].w[i] * source.Load(int3(clamp(first + i, 0, last), id.y, 0)).xy;
    target[id.xy] = s;
}
[numthreads(8, 8, 1)] void downwards(uint3 id : SV_DispatchThreadID) {
    if (int(id.x) < left || int(id.x) >= right || int(id.y) < top || int(id.y) >= bottom) { target[id.xy] = empty; return; }
    const int first = weights[id.y].first, last = sizeOf(source).y - 1; float2 s = 0;
    [loop] for (int i = 0; i < taps; i++) s += weights[id.y].w[i] * source.Load(int3(id.x, clamp(first + i, 0, last), 0)).xy;
    target[id.xy] = saturate(s);
}
#endif

#ifdef RECOLOUR
// SD and HD use other colour equations. Full position (x, y) -> colour sample (x / 2 + 0.25, y).
cbuffer K : register(b0) { float4 column0, column1, column2; };
T y : register(t0); T c : register(t1);
RWTexture2D<unorm float> yOut : register(u0); RWTexture2D<unorm float2> cOut : register(u1);
[numthreads(8, 8, 1)] void recolour(uint3 id : SV_DispatchThreadID) {
    const float2 p = float2(id.xy) + 0.5, q = c.SampleLevel(S, float2(p.x * 0.5 + 0.25, p.y) / sizeOf(c), 0).xy - 128 / 255.0;
    const float3 v = column0.xyz * (y.Load(int3(id.xy, 0)).x - 16 / 255.0) + column1.xyz * q.x + column2.xyz * q.y;
    yOut[id.xy] = saturate(v.x + 16 / 255.0);
    if (!(id.x & 1)) cOut[uint2(id.x / 2, id.y)] = saturate(v.yz + 128 / 255.0);
}
#endif
)hlsl", R"hlsl(
// ---- a picture between two others. v = movement over one source interval; the blocks belong to the picture to be made.
#if defined(SEARCH) || defined(CHOOSE) || defined(BETWEEN)
cbuffer K : register(b0) { float t; int level, top, start, slot; };
#endif

#ifdef HALVE
T a : register(t0); RWTexture2D<float> b : register(u0);
[numthreads(8, 8, 1)] void halve(uint3 id : SV_DispatchThreadID) { b[id.xy] = a.SampleLevel(S, (float2(id.xy) * 2 + 1) / sizeOf(a), 0).x; }
#endif

#ifdef SEARCH
T a : register(t0); T b : register(t1); T coarse : register(t2);
RWTexture2D<float2> result : register(u0); RWStructuredBuffer<uint> remains : register(u1);
float cost(float2 c, float2 v, float2 one) {
    const float2 pa = c - v * t + 1, pb = c + v * (1 - t) + 1;
    float s = 0;
    [unroll] for (int y = -6; y < 6; y += 2) [unroll] for (int x = -6; x < 6; x += 2)
        s += abs(a.SampleLevel(S, (pa + float2(x, y)) * one, 0).x - b.SampleLevel(S, (pb + float2(x, y)) * one, 0).x);
    return s / 36;
}
[numthreads(8, 8, 1)] void search(uint3 id : SV_DispatchThreadID) {
    const int2 g = id.xy; int2 blocks; result.GetDimensions(blocks.x, blocks.y);
    if (any(g >= blocks)) return; // groups reach over the edge; what lies there must not count in `remains`
    const float2 one = 1.0 / sizeOf(a), c = float2(g) * 8 + 4; float2 best = 0; float least = cost(c, 0, one) - 0.002;
    if (top) { const float s = cost(c, 0, one); if (s < least) least = s; }
    else {
        const int2 q = g / 2, last = sizeOf(coarse) - 1, k = (g & 1) * 2 - 1;
        const int2 of[5] = {int2(0, 0), int2(k.x, 0), int2(0, k.y), int2(-k.x, 0), int2(0, -k.y)};
        [loop] for (int i = 0; i < 5; i++) {
            const float2 v = coarse.Load(int3(clamp(q + of[i], 0, last), 0)).xy * 2;
            const float s = cost(c, v, one) + 0.0004 * i; if (s < least) { least = s; best = v; }
        }
    }
    float2 centre = best;
    // The top: whole steps far out, and quarter steps near zero. Without these a slow movement lies between two steps, and in a regular
    // pattern the next stripe fits better than the truth.
    const int range = top ? 6 : 1;
    [loop] for (int fine = 0; fine <= top; fine++) {
        const float pace = fine ? 0.25 : 1;
        [loop] for (int y = -range; y <= range; y++) [loop] for (int x = -range; x <= range; x++) {
            const float2 o = float2(x, y) * pace, v = centre + o; const float s = cost(c, v, one) + (top ? FAR : 0.0006) * length(o);
            if (s < least) { least = s; best = v; }
        }
    }
    if (level == start) {
        centre = best;
        [loop] for (int y = -1; y <= 1; y++) [loop] for (int x = -1; x <= 1; x++) { const float2 v = centre + float2(x, y) * 0.5; const float s = cost(c, v, one) + 0.0001; if (s < least) { least = s; best = v; } }
        InterlockedAdd(remains[slot], uint(saturate(least) * 1000));
    }
    result[g] = best;
}
#endif

#ifdef MEDIAN
// Lone wrong vectors go: the one closest to all its neighbours stays.
T source : register(t0); RWTexture2D<float2> result : register(u0);
[numthreads(8, 8, 1)] void median9(uint3 id : SV_DispatchThreadID) {
    const int2 last = sizeOf(source) - 1; float2 v[9]; int k;
    [unroll] for (k = 0; k < 9; k++) v[k] = source.Load(int3(clamp(int2(id.xy) + int2(k % 3 - 1, k / 3 - 1), 0, last), 0)).xy;
    float least = 1e9; float2 best = v[4];
    [unroll] for (k = 0; k < 9; k++) { float s = 0; [unroll] for (int j = 0; j < 9; j++) s += length(v[k] - v[j]); if (k == 4) s *= 0.8; if (s < least) { least = s; best = v[k]; } }
    result[id.xy] = best;
}
#endif

#ifdef CHOOSE
// Every 2x2 pixels choose among the vectors of the surrounding blocks, by brightness and colour (half size pictures; colour is half wide already).
T a : register(t0); T b : register(t1); T field : register(t2); T ca : register(t3); T cb : register(t4);
RWTexture2D<float2> result : register(u0);
[numthreads(8, 8, 1)] void choose(uint3 id : SV_DispatchThreadID) {
    const float2 x = float2(id.xy) + 0.5, tall = float2(1, 2) / sizeOf(ca), one = 1.0 / sizeOf(a); const int2 last = sizeOf(field) - 1;
    const float block = start ? 8 : 4, scale = start ? 1 : 0.5; const int2 q = int2(floor((x - block / 2) / block));
    float2 v[5] = {float2(0, 0), float2(0, 0), float2(0, 0), float2(0, 0), float2(0, 0)}; bool fresh[5] = {true, false, false, false, false};
    bool several = false; int k;
    [unroll] for (k = 0; k < 4; k++) {
        v[k + 1] = field.Load(int3(clamp(q + int2(k & 1, k >> 1), 0, last), 0)).xy * scale;
        bool known = false;
        [unroll] for (int j = 0; j <= k; j++) known = known || (fresh[j] && all(abs(v[k + 1] - v[j]) < 0.01));
        fresh[k + 1] = !known; several = several || !known;
    }
    float2 best = 0; float least = 1e9;
    if (several) [loop] for (k = 0; k < 5; k++) {
        if (!fresh[k]) continue;
        const float2 w = v[k]; float s = 0;
        [unroll] for (int j = -1; j <= 1; j++) [unroll] for (int i = -1; i <= 1; i++) {
            const float2 pa = x + float2(i, j) - w * t, pb = x + float2(i, j) + w * (1 - t);
            const float2 z = abs(ca.SampleLevel(S, pa * tall, 0).xy - cb.SampleLevel(S, pb * tall, 0).xy);
            s += abs(a.SampleLevel(S, pa * one, 0).x - b.SampleLevel(S, pb * one, 0).x) + (z.x + z.y) * 0.9;
        }
        s = s / 9 + (k ? 0 : 0.004);
        if (s < least) { least = s; best = w; }
    }
    result[id.xy] = best * 2;
}
#endif

#ifdef BETWEEN
T a : register(t0); T b : register(t1); T field : register(t2); T ca : register(t3); T cb : register(t4);
RWTexture2D<unorm float> yOut : register(u0); RWTexture2D<unorm float2> cOut : register(u1);
[numthreads(8, 8, 1)] void between(uint3 id : SV_DispatchThreadID) {
    const int2 g = id.xy;
    const float2 one = 1.0 / sizeOf(a), oneC = 1.0 / sizeOf(ca), v = field.Load(int3(min(g / 2, sizeOf(field) - 1), 0)).xy, pa = float2(g) + 0.5 - v * t, pb = float2(g) + 0.5 + v * (1 - t);
    const float ya = a.SampleLevel(S, pa * one, 0).x, yb = b.SampleLevel(S, pb * one, 0).x;
    const float2 narrow = float2(0.5, 1), shift = float2(0.25, 0);
    const float2 c1 = ca.SampleLevel(S, (pa * narrow + shift) * oneC, 0).xy, c2 = cb.SampleLevel(S, (pb * narrow + shift) * oneC, 0).xy, d = abs(c1 - c2);
    // The two disagree (something was covered): take the nearer picture alone.
    const float w = lerp(t, step(0.5, t), smoothstep(0.02, 0.08, max(abs(ya - yb), max(d.x, d.y))));
    yOut[g] = lerp(ya, yb, w);
    if (!(g.x & 1)) cOut[uint2(g.x / 2, g.y)] = lerp(c1, c2, w);
}
#endif

#ifdef STORE
// ---- UYVY out. Interlaced: the lines come in turn from two pictures, a little softened so that fine lines do not flicker.
cbuffer K : register(b0) { int width, height, interlaced, lower; };
T y0 : register(t0); T c0 : register(t1); T y1 : register(t2); T c1 : register(t3);
RWTexture2D<uint4> bytes : register(u0);
[numthreads(8, 8, 1)] void store(uint3 id : SV_DispatchThreadID) {
    const int2 g = id.xy; const int l = g.x * 2; float a, b; float2 c;
    if (!interlaced) { a = y0.Load(int3(l, g.y, 0)).x; b = y0.Load(int3(l + 1, g.y, 0)).x; c = c0.Load(int3(g, 0)).xy; }
    else {
        const bool second = (g.y & 1) != lower;
        a = b = 0; c = 0;
        [unroll] for (int d = -1; d <= 1; d++) {
            const float w = d ? 0.25 : 0.5; const int y = clamp(g.y + d, 0, height - 1);
            if (second) { a += w * y1.Load(int3(l, y, 0)).x; b += w * y1.Load(int3(l + 1, y, 0)).x; c += w * c1.Load(int3(g.x, y, 0)).xy; }
            else { a += w * y0.Load(int3(l, y, 0)).x; b += w * y0.Load(int3(l + 1, y, 0)).x; c += w * c0.Load(int3(g.x, y, 0)).xy; }
        }
    }
    bytes[g] = uint4(clamp(float4(c.x, a, c.y, b) * 255.0 + 0.5, 1.0, 254.9));
}
#endif
)hlsl"};

// The graphics processor and its programs, made once. Used by one thread only (the one that feeds the card).
struct Graphics {
    CComPtr<ID3D11Device> device;
    CComPtr<ID3D11DeviceContext> context;
    std::string name;
    CComPtr<ID3D11ComputeShader> load, across, downwards, downwardsFine, recolour, halve, search, median, choose, between, store;
    CComPtr<ID3D11Buffer> constants;
    static Graphics& get() { static Graphics value; return value; }

    static void must(HRESULT result, const char* what) {
        if (SUCCEEDED(result)) return;
        char text[200];
        sprintf_s(text, "Standards converter: %s failed (0x%08lX)", what, static_cast<unsigned long>(result));
        throw std::runtime_error(text);
    }

private:
    CComPtr<ID3D11ComputeShader> make(const char* entry, const char* define) {
        static const std::string source = std::string(convertShaders[0]) + convertShaders[1];
        const D3D_SHADER_MACRO macros[] = {{define, "1"}, {nullptr, nullptr}};
        CComPtr<ID3DBlob> code, problem;
        const HRESULT result = D3DCompile(source.data(), source.size(), entry, macros, nullptr, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &problem);
        if (FAILED(result)) throw std::runtime_error(std::string("Standards converter: ") + entry + ": " + (problem ? static_cast<const char*>(problem->GetBufferPointer()) : "does not compile"));
        CComPtr<ID3D11ComputeShader> shader;
        must(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader), entry);
        return shader;
    }
    Graphics() {
        // The fastest one first; in a laptop that is the separate card, not the one in the processor. SDI_GPU=part of the name chooses for a test.
        CComPtr<IDXGIFactory6> factory;
        must(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "graphics system");
        char wanted[100]{};
        GetEnvironmentVariableA("SDI_GPU", wanted, sizeof(wanted));
        for (UINT i = 0; !device; ++i) {
            CComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != S_OK) break;
            DXGI_ADAPTER_DESC1 about{};
            adapter->GetDesc1(&about);
            name = utf8(CComBSTR(about.Description));
            if ((about.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || name.find(wanted) == std::string::npos) continue;
            const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
            context.Release();
            if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_SINGLETHREADED, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) device.Release();
        }
        if (!device) throw std::runtime_error("The standards converter needs a graphics card with Direct3D 11");
        // Before the windows of other programs; not every driver lets us.
        if (CComQIPtr<IDXGIDevice> dxgi(device); dxgi) dxgi->SetGPUThreadPriority(7);
        load = make("load", "LOAD"); across = make("across", "ACROSS"); downwards = make("downwards", "DOWNWARDS"); downwardsFine = make("downwards", "DOWNWARDS_FINE");
        recolour = make("recolour", "RECOLOUR"); halve = make("halve", "HALVE"); search = make("search", "SEARCH"); median = make("median9", "MEDIAN");
        choose = make("choose", "CHOOSE"); between = make("between", "BETWEEN"); store = make("store", "STORE");
        const D3D11_BUFFER_DESC block{64, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        must(device->CreateBuffer(&block, nullptr, &constants), "buffer");
        CComPtr<ID3D11SamplerState> sampler;
        D3D11_SAMPLER_DESC linear{};
        linear.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        linear.AddressU = linear.AddressV = linear.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        linear.ComparisonFunc = D3D11_COMPARISON_NEVER;
        must(device->CreateSamplerState(&linear, &sampler), "sampler");
        context->CSSetSamplers(0, 1, &sampler.p);
        context->CSSetConstantBuffers(0, 1, &constants.p);
    }
};

class PictureConverter {
    struct Texture {
        CComPtr<ID3D11Texture2D> data;
        CComPtr<ID3D11ShaderResourceView> read;
        CComPtr<ID3D11UnorderedAccessView> write;
        int width = 0, height = 0;
    };
    struct Planes { Texture y, c; }; // brightness, and colour at half the width
    struct Picture { Planes planes; int64_t time = 0; };
    // As the shaders have them; at most 64 bytes.
    struct Load { int width, height, built, second, interlaced; };
    struct Scale { int taps, left, top, right, bottom, pad; float empty[2]; };
    struct Weights { int first; float w[40]; };
    struct Between { float t; int level, top, start, slot; };
    struct Store { int width, height, interlaced, lower; };

    Graphics& gpu = Graphics::get();
    const int sw, sh, dw, dh;
    const bool sourceFields, outputFields, scaling, smallerFirst, recolouring;
    const int64_t framePeriod; // of the source, 100 ns
    bool smooth = false, whole = false; // pictures in between are made; the two rates are equal or multiples
    std::array<Texture, 2> raw; // the arriving frame and the one before
    size_t rawNext = 0;
    bool haveRaw = false;
    std::deque<Picture> pictures;  // the newest last
    std::vector<Planes> spare;
    Planes loaded{}, passY{}, unmatched{}, made[2], sized[2];
    CComPtr<ID3D11ShaderResourceView> weights[3];
    Scale scaleY[2]{}, scaleC[2]{};
    float matrix[3][4]{}; // columns
    int levels = 5, start = 1;
    Texture halved[2][6], vectors[6], calm[6], chosen, result;
    CComPtr<ID3D11Texture2D> resultCopy;
    CComPtr<ID3D11Buffer> left, leftCopy;
    CComPtr<ID3D11UnorderedAccessView> leftWrite;

    Texture texture(DXGI_FORMAT format, int width, int height) {
        Texture t;
        t.width = width; t.height = height;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = width; d.Height = height; d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        Graphics::must(gpu.device->CreateTexture2D(&d, nullptr, &t.data), "memory for pictures");
        Graphics::must(gpu.device->CreateShaderResourceView(t.data, nullptr, &t.read), "picture view");
        Graphics::must(gpu.device->CreateUnorderedAccessView(t.data, nullptr, &t.write), "picture view");
        return t;
    }
    Planes planes(int width, int height, bool fine = false) {
        return {texture(fine ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R8_UNORM, width, height), texture(fine ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R8G8_UNORM, width / 2, height)};
    }

    // Lanczos-3 for `count` output samples; `position` says where each one lies among the source samples, `factor` = source samples per output sample.
    template <class Position> CComPtr<ID3D11ShaderResourceView> weigh(int count, double factor, Position position, int& taps) {
        const double wide = std::max(factor, 1.0);
        taps = std::min(40, 2 * static_cast<int>(std::ceil(3 * wide)));
        std::vector<Weights> w(count);
        for (int i = 0; i < count; ++i) {
            const double p = position(i);
            double sum = 0;
            w[i].first = static_cast<int>(std::floor(p)) - taps / 2 + 1;
            for (int j = 0; j < taps; ++j) {
                const double x = std::fabs((w[i].first + j - p) / wide), q = 3.14159265358979 * x;
                sum += w[i].w[j] = static_cast<float>(x < 1e-6 ? 1 : x >= 3 ? 0 : 3 * std::sin(q) * std::sin(q / 3) / (q * q));
            }
            for (int j = 0; j < taps; ++j) w[i].w[j] = static_cast<float>(w[i].w[j] / sum);
        }
        const D3D11_BUFFER_DESC d{static_cast<UINT>(count * sizeof(Weights)), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Weights)};
        const D3D11_SUBRESOURCE_DATA data{w.data(), 0, 0};
        CComPtr<ID3D11Buffer> buffer;
        CComPtr<ID3D11ShaderResourceView> view;
        Graphics::must(gpu.device->CreateBuffer(&d, &data, &buffer), "buffer");
        Graphics::must(gpu.device->CreateShaderResourceView(buffer, nullptr, &view), "buffer view");
        return view;
    }
    static double shape(int width, int height) { return height < 720 ? 4.0 / 3 : static_cast<double>(width) / height; } // SD is 4:3
    void prepareScaling(Fit fit) {
        const double in = shape(sw, sh), out = shape(dw, dh);
        double width = dw, height = dh; // of the source picture on the output; larger than it = cut off
        if (fit != Fit::Stretch && std::fabs(in - out) > 0.01) {
            if ((in < out) == (fit == Fit::Bars)) width = std::round(dw * in / out / 2) * 2;
            else height = std::round(dh * out / in / 2) * 2;
        }
        const double x0 = (dw - width) / 2, y0 = (dh - height) / 2, fx = sw / width, fy = sh / height;
        int taps = 0;
        const int leftEdge = std::max(0, static_cast<int>(x0)) & ~1, right = dw - leftEdge, top = std::max(0, static_cast<int>(y0)), bottom = dh - top;
        const float black = 16 / 255.0f, grey = 128 / 255.0f;
        weights[0] = weigh(dw, fx, [&](int i) { return (i + 0.5 - x0) * fx - 0.5; }, taps);
        scaleY[0] = {taps, leftEdge, top, right, bottom, 0, {black, 0}};
        weights[1] = weigh(dh, fy, [&](int i) { return (i + 0.5 - y0) * fy - 0.5; }, taps);
        scaleY[1] = {taps, leftEdge, top, right, bottom, 0, {black, 0}};
        weights[2] = weigh(dw / 2, fx, [&](int i) { return ((2 * i + 0.5 - x0) * fx - 0.5) / 2; }, taps); // on the left pixel of each pair
        scaleC[0] = {taps, leftEdge / 2, top, right / 2, bottom, 0, {grey, grey}};
        scaleC[1] = scaleC[0]; scaleC[1].taps = scaleY[1].taps;
    }
    // YCbCr of one colour equation to the other, both in video range.
    void prepareColours() {
        const double kr1 = sdColours(sh) ? 0.299 : 0.2126, kb1 = sdColours(sh) ? 0.114 : 0.0722, kr2 = sdColours(dh) ? 0.299 : 0.2126, kb2 = sdColours(dh) ? 0.114 : 0.0722;
        for (int column = 0; column < 3; ++column) {
            const double y = column == 0 ? 1 / 219.0 : 0, cb = column == 1 ? 1 / 224.0 : 0, cr = column == 2 ? 1 / 224.0 : 0;
            const double r = y + 2 * (1 - kr1) * cr, b = y + 2 * (1 - kb1) * cb, g = (y - kr1 * r - kb1 * b) / (1 - kr1 - kb1);
            const double l = kr2 * r + (1 - kr2 - kb2) * g + kb2 * b;
            matrix[column][0] = static_cast<float>(l * 219);
            matrix[column][1] = static_cast<float>((b - l) / (2 * (1 - kb2)) * 224);
            matrix[column][2] = static_cast<float>((r - l) / (2 * (1 - kr2)) * 224);
        }
    }

    // One program over width x height. Everything is let go of afterwards: a texture may not be read and written at the same time.
    template <class Constants>
    void run(ID3D11ComputeShader* program, const Constants& k, std::initializer_list<ID3D11ShaderResourceView*> from, std::initializer_list<ID3D11UnorderedAccessView*> to, int width, int height) {
        static_assert(sizeof(Constants) <= 64);
        char bytes[64]{};
        std::memcpy(bytes, &k, sizeof(k));
        auto* c = gpu.context.p;
        c->UpdateSubresource(gpu.constants, 0, nullptr, bytes, 0, 0);
        c->CSSetShader(program, nullptr, 0);
        c->CSSetShaderResources(0, static_cast<UINT>(from.size()), from.begin());
        c->CSSetUnorderedAccessViews(0, static_cast<UINT>(to.size()), to.begin(), nullptr);
        c->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        ID3D11ShaderResourceView* const noRead[5]{};
        ID3D11UnorderedAccessView* const noWrite[2]{};
        c->CSSetShaderResources(0, 5, noRead);
        c->CSSetUnorderedAccessViews(0, 2, noWrite, nullptr);
    }
    void resize(const Planes& from, const Planes& to) {
        const Planes& target = recolouring ? unmatched : to;
        ID3D11ComputeShader* second = recolouring ? gpu.downwardsFine : gpu.downwards;
        run(gpu.across, scaleY[0], {from.y.read, weights[0]}, {passY.y.write}, dw, sh);
        run(second, scaleY[1], {passY.y.read, weights[1]}, {target.y.write}, dw, dh);
        run(gpu.across, scaleC[0], {from.c.read, weights[2]}, {passY.c.write}, dw / 2, sh);
        run(second, scaleC[1], {passY.c.read, weights[1]}, {target.c.write}, dw / 2, dh);
        if (recolouring) run(gpu.recolour, matrix, {unmatched.y.read, unmatched.c.read}, {to.y.write, to.c.write}, dw, dh);
    }
    void interpolate(const Planes& a, const Planes& b, float t, const Planes& to, int slot) {
        const int width = a.y.width, height = a.y.height;
        Between p{t, 0, 0, start, slot};
        for (int i = 1; i < levels; ++i)
            for (int k = 0; k < 2; ++k) run(gpu.halve, p, {i == 1 ? (k ? b.y.read : a.y.read) : halved[k][i - 1].read}, {halved[k][i].write}, width >> i, height >> i);
        for (int i = levels - 1; i >= start; --i) {
            p.level = i; p.top = i == levels - 1;
            const int w = vectors[i].width, h = vectors[i].height;
            run(gpu.search, p, {i ? halved[0][i].read : a.y.read, i ? halved[1][i].read : b.y.read, p.top ? calm[i].read : calm[i + 1].read}, {vectors[i].write, leftWrite}, w, h);
            run(gpu.median, p, {vectors[i].read}, {calm[i].write}, w, h);
        }
        run(gpu.choose, p, {halved[0][1].read, halved[1][1].read, calm[start].read, a.c.read, b.c.read}, {chosen.write}, width / 2, height / 2);
        run(gpu.between, p, {a.y.read, b.y.read, chosen.read, a.c.read, b.c.read}, {to.y.write, to.c.write}, width, height);
    }
    // Waits until the graphics processor is done.
    D3D11_MAPPED_SUBRESOURCE map(ID3D11Resource* resource) {
        D3D11_MAPPED_SUBRESOURCE bytes{};
        Graphics::must(gpu.context->Map(resource, 0, D3D11_MAP_READ, 0, &bytes), "graphics processor");
        return bytes;
    }

    // Without pictures in between: when the asked times come close to the moment one source picture takes over from the next, they are
    // moved half a picture back (or forward again). Otherwise the smallest wobble would show one picture twice and leave another out.
    int64_t step = 0;
    void steady(int64_t time) {
        if (smooth || !whole) return;
        const auto shown = pictures[view(time).first].time;
        const int64_t behind = time + step - shown, period = picturePeriod();
        if (behind >= 0 && behind < period && (behind < period / 10 || behind > period * 9 / 10)) step = step ? 0 : -period / 2;
    }

    // What is shown at a time: one picture, or two and how far between them.
    struct View { size_t first = 0; float t = 0; };
    View view(int64_t time) {
        size_t i = 0;
        if (!smooth) time += step;
        while (i + 1 < pictures.size() && pictures[i + 1].time <= time) ++i;
        if (!smooth || time <= pictures[i].time) return {i, 0};
        if (i + 1 >= pictures.size()) { if (time - pictures[i].time > picturePeriod() / 20) ++starved; return {i, 0}; }
        const int64_t gap = pictures[i + 1].time - pictures[i].time;
        if (gap > picturePeriod() * 5 / 2) return {i, 0};
        const float t = static_cast<float>(time - pictures[i].time) / static_cast<float>(gap);
        return t < 0.03f ? View{i, 0} : t > 0.97f ? View{i + 1, 0} : View{i, t};
    }

public:
    uint64_t starved = 0, cuts = 0, interpolated = 0; // no later picture in time; scene changes; pictures made from two
    bool stale = false; // the last one asked for had to be repeated because nothing newer arrived

    // `wantSmooth`: make pictures in between where the two rates do not fit. `keep`: how many pictures wait here at most.
    PictureConverter(int width, int height, int rateN, int rateD, bool interlaced, const ModeInfo& out, bool wantSmooth, Fit fit, size_t keep)
        : sw(width), sh(height), dw(out.width), dh(out.height), sourceFields(interlaced), outputFields(out.interlaced), scaling(sw != dw || sh != dh),
          smallerFirst(scaling && static_cast<int64_t>(dw) * dh < static_cast<int64_t>(sw) * sh), recolouring(scaling && sdColours(sh) != sdColours(dh)),
          framePeriod(10000000LL * rateD / rateN) {
        if (sw % 2 || dw % 2 || sw < 320 || sh < 200) throw std::runtime_error("The standards converter cannot use this picture size");
        // Whole multiples (25 to 50, 50 to 25) and equal rates need nothing in between.
        const double a = static_cast<double>(rateN) / rateD * (interlaced ? 2 : 1), b = static_cast<double>(out.rateN) / out.rateD * (out.interlaced ? 2 : 1);
        const double ratio = a > b ? a / b : b / a;
        whole = std::fabs(ratio - std::round(ratio)) <= 0.0005 * ratio;
        smooth = wantSmooth && !whole;
        for (auto& r : raw) r = texture(DXGI_FORMAT_R8G8B8A8_UNORM, sw / 2, sh);
        result = texture(DXGI_FORMAT_R8G8B8A8_UINT, dw / 2, dh);
        D3D11_TEXTURE2D_DESC copy{};
        result.data->GetDesc(&copy);
        copy.Usage = D3D11_USAGE_STAGING; copy.BindFlags = 0; copy.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Graphics::must(gpu.device->CreateTexture2D(&copy, nullptr, &resultCopy), "memory for pictures");
        D3D11_BUFFER_DESC count{8, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
        Graphics::must(gpu.device->CreateBuffer(&count, nullptr, &left), "buffer");
        Graphics::must(gpu.device->CreateUnorderedAccessView(left, nullptr, &leftWrite), "buffer view");
        count = {8, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        Graphics::must(gpu.device->CreateBuffer(&count, nullptr, &leftCopy), "buffer");
        const int w = smallerFirst ? dw : sw, h = smallerFirst ? dh : sh;
        for (size_t i = 0; i < keep + 2; ++i) spare.push_back(planes(w, h));
        if (scaling) {
            prepareScaling(fit);
            passY = planes(dw, sh, true);
            if (recolouring) { prepareColours(); unmatched = planes(dw, dh, true); }
            if (smallerFirst) loaded = planes(sw, sh);
            else for (int i = 0; i < (outputFields ? 2 : 1); ++i) sized[i] = planes(dw, dh);
        }
        if (smooth) {
            levels = h > 1200 ? 6 : 5; start = h < 720 ? 0 : 1;
            for (int i = 0; i < (outputFields ? 2 : 1); ++i) made[i] = planes(w, h);
            for (int i = 0; i < levels; ++i) {
                if (i) for (auto& side : halved) side[i] = texture(DXGI_FORMAT_R16_FLOAT, w >> i, h >> i);
                vectors[i] = texture(DXGI_FORMAT_R16G16_FLOAT, ((w >> i) + 7) / 8, ((h >> i) + 7) / 8);
                calm[i] = texture(DXGI_FORMAT_R16G16_FLOAT, ((w >> i) + 7) / 8, ((h >> i) + 7) / 8);
            }
            chosen = texture(DXGI_FORMAT_R16G16_FLOAT, w / 2, h / 2);
        }
    }
    PictureConverter(const PictureConverter&) = delete;
    PictureConverter& operator=(const PictureConverter&) = delete;

    int64_t picturePeriod() const { return sourceFields ? framePeriod / 2 : framePeriod; }
    bool makesPictures() const { return smooth; }
    // How much later than the newest picture the output must ask, so that everything it needs has arrived.
    int64_t reserve(const ModeInfo& out) const {
        return (smooth ? picturePeriod() : 0) + (outputFields ? 5000000LL * out.rateD / out.rateN : 0);
    }
    // How much older than asked for the picture shown is on average; sound that waits as long fits best.
    int64_t behind() const { return smooth ? 0 : picturePeriod() / 2; }
    bool empty() const { return pictures.empty(); }

    // The next picture of the source, every one and in order: the fields need the one before.
    void add(const VideoPicture& picture) {
        if (picture.width != sw || picture.height != sh) return;
        const Texture& now = raw[rawNext];
        gpu.context->UpdateSubresource(now.data, 0, nullptr, picture.pixels.data(), static_cast<UINT>(sw) * 2, 0);
        const Texture& before = haveRaw ? raw[rawNext ^ 1] : now;
        for (int field = 0; field < (sourceFields ? 2 : 1); ++field) {
            if (spare.empty()) { spare.push_back(pictures.front().planes); pictures.pop_front(); }
            const Planes target = spare.back();
            spare.pop_back();
            const Load k{sw, sh, field ^ (lowerFirst(sh) ? 1 : 0), field, sourceFields};
            const Planes& first = smallerFirst ? loaded : target;
            run(gpu.load, k, {now.read, before.read}, {first.y.write, first.c.write}, sw / 2, sh);
            if (smallerFirst) resize(loaded, target);
            pictures.push_back({target, picture.timestamp + field * framePeriod / 2});
        }
        gpu.context->Flush(); // starts now, while there is time
        rawNext ^= 1; haveRaw = true;
    }

    // The output picture for source time `time` into `out` (UYVY, dw x dh). false = there is no picture yet.
    bool render(int64_t time, int64_t outputPeriod, uint8_t* out) {
        if (pictures.empty()) return false;
        steady(time);
        View shown[2] = {view(time), view(time + (outputFields ? outputPeriod / 2 : 0))};
        stale = time + step - pictures[shown[0].first].time > picturePeriod() * 3 / 2;
        const int count = outputFields ? 2 : 1;
        for (int attempt = 0;; ++attempt) {
            const bool making = shown[0].t > 0 || (count == 2 && shown[1].t > 0);
            const UINT none[4]{};
            if (making) gpu.context->ClearUnorderedAccessViewUint(leftWrite, none);
            Planes picture[2];
            for (int i = 0; i < count; ++i) {
                picture[i] = pictures[shown[i].first].planes;
                if (shown[i].t > 0) { interpolate(picture[i], pictures[shown[i].first + 1].planes, shown[i].t, made[i], i); picture[i] = made[i]; }
                if (scaling && !smallerFirst) { resize(picture[i], sized[i]); picture[i] = sized[i]; }
            }
            if (count == 1) picture[1] = picture[0];
            const Store k{dw, dh, outputFields, lowerFirst(dh)};
            run(gpu.store, k, {picture[0].y.read, picture[0].c.read, picture[1].y.read, picture[1].c.read}, {result.write}, dw / 2, dh);
            gpu.context->CopyResource(resultCopy, result.data);
            if (making) gpu.context->CopyResource(leftCopy, left);
            // Two pictures that have nothing in common are a scene change: show the nearer one instead of a mixture.
            bool again = false;
            if (making) {
                const auto* sums = static_cast<const uint32_t*>(map(leftCopy).pData);
                const uint32_t sum[2] = {sums[0], sums[1]};
                gpu.context->Unmap(leftCopy, 0);
                for (int i = 0; i < count; ++i) {
                    if (shown[i].t <= 0) continue;
                    const double error = sum[i] / 1000.0 / (static_cast<double>(vectors[start].width) * vectors[start].height);
                    if (error > 0.02) { if (shown[i].t >= 0.5f) ++shown[i].first; shown[i].t = 0; ++cuts; again = true; }
                    else ++interpolated;
                }
            }
            if (!again || attempt) break;
        }
        const auto bytes = map(resultCopy);
        for (int row = 0; row < dh; ++row)
            std::memcpy(out + static_cast<size_t>(row) * dw * 2, static_cast<const uint8_t*>(bytes.pData) + static_cast<size_t>(row) * bytes.RowPitch, static_cast<size_t>(dw) * 2);
        gpu.context->Unmap(resultCopy, 0);
        // Pictures that are over go back; one before the shown one stays in case the time steps back a little.
        while (shown[0].first > 1) { spare.push_back(pictures.front().planes); pictures.pop_front(); --shown[0].first; }
        return true;
    }
};
