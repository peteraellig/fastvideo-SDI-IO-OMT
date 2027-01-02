// SDI capture with automatic format detection -> OMT sender, plus a small OMT probe for testing.
// Included from main.cpp inside its anonymous namespace (uses check, utf8, json, devices, deviceAt);
// the standard/OMT headers are therefore included at the top of main.cpp.
#pragma once

std::atomic<bool> running{true};

BOOL WINAPI consoleHandler(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) { running = false; return TRUE; }
    return FALSE;
}

// What else the GUI says while an engine runs: a new audio matrix.
std::function<void(const std::string&)> onCommand;

// The GUI sends "stop" on stdin; a console run stops with Ctrl+C.
bool stopRequested() {
    HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);
    if (GetFileType(handle) != FILE_TYPE_PIPE) return false;
    DWORD available = 0;
    if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) return true;
    if (!available) return false;
    char buffer[4096];
    DWORD read = 0;
    if (!ReadFile(handle, buffer, (available < sizeof(buffer) ? available : static_cast<DWORD>(sizeof(buffer))), &read, nullptr)) return true;
    static std::string pending;
    pending.append(buffer, read);
    for (size_t end; (end = pending.find('\n')) != std::string::npos;) {
        auto command = pending.substr(0, end);
        pending.erase(0, end + 1);
        if (command.starts_with("\xef\xbb\xbf")) command.erase(0, 3);
        if (!command.empty() && command.back() == '\r') command.pop_back();
        if (command == "stop") return true;
        if (onCommand) onCommand(command);
    }
    return false;
}

// "audio TEXT" on stdin changes the matrix of the running engine.
struct DeskCommands {
    explicit DeskCommands(AudioDesk& desk) { onCommand = [&desk](const std::string& line) { if (line.starts_with("audio ")) desk.change(line.substr(6)); }; }
    ~DeskCommands() { onCommand = nullptr; }
};

// What the SDK says about one display mode. Interlaced pictures are woven full-height frames at the FRAME rate
// (1080i50 -> 25), exactly what OMT and NDI expect.
struct ModeInfo {
    BMDDisplayMode id = bmdModeUnknown;
    int width = 0, height = 0;
    int rateN = 0, rateD = 1;
    bool interlaced = false;
    std::string name;
};

ModeInfo describe(IDeckLinkDisplayMode* mode) {
    ModeInfo info;
    info.id = mode->GetDisplayMode();
    info.width = mode->GetWidth();
    info.height = mode->GetHeight();
    __int64 duration = 0, scale = 0;
    check(mode->GetFrameRate(&duration, &scale), "Read frame rate");
    info.rateN = static_cast<int>(scale);
    info.rateD = static_cast<int>(duration);
    auto fields = mode->GetFieldDominance();
    info.interlaced = fields == bmdUpperFieldFirst || fields == bmdLowerFieldFirst;
    CComBSTR name;
    if (mode->GetName(&name) == S_OK) info.name = utf8(name);
    return info;
}

// Several SDI channels one to one: "8 channels", "16 channels", or "Group 1" to "Group 4" with four channels each (1-4, 5-8, 9-12,
// 13-16, the groups of SDI). `first` is counted from 0; count 0 = another choice.
struct ChannelBlock { int first = 0, count = 0; };
ChannelBlock channelBlock(const std::string& text) {
    if (text == "8 channels") return {0, 8};
    if (text == "16 channels") return {0, 16};
    if (text.size() == 7 && text.starts_with("Group ") && text[6] >= '1' && text[6] <= '4') return {(text[6] - '1') * 4, 4};
    return {};
}

// "Mono 1" to "Mono 16" -> 0 to 15, otherwise -1.
int monoChannel(const std::string& text) {
    for (int channel = 0; channel < 16; ++channel)
        if (text == "Mono " + std::to_string(channel + 1)) return channel;
    return -1;
}

// Which of the embedded SDI channels go to the network, or none: a pair (left, right), or `multi` channels one to one from `left` on.
struct AudioRoute {
    int left = 0, right = 1;
    bool enabled = true;
    int multi = 0;
    int embedded() const { return std::max(right, left + multi - 1) >= 8 ? 16 : 8; } // the card must have at least these
    int channels() const { return multi ? multi : 2; }  // channels sent
    int source(int channel) const { return multi ? left + channel : channel ? right : left; }
};

// A card with fewer embedded channels must say so instead of failing with an SDK code. Returns how many it has (or `channels` if it does not say).
int requireAudioChannels(IDeckLink* device, int channels) {
    CComPtr<IDeckLinkProfileAttributes> attributes;
    __int64 maximum = 0;
    if (device->QueryInterface(__uuidof(IDeckLinkProfileAttributes), reinterpret_cast<void**>(&attributes)) != S_OK ||
        attributes->GetInt(BMDDeckLinkMaximumAudioChannels, &maximum) != S_OK) return channels;
    if (maximum < channels) throw std::runtime_error("This SDI port has only " + std::to_string(maximum) + " audio channels; choose fewer");
    return static_cast<int>(maximum);
}

AudioRoute parseAudioRoute(const std::string& text) {
    if (text == "Off") return {0, 0, false};
    if (const auto block = channelBlock(text); block.count) return {block.first, block.first + 1, true, block.count};
    if (text == "Stereo 1&2") return {0, 1, true};
    if (text == "Stereo 3&4") return {2, 3, true};
    if (text == "Stereo 5&6") return {4, 5, true};
    if (text == "Stereo 7&8") return {6, 7, true};
    if (const int mono = monoChannel(text); mono >= 0) return {mono, mono, true};
    throw std::runtime_error("Audio must be Off, Stereo 1&2, 3&4, 5&6, 7&8, Mono 1..16, Group 1..4, 8 channels or 16 channels");
}

class Capture : public IDeckLinkInputCallback_v14_2_1 {
    std::atomic<ULONG> refs{1};
    LowLatencyQueue<Packet> queue{std::chrono::milliseconds(100)};
    VideoTiming videoTiming;
    Sink& sink;
    Preview& preview;
    AudioDesk& desk;
    IDeckLinkInput_v14_2_1* input;
    const AudioRoute route;
    const int embedded; // channels taken from the card: all it has, so that the meters show also those that are not sent
    std::mutex modeMutex;
    ModeInfo mode;
    // Timestamps stay monotonic over a format restart (the card's stream time starts again at 0).
    int64_t timeOffset = 0, lastTimestamp = -1;
    bool rebase = false;
    std::mutex failureMutex;
    std::string failure;
    std::thread worker;
    std::atomic<int64_t> previousVideo{-1};

public:
    std::atomic<uint64_t> captured{0}, sent{0}, captureGaps{0}, noSignal{0}, noDelivery{0}, errors{0}, sendErrors{0}, formatChanges{0};
    std::atomic<bool> signalPresent{false}, failed{false};
    std::atomic<int64_t> lastVideoArrival{0}, lastSendFinished{0};
    std::atomic<int> lastEncodeMs{0};

    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    Capture(Sink& value, Preview& pictures, AudioDesk& copies, IDeckLinkInput_v14_2_1* source, const ModeInfo& initial, AudioRoute audioRoute, int cardChannels)
        : sink(value), preview(pictures), desk(copies), input(source), route(audioRoute), embedded(cardChannels), mode(initial) {
        // Started last, after every member exists.
        worker = std::thread([this] {
            try {
                ComScope scope;
                while (auto next = queue.wait()) {
                    Packet packet = std::move(*next);
                    packet.frame.Data = packet.frame.Type == OMTFrameType_Video ? static_cast<void*>(packet.video.data())
                                                                                : static_cast<void*>(packet.audio.data());
                    const auto begin = std::chrono::steady_clock::now();
                    const auto delivered = sink.send(packet);
                    const auto end = std::chrono::steady_clock::now();
                    const double elapsed = std::chrono::duration<double, std::milli>(end - begin).count();
                    if (packet.frame.Type == OMTFrameType_Video && delivered > 0)
                        videoTiming.add(elapsed, 1000.0 * packet.frame.FrameRateD / packet.frame.FrameRateN);
                    lastEncodeMs.store(static_cast<int>(elapsed), std::memory_order_relaxed);
                    lastSendFinished.store(nowMs(), std::memory_order_relaxed);
                    if (delivered > 0) { if (packet.frame.Type == OMTFrameType_Video) ++sent; }
                    else if (delivered == 0) ++noDelivery; // Nobody listening is not an error.
                    else { ++sendErrors; throw std::runtime_error("Send failed; transmission stopped"); }
                    if (packet.frame.Type == OMTFrameType_Video)
                        preview.offer(packet.video.data(), packet.frame.Stride, packet.frame.Width, packet.frame.Height);
                }
            } catch (const std::exception& e) { fail(e.what()); }
            catch (...) { fail("Unexpected encoder failure; transmission stopped"); }
        });
    }
    ~Capture() { finish(); }

    void fail(const std::string& message) {
        { std::lock_guard lock(failureMutex); failure = message; }
        failed = true;
        queue.close();
        running = false;
    }
    std::string failureMessage() { std::lock_guard lock(failureMutex); return failure; }
    void finish() { queue.close(); if (worker.joinable()) worker.join(); }
    auto queueStats() { return queue.stats(); }
    auto videoTimingStats() { return videoTiming.snapshot(); }
    ModeInfo currentMode() { std::lock_guard lock(modeMutex); return mode; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(IDeckLinkInputCallback_v14_2_1)) {
            *result = static_cast<IDeckLinkInputCallback_v14_2_1*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto value = --refs;
        if (!value) delete this;
        return value;
    }

    // The card detected another incoming format: restart the stream in it. OMT frames carry their own format.
    HRESULT STDMETHODCALLTYPE VideoInputFormatChanged(_BMDVideoInputFormatChangedEvents, IDeckLinkDisplayMode* newMode,
                                                      _BMDDetectedVideoInputFormatFlags) override {
        try {
            if (!newMode || failed) return S_OK;
            ModeInfo next = describe(newMode);
            if (next.id == currentMode().id) return S_OK;
            input->PauseStreams();
            check(input->EnableVideoInput(next.id, bmdFormat8BitYUV, bmdVideoInputEnableFormatDetection), "Switch capture mode");
            input->FlushStreams();
            queue.clearVideo();
            previousVideo = -1;
            { std::lock_guard lock(modeMutex); mode = next; rebase = true; }
            ++formatChanges;
            check(input->StartStreams(), "Restart streams");
        } catch (const std::exception& e) { fail(e.what()); }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE VideoInputFrameArrived(IDeckLinkVideoInputFrame_v14_2_1* video, IDeckLinkAudioInputPacket* audio) override {
        try {
            if (failed) return S_OK;
            const ModeInfo now = currentMode();
            const bool validSignal = video && !(video->GetFlags() & bmdFrameHasNoInputSource);
            if (video) signalPresent.store(validSignal, std::memory_order_relaxed);
            if (validSignal) {
                try { arrivedVideo(video, now); } catch (const std::bad_alloc&) { throw; } catch (...) { ++errors; }
            } else if (video) {
                ++noSignal;
                previousVideo = -1;
                queue.clearVideo();
            }
            if (audio) arrivedAudio(audio);
        } catch (const std::bad_alloc&) { ++errors; fail("Capture ran out of memory; transmission stopped"); }
        catch (...) { ++errors; }
        return S_OK;
    }

private:
    int64_t stamp(int64_t timestamp, int64_t duration) {
        std::lock_guard lock(modeMutex);
        if (rebase) { if (lastTimestamp >= 0) timeOffset = lastTimestamp + duration - timestamp; rebase = false; }
        lastTimestamp = timestamp + timeOffset;
        return lastTimestamp;
    }

    void arrivedVideo(IDeckLinkVideoInputFrame_v14_2_1* video, const ModeInfo& now) {
        void* bytes = nullptr;
        __int64 timestamp = 0, duration = 0;
        if (FAILED(video->GetBytes(&bytes)) || !bytes || FAILED(video->GetStreamTime(&timestamp, &duration, 10000000)) || duration <= 0) {
            ++errors;
            return;
        }
        Packet p;
        p.frame.Type = OMTFrameType_Video;
        p.frame.Codec = OMTCodec_UYVY;
        p.frame.Width = video->GetWidth();
        p.frame.Height = video->GetHeight();
        p.frame.Stride = video->GetRowBytes();
        if (p.frame.Width <= 0 || p.frame.Width > 4096 || p.frame.Height <= 0 || p.frame.Height > 2160 ||
            p.frame.Stride < p.frame.Width * 2 || p.frame.Stride > std::numeric_limits<int>::max() / p.frame.Height)
            throw std::runtime_error("Invalid captured video buffer");
        p.frame.Flags = now.interlaced ? OMTVideoFlags_Interlaced : OMTVideoFlags_None;
        p.frame.FrameRateN = now.rateN;
        p.frame.FrameRateD = now.rateD;
        // SD (PAL/NTSC) is 4:3 with BT.601 colours; HD and larger is 16:9 with BT.709. Anamorphic 16:9 SD is not signalled on SDI here.
        const bool sd = p.frame.Height < 720;
        p.frame.AspectRatio = sd ? 4.0f / 3 : 16.0f / 9;
        p.frame.ColorSpace = sd ? OMTColorSpace_BT601 : OMTColorSpace_BT709;
        p.frame.DataLength = p.frame.Stride * p.frame.Height;
        const auto raw = timestamp;
        p.frame.Timestamp = stamp(timestamp, duration);
        auto previous = previousVideo.exchange(raw, std::memory_order_relaxed);
        if (previous >= 0 && raw > previous + duration + duration / 2)
            captureGaps += static_cast<uint64_t>((raw - previous + duration / 2) / duration - 1);
        auto first = static_cast<unsigned char*>(bytes);
        p.video.assign(first, first + p.frame.DataLength);
        ++captured;
        lastVideoArrival.store(nowMs(), std::memory_order_relaxed);
        const auto stampValue = p.frame.Timestamp;
        queue.push(std::move(p), true, stampValue);
    }

    // All embedded channels in (interleaved PCM32), the routed channels out (float planar).
    void arrivedAudio(IDeckLinkAudioInputPacket* audio) {
        void* bytes = nullptr;
        __int64 timestamp = 0;
        auto count = audio->GetSampleFrameCount();
        if (count <= 0 || count > 48000 || FAILED(audio->GetBytes(&bytes)) || !bytes || FAILED(audio->GetPacketTime(&timestamp, 10000000))) {
            if (count > 0) ++errors;
            return;
        }
        const auto* arrived = static_cast<const int32_t*>(bytes);
        preview.sound(embedded, static_cast<int>(count), [&](int c, int i) { return arrived[static_cast<size_t>(i) * embedded + c] / 2147483648.0f; });
        desk.hear(embedded, static_cast<int>(count), ticksNow(), [&](int c, int i) { return static_cast<float>(arrived[static_cast<size_t>(i) * embedded + c] / 2147483648.0); });
        if (!route.enabled) return;
        // A large driver packet is trimmed from the front: keep the freshest 120 ms with their original time.
        int skipped = count > 5760 ? static_cast<int>(count) - 5760 : 0;
        if (skipped) {
            queue.discardAudioSamples(skipped);
            timestamp += static_cast<int64_t>(skipped) * 10000000 / 48000;
            count -= skipped;
        }
        Packet p;
        p.frame.Type = OMTFrameType_Audio;
        p.frame.Codec = OMTCodec_FPA1;
        p.frame.Timestamp = stamp(timestamp, 0);
        p.frame.SampleRate = 48000;
        const int channels = route.channels();
        p.frame.Channels = channels;
        p.frame.SamplesPerChannel = count;
        p.frame.DataLength = count * channels * 4;
        const auto* samples = arrived + static_cast<size_t>(skipped) * embedded;
        p.audio.resize(static_cast<size_t>(count) * channels);
        for (int c = 0; c < channels; ++c) {
            const int from = route.source(c);
            float* plane = &p.audio[static_cast<size_t>(count) * c];
            for (int i = 0; i < count; ++i) plane[i] = static_cast<float>(samples[static_cast<size_t>(i) * embedded + from] / 2147483648.0);
        }
        const auto stampValue = p.frame.Timestamp;
        const int sampleCount = count;
        queue.push(std::move(p), false, stampValue, sampleCount);
    }
};

// Starting mode only: format detection switches to whatever actually arrives.
ModeInfo startingMode(IDeckLinkInput_v14_2_1* input) {
    CComPtr<IDeckLinkDisplayModeIterator> iterator;
    check(input->GetDisplayModeIterator(&iterator), "Input mode iterator");
    ModeInfo first;
    bool haveFirst = false;
    for (;;) {
        CComPtr<IDeckLinkDisplayMode> display;
        if (iterator->Next(&display) != S_OK) break;
        BMDDisplayMode actual = display->GetDisplayMode();
        long ok = 0;
        if (input->DoesSupportVideoMode(bmdVideoConnectionUnspecified, actual, bmdFormat8BitYUV, bmdNoVideoInputConversion,
                                        bmdSupportedVideoModeDefault, &actual, &ok) != S_OK || !ok) continue;
        ModeInfo info = describe(display);
        if (info.id == bmdModeHD1080p50) return info;
        if (!haveFirst) { first = info; haveFirst = true; }
    }
    if (!haveFirst) throw std::runtime_error("This input reports no supported 8-bit YUV mode");
    return first;
}

// The name part of an OMT address "HOST (name)".
std::string omtNamePart(const std::string& address) {
    const auto open = address.find(" (");
    const auto close = address.rfind(')');
    return open != std::string::npos && close != std::string::npos && close > open ? address.substr(open + 2, close - open - 2) : address;
}

std::string lower(std::string text) {
    // Discovery announces names with umlauts in lower case, so letters outside ASCII must be lowered as well.
    std::wstring wide(text.size(), L'\0');
    wide.resize(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), static_cast<int>(wide.size())));
    CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
    return utf8(CComBSTR(static_cast<int>(wide.size()), wide.data()));
}

// Names of the OMT senders currently announced on the network (the first call needs a moment to hear them).
std::vector<std::string> announcedOmtNames(int waitMs) {
    int count = 0;
    omt_discovery_getaddresses(&count); // starts the discovery
    std::this_thread::sleep_for(std::chrono::milliseconds(waitMs));
    count = 0;
    char** addresses = omt_discovery_getaddresses(&count);
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i) names.push_back(lower(omtNamePart(addresses[i])));
    return names;
}

// Never opens an OMT stream whose name is already in use. policy: abort | increment | retry | retry10.
// Returns the name to use, or an empty string when the user stopped while waiting.
std::string freeOmtName(const std::string& wanted, const std::string& policy) {
    if (policy != "abort" && policy != "increment" && policy != "retry" && policy != "retry10")
        throw std::runtime_error("Duplicate-name handling must be abort, increment, retry or retry10");
    const auto started = std::chrono::steady_clock::now();
    auto lastNotice = started - std::chrono::seconds(60);
    bool first = true;
    for (;;) {
        const auto names = announcedOmtNames(first ? 2500 : 2000);
        first = false;
        auto used = [&](const std::string& candidate) { return std::find(names.begin(), names.end(), lower(candidate)) != names.end(); };
        if (!used(wanted)) return wanted;
        if (policy == "abort")
            throw std::runtime_error("An OMT stream named \"" + wanted + "\" already exists on the network. Choose another name.");
        if (policy == "increment") {
            for (int n = 2; n < 1000; ++n) {
                const std::string candidate = wanted + " " + std::to_string(n);
                if (!used(candidate)) { std::cout << "Notice: the name \"" << wanted << "\" is in use, sending as \"" << candidate << "\"\n"; return candidate; }
            }
            throw std::runtime_error("No free numbered name found for \"" + wanted + "\"");
        }
        const auto now = std::chrono::steady_clock::now();
        if (policy == "retry10" && now - started > std::chrono::minutes(10))
            throw std::runtime_error("The OMT name \"" + wanted + "\" stayed in use for 10 minutes; stopped.");
        if (now - lastNotice >= std::chrono::seconds(10)) {
            std::cout << "Notice: waiting, the OMT name \"" << wanted << "\" is in use\n";
            lastNotice = now;
        }
        for (int tick = 0; tick < 20; ++tick) { // about 2 s, staying responsive to Stop
            if (stopRequested() || !running) return {};
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

void runCapture(int index, const std::string& name, int seconds, const std::string& qualityName, const std::string& outputs,
                const std::string& audioText, const std::string& duplicate, const std::string& expectedKey, const std::string& ndiLevel, const std::string& matrix) {
    const AudioRoute audioRoute = parseAudioRoute(audioText);
    const float ndiGain = ndi::parseAudioLevel(ndiLevel);
    auto quality = parseQuality(qualityName);
    auto all = devices();
    IDeckLink* device = deviceAt(all, index);
    const auto key = deviceKey(device, index);
    if (!expectedKey.empty() && key != expectedKey) throw std::runtime_error("SDI device order changed; refresh ports before starting");
    PortLease lease(key);
    const int available = requireAudioChannels(device, audioRoute.enabled ? audioRoute.embedded() : 2);
    const int cardChannels = available >= 16 ? 16 : available >= 8 ? 8 : 2; // the card takes 2, 8 or 16

    CComPtr<IDeckLinkStatus> status;
    device->QueryInterface(__uuidof(IDeckLinkStatus), reinterpret_cast<void**>(&status));
    __int64 busy = 0;
    if (status && status->GetInt(bmdDeckLinkStatusBusy, &busy) == S_OK && busy) throw std::runtime_error("Port is busy (used by another program)");
    CComPtr<IDeckLinkInput_v14_2_1> input;
    check(device->QueryInterface(__uuidof(IDeckLinkInput_v14_2_1), reinterpret_cast<void**>(&input)), "Capture interface");
    const ModeInfo initial = startingMode(input);
    if (outputs != "omt" && outputs != "ndi" && outputs != "omt+ndi") throw std::runtime_error("Output must be omt, ndi or omt+ndi");
    std::string streamName = name;
    if (outputs != "ndi") {
        streamName = freeOmtName(name, duplicate);
        if (streamName.empty()) return; // stopped while waiting for the name
    }
    SinkGroup sinks;
    if (outputs == "omt" || outputs == "omt+ndi") sinks.add(std::make_unique<OmtSink>(streamName, quality));
    if (outputs == "ndi" || outputs == "omt+ndi") sinks.add(std::make_unique<NdiSink>(streamName, ndiGain));
    Preview preview;
    AudioDesk desk(matrix, preview); // here only for the copy to a Windows audio device
    DeskCommands commands(desk);
    CComPtr<Capture> callback;
    callback.Attach(new Capture(sinks, preview, desk, input, initial, audioRoute, cardChannels));
    struct Stop {
        IDeckLinkInput_v14_2_1* input;
        ~Stop() { input->StopStreams(); input->SetCallback(nullptr); input->DisableAudioInput(); input->DisableVideoInput(); }
    } stop{input};
    check(input->EnableVideoInput(initial.id, bmdFormat8BitYUV, bmdVideoInputEnableFormatDetection), "Enable capture (port may be occupied)");
    check(input->EnableAudioInput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, cardChannels), "Enable SDI audio input");
    check(input->SetCallback(callback), "Set callback");
    check(input->StartStreams(), "Start streams");
    std::cout << "Sending as " << sinks.describe() << " (starting mode " << initial.name << ", follows the incoming format). Ctrl+C to stop.\n";
    const auto started = Capture::nowMs();
    for (int elapsed = 0; running && (seconds == 0 || elapsed < seconds); ++elapsed) {
        for (int tick = 0; tick < 10 && running; ++tick) {
            if (stopRequested()) { running = false; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const auto state = callback->queueStats();
        const auto now = Capture::nowMs();
        const auto arrival = callback->lastVideoArrival.load();
        const auto finished = callback->lastSendFinished.load();
        const auto timing = callback->videoTimingStats();
        const ModeInfo mode = callback->currentMode();
        // One compact sample per second.
        std::cout << "Health={\"uptimeMs\":" << now - started << ",\"mode\":" << json(mode.name)
                  << ",\"width\":" << mode.width << ",\"height\":" << mode.height << ",\"frameRateN\":" << mode.rateN
                  << ",\"frameRateD\":" << mode.rateD << ",\"interlaced\":" << (mode.interlaced ? "true" : "false")
                  << ",\"formatChanges\":" << callback->formatChanges << ",\"captured\":" << callback->captured
                  << ",\"sent\":" << callback->sent << ",\"videoLost\":" << state.videoDropped + callback->captureGaps.load()
                  << ",\"audioLostSamples\":" << state.audioSamplesDropped
                  << ",\"errors\":" << callback->errors.load() + callback->sendErrors.load()
                  << ",\"signal\":" << (callback->signalPresent ? "true" : "false")
                  << ",\"videoAgeMs\":" << (arrival ? now - arrival : -1) << ",\"sendAgeMs\":" << (finished ? now - finished : -1)
                  << ",\"encodeMs\":" << callback->lastEncodeMs << ",\"connections\":" << sinks.connections()
                  << ",\"videoAverageMs\":" << timing.average << ",\"videoP95Ms\":" << timing.p95
                  << ",\"videoMaximumMs\":" << timing.maximum << "}\n";
    }
    input->StopStreams();
    input->SetCallback(nullptr);
    callback->finish();
    if (callback->failed) throw std::runtime_error(callback->failureMessage());
}

// Receives from an OMT sender and prints the format of what arrives, once per second. barEven/barOdd are the x position of the
// first bright pixel on lines 100/101 (the --test-source bar), audioRms the level of the left channel.
void probeOmt(const std::string& address, int seconds) {
    omt_receive_t* receiver = omt_receive_create(address.c_str(), static_cast<OMTFrameType>(OMTFrameType_Video | OMTFrameType_Audio),
                                                 OMTPreferredVideoFormat_UYVY, OMTReceiveFlags_None);
    if (!receiver) throw std::runtime_error("OMT receiver creation failed");
    struct Cleanup { omt_receive_t* handle; ~Cleanup() { omt_receive_destroy(handle); } } cleanup{receiver};
    auto last = std::chrono::steady_clock::now();
    const auto begin = last;
    int video = 0, audio = 0, barEven = -1, barOdd = -1;
    double squares = 0;
    int64_t sampleCount = 0;
    ToneMeter meter;
    int64_t whiteAt = -1, toneAt = -1, quietUntil = 0; // --test-source with SDI_TEST_FLASH: when the last flash and its tone began
    bool white = false;
    OMTMediaFrame format{};
    auto bar = [](const OMTMediaFrame& f, int row) {
        if (row >= f.Height) return -1;
        const auto* line = static_cast<const unsigned char*>(f.Data) + static_cast<size_t>(row) * f.Stride;
        for (int x = 0; x < f.Width; ++x) if (line[x * 2 + 1] > 150) return x;
        return -1;
    };
    while (running && !stopRequested() && (seconds == 0 || std::chrono::steady_clock::now() - begin < std::chrono::seconds(seconds))) {
        auto* frame = omt_receive(receiver, static_cast<OMTFrameType>(OMTFrameType_Video | OMTFrameType_Audio), 100);
        if (frame && frame->Type == OMTFrameType_Video) {
            ++video;
            format = *frame;
            if (frame->Data && frame->Codec == OMTCodec_UYVY) {
                barEven = bar(*frame, 100); barOdd = bar(*frame, 101);
                const bool now = static_cast<const unsigned char*>(frame->Data)[static_cast<size_t>(frame->Height / 2) * frame->Stride + frame->Width / 2 * 2 + 1] > 125;
                if (now && !white) whiteAt = frame->Timestamp;
                white = now;
            }
        } else if (frame && frame->Type == OMTFrameType_Audio && frame->Data) {
            ++audio;
            const auto* left = static_cast<const float*>(frame->Data);
            for (int i = 0; i < frame->SamplesPerChannel; ++i) {
                const int64_t at = frame->Timestamp + i * 10000000LL / 48000;
                if (std::fabs(left[i]) < 0.005f) continue;
                if (at > quietUntil) toneAt = at;
                quietUntil = at + 3000000;
            }
            for (int i = 0; i < frame->SamplesPerChannel; ++i) squares += static_cast<double>(left[i]) * left[i];
            sampleCount += frame->SamplesPerChannel;
            meter.add(left, frame->Channels, frame->SamplesPerChannel, frame->SamplesPerChannel);
        }
        if (std::chrono::steady_clock::now() - last >= std::chrono::seconds(1)) {
            last = std::chrono::steady_clock::now();
            std::cout << "Probe={\"video\":" << video << ",\"audio\":" << audio << ",\"width\":" << format.Width << ",\"height\":" << format.Height
                      << ",\"frameRateN\":" << format.FrameRateN << ",\"frameRateD\":" << format.FrameRateD
                      << ",\"interlaced\":" << ((format.Flags & OMTVideoFlags_Interlaced) ? "true" : "false")
                      << ",\"barEven\":" << barEven << ",\"barOdd\":" << barOdd
                      << ",\"soundAfterPictureMs\":" << (whiteAt >= 0 && toneAt >= 0 ? (toneAt - whiteAt) / 10000.0 : 0)
                      << ",\"audioRms\":" << (sampleCount ? std::sqrt(squares / sampleCount) : 0.0) << meter.report() << "}\n";
            video = audio = 0;
            squares = 0;
            sampleCount = 0;
        }
    }
}

