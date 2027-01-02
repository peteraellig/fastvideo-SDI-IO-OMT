// An SDI input as the source of an output: SDI -> SDI on the same computer, without OMT or NDI. Included from playout.h after Source.
#pragma once

class SdiSource : public Source, public IDeckLinkInputCallback_v14_2_1 {
    std::vector<CComPtr<IDeckLink>> all;
    std::unique_ptr<PortLease> lease;
    CComPtr<IDeckLinkInput_v14_2_1> input;
    int embedded = 2;
    std::mutex modeMutex;
    ModeInfo mode;
    std::vector<float> planar;
    AudioDesk& desk;

    ModeInfo currentMode() { std::lock_guard lock(modeMutex); return mode; }
    void failed(const char* what) { std::lock_guard lock(mutex); if (error.empty()) error = what; }

public:
    // `key`: the port as --list names it. `channels`: how many audio channels the output needs.
    SdiSource(const std::string& key, int channels, Preview& meters, AudioDesk& copies) : Source(channels, meters), all(devices()), desk(copies) {
        IDeckLink* device = nullptr;
        for (size_t i = 0; i < all.size(); ++i) if (deviceKey(all[i], static_cast<int>(i)) == key) device = all[i];
        if (!device) throw std::runtime_error("The SDI input chosen as the source was not found");
        if (!capable(device, bmdDeviceSupportsCapture)) throw std::runtime_error("The port chosen as the source is not an input; check Desktop Video Setup");
        try { lease = std::make_unique<PortLease>(key); }
        catch (const std::exception&) { throw std::runtime_error("The SDI input chosen as the source is already in use (stop it there first)"); }
        CComPtr<IDeckLinkStatus> status;
        device->QueryInterface(__uuidof(IDeckLinkStatus), reinterpret_cast<void**>(&status));
        __int64 busy = 0;
        if (status && status->GetInt(bmdDeckLinkStatusBusy, &busy) == S_OK && busy) throw std::runtime_error("The SDI input chosen as the source is used by another program");
        check(device->QueryInterface(__uuidof(IDeckLinkInput_v14_2_1), reinterpret_cast<void**>(&input)), "Capture interface");
        const int available = requireAudioChannels(device, 2);
        embedded = available >= 16 ? 16 : available >= 8 ? 8 : 2;
        mode = startingMode(input);
        try {
            check(input->EnableVideoInput(mode.id, bmdFormat8BitYUV, bmdVideoInputEnableFormatDetection), "Enable capture (port may be occupied)");
            check(input->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, static_cast<unsigned int>(embedded)), "Enable SDI audio input");
            check(input->SetCallback(this), "Set callback");
            check(input->StartStreams(), "Start streams");
        } catch (...) { close(); throw; }
    }
    ~SdiSource() override { close(); }
    void close() {
        if (!input) return;
        input->StopStreams();
        input->SetCallback(nullptr);
        input->DisableAudioInput();
        input->DisableVideoInput();
    }
    bool local() const override { return true; }

    // This object lives longer than the streams that use it; nobody else owns it.
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** result) override { if (result) *result = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE VideoInputFormatChanged(_BMDVideoInputFormatChangedEvents, IDeckLinkDisplayMode* newMode, _BMDDetectedVideoInputFormatFlags) override {
        try {
            if (!newMode) return S_OK;
            const ModeInfo next = describe(newMode);
            if (next.id == currentMode().id) return S_OK;
            input->PauseStreams();
            check(input->EnableVideoInput(next.id, bmdFormat8BitYUV, bmdVideoInputEnableFormatDetection), "Switch capture mode");
            input->FlushStreams();
            { std::lock_guard lock(modeMutex); mode = next; }
            check(input->StartStreams(), "Restart streams");
        } catch (const std::exception& e) { failed(e.what()); }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE VideoInputFrameArrived(IDeckLinkVideoInputFrame_v14_2_1* picture, IDeckLinkAudioInputPacket* sound) override {
        const int64_t now = ticksNow();
        try {
            const ModeInfo is = currentMode();
            if (picture && !(picture->GetFlags() & bmdFrameHasNoInputSource)) {
                void* bytes = nullptr;
                __int64 time = 0, duration = 0;
                if (SUCCEEDED(picture->GetBytes(&bytes)) && bytes && SUCCEEDED(picture->GetStreamTime(&time, &duration, 10000000)) &&
                    picture->GetWidth() == is.width && picture->GetHeight() == is.height) {
                    // Sound first: when the picture is there, its sound is as well.
                    if (sound) heard(sound);
                    sound = nullptr;
                    const int stride = static_cast<int>(picture->GetRowBytes());
                    video({is.width, is.height, is.rateN, is.rateD, is.interlaced, true, time, static_cast<const uint8_t*>(bytes), stride, static_cast<int64_t>(stride) * is.height}, now);
                }
            }
            if (sound) heard(sound);
        } catch (const std::exception& e) { failed(e.what()); }
        return S_OK;
    }

private:
    void heard(IDeckLinkAudioInputPacket* packet) {
        void* bytes = nullptr;
        __int64 time = 0;
        const auto count = static_cast<int>(packet->GetSampleFrameCount());
        if (count <= 0 || count > 24000 || FAILED(packet->GetBytes(&bytes)) || !bytes || FAILED(packet->GetPacketTime(&time, 10000000))) return;
        const auto* in = static_cast<const int32_t*>(bytes);
        planar.resize(static_cast<size_t>(count) * embedded);
        for (int c = 0; c < embedded; ++c)
            for (int i = 0; i < count; ++i) planar[static_cast<size_t>(c) * count + i] = static_cast<float>(in[static_cast<size_t>(i) * embedded + c] / 2147483648.0);
        desk.hear(embedded, count, ticksNow(), [&](int c, int i) { return planar[static_cast<size_t>(c) * count + i]; });
        audio(time, count, embedded, planar.data(), count, 1.0f);
    }
};
