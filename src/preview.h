// Small live pictures and audio levels for the window. The program hands over a block of shared memory (its name is in the environment variable
// SDI_PREVIEW); without it nothing here runs. The media threads only ever make a tiny copy, and only when the last picture is
// finished: they never wait for this. Colour conversion and JPEG happen on a thread of low priority.
// Included from main.cpp inside its anonymous namespace.
#pragma once

// The layout is shared with gui/PreviewMemory.cs.
struct PreviewHeader {
    uint32_t magic;             // previewMagic, written by the program
    volatile LONG wanted;       // the program shows pictures now (0 while the window is minimised)
    volatile LONG sequence;     // odd while the picture is being written
    uint32_t length;            // bytes of the JPEG behind the header
    volatile LONG soundBlocks;  // counts up with every block of sound: when it stands still, no sound arrives
    volatile LONG channels;     // how many channels arrive, at most 16
    float levels[16];           // peak of each channel, 1 = full scale; rises at once, falls slowly (see sound())
    uint32_t reserved[2];
};
static_assert(sizeof(PreviewHeader) == 96);
constexpr uint32_t previewMagic = 0x32565053; // "SPV2"
constexpr size_t previewBytes = 128 * 1024;
// The audio devices of the matrix (audio_desk.h), at the very end of the block: eight sources, then the target.
struct PreviewDevice { volatile LONG state, channels, ppm, delayMs; float levels[16]; }; // state: DeviceState
constexpr size_t previewDevices = previewBytes - 9 * sizeof(PreviewDevice);

class Preview {
    HANDLE mapping = nullptr;
    PreviewHeader* header = nullptr;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    bool closing = false;
    std::atomic<bool> busy{false};
    std::chrono::steady_clock::time_point last{};
    // the small picture: brightness and both colour values for every pixel
    static constexpr int rows = 136;
    int width = 0;
    bool sd = false;
    std::vector<uint8_t> pixels;
    float held[16]{};

public:
    Preview() {
        wchar_t name[200]{};
        const DWORD length = GetEnvironmentVariableW(L"SDI_PREVIEW", name, 200);
        if (!length || length >= 200) return;
        mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
        if (!mapping) return;
        header = static_cast<PreviewHeader*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, previewBytes));
        if (!header || header->magic != previewMagic) return;
        worker = std::thread([this] { run(); });
        SetThreadPriority(worker.native_handle(), THREAD_PRIORITY_LOWEST);
    }
    ~Preview() {
        { std::lock_guard lock(mutex); closing = true; }
        wake.notify_all();
        if (worker.joinable()) worker.join();
        if (header) UnmapViewOfFile(header);
        if (mapping) CloseHandle(mapping);
    }
    Preview(const Preview&) = delete;
    Preview& operator=(const Preview&) = delete;

    // Offers a UYVY picture; about five per second are taken. Never throws and never waits.
    void offer(const uint8_t* uyvy, int stride, int sourceWidth, int sourceHeight) noexcept {
        if (!worker.joinable() || !header->wanted || busy || sourceWidth < 320 || sourceHeight < rows * 2) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::milliseconds(190)) return;
        last = now;
        try {
            sd = sourceHeight < 720;
            width = sd ? 180 : 240;
            pixels.resize(static_cast<size_t>(width) * rows * 3);
            uint8_t* out = pixels.data();
            for (int y = 0; y < rows; ++y) {
                // even lines only: one field of an interlaced picture, so movement shows no comb
                const uint8_t* line = uyvy + static_cast<size_t>((static_cast<int64_t>(y) * sourceHeight / rows) & ~1) * stride;
                for (int x = 0; x < width; ++x, out += 3) {
                    const int from = static_cast<int>(static_cast<int64_t>(x) * sourceWidth / width) & ~1;
                    const int until = std::max(from + 2, static_cast<int>(static_cast<int64_t>(x + 1) * sourceWidth / width) & ~1);
                    int brightness = 0;
                    for (int i = from; i < until; ++i) brightness += line[i * 2 + 1];
                    out[0] = static_cast<uint8_t>(brightness / (until - from));
                    out[1] = line[from * 2];
                    out[2] = line[from * 2 + 2];
                }
            }
        } catch (...) { return; }
        { std::lock_guard lock(mutex); busy = true; }
        wake.notify_one();
    }

    // Measures a block of sound; sample(channel, index) is 1 at full scale. Like a studio peak meter the level rises at once and
    // falls 20 dB in 1.7 s, so the program sees every peak however seldom it looks. Called by one thread only, never waits.
    template <class Sample>
    void sound(int channelCount, int samples, Sample sample) noexcept {
        if (!worker.joinable() || samples < 1) return;
        const int count = std::clamp(channelCount, 0, 16);
        const float fall = std::pow(10.0f, -20.0f / 1.7f / 20.0f * samples / 48000.0f);
        for (int c = 0; c < 16; ++c) {
            float peak = 0;
            if (c < count) for (int i = 0; i < samples; ++i) peak = std::max(peak, std::fabs(static_cast<float>(sample(c, i))));
            held[c] = c < count ? std::max(peak, held[c] * fall) : 0.0f;
            header->levels[c] = held[c];
        }
        header->channels = count;
        InterlockedIncrement(&header->soundBlocks);
    }

    void device(int index, LONG state, LONG channels, LONG ppm, LONG delayMs, const float* levels) noexcept {
        if (!worker.joinable()) return;
        auto& to = reinterpret_cast<PreviewDevice*>(reinterpret_cast<uint8_t*>(header) + previewDevices)[index];
        to.state = state; to.channels = channels; to.ppm = ppm; to.delayMs = delayMs;
        std::copy_n(levels, 16, to.levels);
    }

private:
    void run() {
        // Any failure only ends the small pictures, never the transmission.
        try {
            ComScope scope;
            CComPtr<IWICImagingFactory> factory;
            check(factory.CoCreateInstance(CLSID_WICImagingFactory), "Picture encoder");
            std::vector<uint8_t> bgr;
            for (;;) {
                {
                    std::unique_lock lock(mutex);
                    wake.wait(lock, [this] { return closing || busy; });
                    if (closing) return;
                }
                convert(bgr);
                publish(factory, bgr);
                busy = false;
            }
        } catch (...) {} // `busy` stays set, so no more copies are made
    }

    void convert(std::vector<uint8_t>& bgr) const {
        bgr.resize(pixels.size());
        const float rv = sd ? 1.596f : 1.793f, gu = sd ? 0.391f : 0.213f, gv = sd ? 0.813f : 0.533f, bu = sd ? 2.018f : 2.112f;
        auto byte = [](float value) { return static_cast<uint8_t>(std::clamp(value, 0.0f, 255.0f)); };
        for (size_t i = 0; i < pixels.size(); i += 3) {
            const float y = (pixels[i] - 16) * 1.164f + 0.5f, u = pixels[i + 1] - 128.0f, v = pixels[i + 2] - 128.0f;
            bgr[i] = byte(y + bu * u);
            bgr[i + 1] = byte(y - gu * u - gv * v);
            bgr[i + 2] = byte(y + rv * v);
        }
    }

    void publish(IWICImagingFactory* factory, std::vector<uint8_t>& bgr) {
        CComPtr<IStream> stream;
        check(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "Picture memory");
        CComPtr<IWICBitmapEncoder> encoder;
        check(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder), "JPEG encoder");
        check(encoder->Initialize(stream, WICBitmapEncoderNoCache), "JPEG encoder");
        CComPtr<IWICBitmapFrameEncode> frame;
        CComPtr<IPropertyBag2> options;
        check(encoder->CreateNewFrame(&frame, &options), "JPEG picture");
        check(frame->Initialize(options), "JPEG picture"); // standard quality 0.9
        check(frame->SetSize(width, rows), "JPEG size");
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        check(frame->SetPixelFormat(&format), "JPEG format");
        check(frame->WritePixels(rows, width * 3, static_cast<UINT>(bgr.size()), bgr.data()), "JPEG data");
        check(frame->Commit(), "JPEG picture");
        check(encoder->Commit(), "JPEG file");
        STATSTG state{};
        check(stream->Stat(&state, STATFLAG_NONAME), "JPEG length");
        const size_t length = static_cast<size_t>(state.cbSize.QuadPart);
        if (!length || length > previewDevices - sizeof(PreviewHeader)) return;
        HGLOBAL memory = nullptr;
        check(GetHGlobalFromStream(stream, &memory), "JPEG data");
        const void* data = GlobalLock(memory);
        if (!data) return;
        InterlockedIncrement(&header->sequence);
        std::memcpy(header + 1, data, length);
        header->length = static_cast<uint32_t>(length);
        InterlockedIncrement(&header->sequence);
        GlobalUnlock(memory);
    }
};
