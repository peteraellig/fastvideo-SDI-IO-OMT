// The audio matrix, and Windows audio devices (WASAPI, shared mode) as sources of an SDI output ("embed") or as the target of a copy of an
// SDI input ("disembed"). Every device runs on a clock of its own: SoundLine follows it, so nothing drifts and nothing has to jump.
// A device that fails or is pulled out only silences its own channels; it is opened again as soon as it is back.
// Included from main.cpp inside its anonymous namespace, after preview.h.
#pragma once

// Waits exactly (Sleep rounds up to one or two milliseconds). Direct playout hands a picture to the card as late as it allows, so this counts there.
void shortPause(int microseconds) {
    thread_local const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -10LL * microseconds;
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
    else std::this_thread::sleep_for(std::chrono::microseconds(microseconds)); // Windows 10 before 1803
}

int64_t ticksNow() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100; }

// Per channel, for the probes: level, and how far the samples are from a pure 1 kHz tone (the --test-source sound). A lost, doubled
// or swapped sample shows as a large toneError; an untouched tone stays near 0.
struct ToneMeter {
    struct Channel { double squares = 0, error = 0; float last = 0, beforeLast = 0; int seen = 0; };
    std::vector<Channel> channels;
    int64_t count = 0;
    void add(const float* data, int channelCount, int samples, int planeStride) {
        if (static_cast<int>(channels.size()) != channelCount) { channels.assign(channelCount, {}); count = 0; }
        static const double turn = 2.0 * std::cos(2.0 * 3.14159265358979 * 1000.0 / 48000.0);
        for (int c = 0; c < channelCount; ++c) {
            auto& state = channels[c];
            const float* plane = data + static_cast<size_t>(c) * planeStride;
            for (int i = 0; i < samples; ++i) {
                const float x = plane[i];
                state.squares += static_cast<double>(x) * x;
                if (state.seen >= 2) state.error = std::max(state.error, std::fabs(x + state.beforeLast - turn * state.last));
                else ++state.seen;
                state.beforeLast = state.last;
                state.last = x;
            }
        }
        count += samples;
    }
    // The JSON fields of the last second, then starts a new one.
    std::string report() {
        std::ostringstream levels, errors;
        for (size_t c = 0; c < channels.size(); ++c) {
            levels << (c ? "," : "") << (count ? std::sqrt(channels[c].squares / count) : 0.0);
            errors << (c ? "," : "") << channels[c].error;
            channels[c].squares = channels[c].error = 0;
        }
        const auto text = ",\"audioChannels\":" + std::to_string(channels.size()) + ",\"levels\":[" + levels.str() + "],\"toneError\":[" + errors.str() + "]";
        count = 0;
        return text;
    }
};

// Everything is said in one text without spaces, as an argument at the start and later on stdin ("audio TEXT"), fields separated by ';':
//   in=ID@DELAY     a device as a source, up to eight; they are called a, b, c ... in this order. DELAY in ms is added to the delay of the picture.
//   map=s1,a2,-     for the SDI channels 1 to 16: channel 1 of the source, channel 2 of device a, silence. Without it every channel goes on as it comes.
//   out=ID@DELAY    the device that gets the copy of the SDI input
//   outmap=1,2,-    for its channels: the SDI channel
struct AudioPlan {
    struct Device { std::string id; int delayMs = 0; bool operator==(const Device&) const = default; };
    struct From { int device = -2, channel = 0; bool operator==(const From&) const = default; }; // device -2 = silence, -1 = the source of the output
    std::vector<Device> inputs;
    bool matrix = false;
    std::array<From, 16> map{};
    Device output;
    std::array<int, 16> outMap;
    AudioPlan() { outMap.fill(-1); }

    static std::vector<std::string> split(const std::string& text, char at) {
        std::vector<std::string> parts;
        std::istringstream in(text);
        for (std::string part; std::getline(in, part, at);) parts.push_back(part);
        return parts;
    }
    static int number(const std::string& text, int least, int most) {
        size_t used = 0;
        int value = 0;
        try { value = std::stoi(text, &used); } catch (const std::exception&) { used = 0; }
        if (!used || used != text.size() || value < least || value > most) throw std::runtime_error("Audio matrix: wrong number \"" + text + "\"");
        return value;
    }
    static Device device(const std::string& text) {
        const auto at = text.rfind('@');
        if (at == std::string::npos || !at) throw std::runtime_error("Audio matrix: a device needs ID@DELAY");
        return {text.substr(0, at), number(text.substr(at + 1), -500, 500)};
    }
    static AudioPlan parse(const std::string& text) {
        AudioPlan plan;
        for (const auto& field : split(text, ';')) {
            const auto is = field.find('=');
            const auto name = field.substr(0, is), value = is == std::string::npos ? "" : field.substr(is + 1);
            if (name == "in") plan.inputs.push_back(device(value));
            else if (name == "out") plan.output = device(value);
            else if (name == "map" || name == "outmap") {
                const auto parts = split(value, ',');
                if (parts.size() > 16) throw std::runtime_error("Audio matrix: more than 16 channels");
                if (name == "map") plan.matrix = true;
                for (size_t i = 0; i < parts.size(); ++i) {
                    if (parts[i] == "-") continue;
                    if (name == "outmap") { plan.outMap[i] = number(parts[i], 1, 16) - 1; continue; }
                    const char from = parts[i].empty() ? ' ' : parts[i][0];
                    if (from != 's' && (from < 'a' || from > 'h')) throw std::runtime_error("Audio matrix: wrong source \"" + parts[i] + "\"");
                    plan.map[i] = {from == 's' ? -1 : from - 'a', number(parts[i].substr(1), 1, 16) - 1};
                }
            } else throw std::runtime_error("Audio matrix: unknown field \"" + name + "\"");
        }
        if (plan.inputs.size() > 8) throw std::runtime_error("Audio matrix: more than 8 devices");
        for (const auto& from : plan.map) if (from.device >= static_cast<int>(plan.inputs.size())) throw std::runtime_error("Audio matrix: a source without its device");
        return plan;
    }
};

// Sound between two clocks. The writer says when a sample came in, the reader when its samples will be heard; what is heard is what came in
// `delay` earlier. The difference of the clocks is made up by reading a tiny bit faster or slower (at most 0.2 %, inaudible).
// All times in 100 ns (ticksNow).
class SoundLine {
    static constexpr int64_t capacity = 1 << 16; // samples, 1.3 s
    static constexpr double tick = 10000000.0 / 48000.0;
    static constexpr int half = Interpolator::half;
    std::mutex mutex;
    std::vector<float> data;
    int channels = 0;
    int64_t written = 0, pushed = 0; // samples so far; when the last ones came
    double zero = 0;                 // when sample 0 came in, smoothed
    bool known = false;
    double position = 0, filtered = 0, shownPpm = 0;
    bool placed = false;
    int64_t longer = 0, starvedAt = 0; // added to the delay when the sound came too late for it
    int64_t largest = 0;               // biggest block of the last seconds
    int64_t largestNow = 0, largestBefore = 0, blocksSince = 0;
    int64_t bornAt = 0;                // the first seconds of an SDI input are uneven: they say nothing about the time needed later
    double spare = 1e9;                // least that was left when something was read, in samples
    int64_t spareSince = 0;
    int blocks = 0, astray = 0;        // since `zero` is known; how many in a row did not fit it

    // Nothing came for longer than a block and a hiccup last: the device is going away. Nobody waits for it and it does not need more time.
    bool stalled(int64_t now) const { return !known || now - pushed > largest * 10000000 / 48000 + 250000; }
    bool dead(int64_t now) const { return !known || now - pushed > 2000000; }
    double wanted(int64_t heard, int64_t delay) const { return (static_cast<double>(heard - delay - longer) - zero) / tick; }

public:
    std::atomic<int> ppm{0}, delayMs{0};
    std::atomic<uint64_t> starved{0}, jumps{0};

    template <class Sample> // sample(channel, index)
    void push(int count, int samples, int64_t first, int64_t now, Sample sample) {
        std::lock_guard lock(mutex);
        if (count != channels) { channels = count; data.assign(static_cast<size_t>(capacity) * count, 0.0f); known = placed = false; }
        if (!known || now - pushed > 2000000) bornAt = now;
        const double off = static_cast<double>(first) - (zero + static_cast<double>(written) * tick);
        astray = std::fabs(off) > 50000 ? astray + 1 : 0; // 5 ms: a few in a row mean that something was left out, for example at a new format
        if (!known || std::fabs(off) > 400000 || astray >= 5) { zero += off; known = true; blocks = astray = 0; }
        else zero += off * std::max(0.02, 1.0 / (++blocks + 1)); // the mean at first, then it follows the clock
        for (int c = 0; c < count; ++c) {
            float* plane = data.data() + static_cast<size_t>(c) * capacity;
            for (int i = 0; i < samples; ++i) plane[(written + i) & (capacity - 1)] = sample(c, i);
        }
        written += samples;
        pushed = now;
        if (now - blocksSince > 30000000) { largestBefore = largestNow; largestNow = 0; blocksSince = now; }
        largestNow = std::max<int64_t>(largestNow, samples);
        largest = std::max(largestNow, largestBefore);
    }
    int64_t largestBlock() { std::lock_guard lock(mutex); return largest * 10000000 / 48000; }
    void restart() { std::lock_guard lock(mutex); placed = false; longer = 0; }

    // How many samples can be read now, the first of them heard at `heard`. Negative = a dead line, nobody has to wait for it.
    int64_t ready(int64_t heard, int64_t delay, int64_t now) {
        std::lock_guard lock(mutex);
        if (stalled(now)) return -1;
        return std::max<int64_t>(0, static_cast<int64_t>(static_cast<double>(written) - (placed ? position : wanted(heard, delay))) - half - 2);
    }

    // `samples` samples of every channel in `mask` (bit 0 = first) into planar `out`, which is silent already. false = nothing came.
    bool read(std::vector<float>& out, int samples, uint32_t mask, int64_t heard, int64_t delay, int64_t now) {
        std::lock_guard lock(mutex);
        if (dead(now)) { placed = false; return false; }
        const double want = wanted(heard, delay), error = want - position;
        bool fade = false;
        if (!placed || std::fabs(error) > 1920 || std::fabs(filtered) > 480) { // 40 ms at once or 10 ms for good: better one small step than half a minute of catching up
            if (placed) ++jumps;
            position = want;
            filtered = 0;
            placed = fade = true;
        } else filtered += (error - filtered) * std::min(1.0, samples / 24000.0);
        const double ratio = 1.0 + std::clamp(filtered / 480000.0, -0.002, 0.002);
        shownPpm += ((ratio - 1.0) * 1e6 - shownPpm) * std::min(1.0, samples / 48000.0);
        ppm = static_cast<int>(std::lround(shownPpm));
        delayMs = static_cast<int>((delay + longer) / 10000);
        const auto& interpolator = Interpolator::instance();
        std::array<float, Interpolator::taps> w{};
        int64_t late = 0;
        for (int k = 0; k < samples; ++k, position += ratio) {
            const auto at = static_cast<int64_t>(std::floor(position));
            if (at + half >= written) { late = at + half + 1 - written; continue; }
            if (at - half + 1 < 0 || at - half + 1 < written - capacity) continue;
            interpolator.weights(position - static_cast<double>(at), w);
            const float gain = fade && k < 240 ? k / 240.0f : 1.0f;
            for (int c = 0; c < channels; ++c) {
                if (!(mask >> c & 1)) continue;
                const float* plane = data.data() + static_cast<size_t>(c) * capacity;
                float value = 0;
                for (int t = 0; t < Interpolator::taps; ++t) value += plane[(at - half + 1 + t) & (capacity - 1)] * w[t];
                out[static_cast<size_t>(c) * samples + k] = value * gain;
            }
        }
        if (late > 0) {
            ++starved;
            // Once is a hiccup of the PC; twice within ten seconds means that the sound needs more time here.
            if (!stalled(now) && now - bornAt > 20000000 && now - starvedAt < 100000000 && longer < 1500000) longer += std::min<int64_t>(static_cast<int64_t>(static_cast<double>(late) * tick) + 20000, 100000);
            if (!stalled(now)) starvedAt = now;
            placed = false;
            spare = 1e9; spareSince = now;
        } else if (longer > 0) { // what was added and is not needed any more goes again, 5 ms in ten seconds: too slow to be heard
            spare = std::min(spare, static_cast<double>(written) - position - half - filtered);
            if (now - spareSince > 100000000) {
                longer -= std::clamp<int64_t>(static_cast<int64_t>(spare * tick) - 30000, 0, std::min<int64_t>(longer, 50000));
                spare = 1e9; spareSince = now;
            }
        }
        return true;
    }
};

#ifdef SDI_SIMULATED // with SDI_TEST_FLASH: says when each tone of the test source is heard, in ms of ticksNow
struct BeepFinder {
    const char* name;
    int quiet = 48000;
    template <class Sample> void look(int samples, int64_t heard, Sample sample) {
        static const bool wanted = getenv("SDI_TEST_FLASH");
        if (!wanted) return;
        for (int i = 0; i < samples; ++i) {
            if (std::fabs(sample(i)) < 0.005f) { ++quiet; continue; }
            if (quiet > 14400) std::cout << std::string(name) + std::to_string(static_cast<double>(heard + i * 10000LL / 48) / 10000.0) + "\n";
            quiet = 0;
        }
    }
};
#endif

enum class DeviceState : LONG { none, opening, running, missing, denied, failed };

// Opens one audio device in shared mode at 48 kHz float; Windows converts when the device runs at something else.
struct AudioStream {
    CComPtr<IAudioClient> client;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    int channels = 0;
    UINT32 buffer = 0, period = 480;

    AudioStream() = default;
    AudioStream(const AudioStream&) = delete;
    ~AudioStream() { if (client) client->Stop(); if (event) CloseHandle(event); }

    void open(const std::string& id) {
        CComPtr<IMMDeviceEnumerator> all;
        check(all.CoCreateInstance(__uuidof(MMDeviceEnumerator)), "Audio devices");
        CComPtr<IMMDevice> device;
        std::wstring name(id.begin(), id.end()); // IDs are plain ASCII
        check(all->GetDevice(name.c_str(), &device), "Find audio device");
        DWORD state = 0;
        check(device->GetState(&state), "Find audio device");
        if (state != DEVICE_STATE_ACTIVE) throw std::runtime_error("");
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client)), "Open audio device");
        WAVEFORMATEX* mix = nullptr;
        check(client->GetMixFormat(&mix), "Audio format");
        struct Free { WAVEFORMATEX* value; ~Free() { CoTaskMemFree(value); } } release{mix};
        channels = std::min<int>(mix->nChannels, 64);
        DWORD mask = 0;
        bool isFloat = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            const auto* wide = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix);
            mask = wide->dwChannelMask;
            isFloat = wide->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
        }
        CComQIPtr<IAudioClient3> newer(client);
        UINT32 usual = 0, unit = 0, least = 0, most = 0;
        if (newer && isFloat && mix->wBitsPerSample == 32 && mix->nSamplesPerSec == 48000 && SUCCEEDED(newer->GetSharedModeEnginePeriod(mix, &usual, &unit, &least, &most)) && unit) {
            period = std::min(usual, std::max(least, (240 + unit - 1) / unit * unit)); // 5 ms when the driver can, else its usual 10
            check(newer->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, mix, nullptr), "Start audio device");
        } else {
            WAVEFORMATEXTENSIBLE own{};
            own.Format = {WAVE_FORMAT_EXTENSIBLE, static_cast<WORD>(channels), 48000, static_cast<DWORD>(48000 * channels * 4), static_cast<WORD>(channels * 4), 32, 22};
            own.Samples.wValidBitsPerSample = 32;
            own.dwChannelMask = mask;
            own.SubFormat = {WAVE_FORMAT_IEEE_FLOAT, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
            check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                     0, 0, &own.Format, nullptr), "Start audio device");
        }
        check(client->GetBufferSize(&buffer), "Audio buffer");
        check(client->SetEventHandle(event), "Audio event");
    }
};

// What both directions have in common: a thread that opens the device and opens it again when it has gone.
class AudioDevice {
    std::thread worker;
    std::string said;

protected:
    const std::string id;
    HANDLE quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> active{true};
    virtual void run() = 0; // returns or throws when the device has gone
    void begin() {
        worker = std::thread([this] {
            ComScope scope;
            DWORD task = 0;
            const HANDLE fast = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
            while (active) {
                DeviceState next = DeviceState::missing;
                std::string why;
                state = state == DeviceState::none ? DeviceState::opening : state.load();
                try { run(); }
                catch (const std::exception& e) {
                    why = e.what();
                    if (why.find("80070005") != std::string::npos) next = DeviceState::denied; // E_ACCESSDENIED: the microphone setting of Windows
                    else if (!why.empty() && why.find("Find audio device") == std::string::npos) next = DeviceState::failed;
                }
                if (!active) break;
                state = next;
                if (why != said && !why.empty() && next != DeviceState::missing) std::cout << "Audio device: " + why + "\n";
                said = why;
                WaitForSingleObject(quit, 1000);
            }
            if (fast) AvRevertMmThreadCharacteristics(fast);
        });
    }
    void end() { active = false; SetEvent(quit); if (worker.joinable()) worker.join(); CloseHandle(quit); }
    // false = the program closes the device
    bool wait(const AudioStream& stream) {
        const HANDLE both[] = {quit, stream.event};
        const DWORD result = WaitForMultipleObjects(2, both, FALSE, 2000);
        if (result == WAIT_OBJECT_0) return false;
        if (result != WAIT_OBJECT_0 + 1) throw std::runtime_error("The audio device does not deliver any more");
        return true;
    }
    static bool gone(HRESULT result) { return result == AUDCLNT_E_DEVICE_INVALIDATED || result == AUDCLNT_E_SERVICE_NOT_RUNNING || result == AUDCLNT_E_RESOURCES_INVALIDATED; }

public:
    std::atomic<DeviceState> state{DeviceState::none};
    std::atomic<int> channels{0};
    std::atomic<int> delayMs{0}; // chosen by the user
    SoundLine line;
    explicit AudioDevice(const AudioPlan::Device& device) : id(device.id), delayMs(device.delayMs) {}
    virtual ~AudioDevice() = default;
    AudioDevice(const AudioDevice&) = delete;
    const std::string& name() const { return id; }
};

class DeviceIn : public AudioDevice {
    void meter(int count, int samples, const float* data) {
        const float fall = std::pow(10.0f, -20.0f / 1.7f / 20.0f * samples / 48000.0f);
        for (int c = 0; c < std::min(count, 16); ++c) {
            float peak = 0;
            if (data) for (int i = 0; i < samples; ++i) peak = std::max(peak, std::fabs(data[static_cast<size_t>(i) * count + c]));
            levels[c] = std::max(peak, levels[c] * fall);
        }
    }
    void arrived(int count, int samples, const float* data, int64_t first) {
        meter(count, samples, data);
        line.push(std::min(count, 16), samples, first, ticksNow(), [&](int c, int i) { return data ? data[static_cast<size_t>(i) * count + c] : 0.0f; });
    }
#ifdef SDI_SIMULATED // "sim:150": a 1 kHz tone from a clock that runs 150 ppm fast, channel 1 at 0.1 and channel 2 at 0.2; "sim:150:3" goes away for 3 s after 6 s,
                     // "sim:150:-3" delivers 120 ms late for 3 s after 6 s
    void simulate() {
        const auto parts = AudioPlan::split(id, ':');
        const double length = 10000000.0 / 48000.0 / (1 + std::stod(parts[1]) / 1e6);
        const int64_t from = ticksNow();
        channels = 2;
        state = DeviceState::running;
        int64_t sample = 0;
        std::vector<float> block(960);
        while (active) {
            const int64_t until = from + static_cast<int64_t>(static_cast<double>(sample + 480) * length);
            while (active && ticksNow() < until) shortPause(300);
            const int trouble = parts.size() > 2 ? std::stoi(parts[2]) : 0;
            if (trouble < 0 && sample > 48000 * 6 && sample < 48000 * (6 - trouble)) while (active && ticksNow() < until + 1200000) shortPause(300);
            if (trouble > 0 && !left && sample > 48000 * 6) { left = true; WaitForSingleObject(quit, std::stoi(parts[2]) * 1000); return; }
            for (int i = 0; i < 480; ++i) {
                const auto s = static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * static_cast<double>(sample + i) / 48000.0));
                block[i * 2] = s * 0.1f; block[i * 2 + 1] = s * 0.2f;
            }
            arrived(2, 480, block.data(), from + static_cast<int64_t>(static_cast<double>(sample) * length));
            sample += 480;
        }
    }
    bool left = false;
#endif
    void run() override {
        for (auto& level : levels) level = 0;
#ifdef SDI_SIMULATED
        if (id.starts_with("sim:")) { simulate(); return; }
#endif
        AudioStream stream;
        stream.open(id);
        CComPtr<IAudioCaptureClient> capture;
        check(stream.client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture)), "Audio input");
        check(stream.client->Start(), "Start audio device");
        channels = std::min(stream.channels, 16);
        state = DeviceState::running;
        while (wait(stream)) {
            BYTE* data = nullptr;
            UINT32 samples = 0;
            DWORD flags = 0;
            UINT64 position = 0, time = 0;
            HRESULT result;
            while ((result = capture->GetBuffer(&data, &samples, &flags, &position, &time)) == S_OK) {
                const int64_t now = ticksNow(), latest = now - static_cast<int64_t>(samples) * 10000000 / 48000;
                int64_t first = static_cast<int64_t>(time); // same clock as ticksNow
                if (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR || first > latest || now - first > 3000000) first = latest;
                if (samples) arrived(stream.channels, static_cast<int>(samples), flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<float*>(data), first);
                capture->ReleaseBuffer(samples);
            }
            if (gone(result)) return;
        }
    }

public:
    std::atomic<float> levels[16]{};
    explicit DeviceIn(const AudioPlan::Device& device) : AudioDevice(device) { begin(); }
    ~DeviceIn() override { end(); }
};

class DeviceOut : public AudioDevice {
    std::mutex mutex;
    std::array<int, 16> map;
    std::vector<float> planar;

    // `samples` samples that will be heard from `heard` on; `ahead` = how long after now the last one is.
    void take(float* out, int count, int samples, int64_t heard, int64_t ahead) {
        std::array<int, 16> from;
        { std::lock_guard lock(mutex); from = map; }
        uint32_t mask = 0;
        for (int c = 0; c < std::min(count, 16); ++c) if (from[c] >= 0) mask |= 1u << from[c];
        planar.assign(static_cast<size_t>(samples) * 16, 0.0f);
        const int64_t least = ahead + line.largestBlock() + 50000, picture = pictureDelay; // it cannot be faster than `least`
        line.read(planar, samples, mask, heard, std::max<int64_t>(picture > 0 ? least : 0, std::max(picture, least) + delayMs * 10000LL), ticksNow());
        for (int c = 0; c < count; ++c)
            for (int i = 0; i < samples; ++i) out[static_cast<size_t>(i) * count + c] = c < 16 && from[c] >= 0 ? planar[static_cast<size_t>(from[c]) * samples + i] : 0.0f;
    }
#ifdef SDI_SIMULATED // "sim:150": plays on a clock that runs 150 ppm fast and says what it hears
    void simulate() {
        const double length = 10000000.0 / 48000.0 / (1 + std::stod(id.substr(4)) / 1e6);
        const int64_t from = ticksNow();
        channels = 4;
        state = DeviceState::running;
        ToneMeter meter;
        BeepFinder beep{"Beep="};
        std::vector<float> block(480 * 4), turned(480 * 4);
        for (int64_t sample = 0; active; sample += 480) {
            const auto start = from + static_cast<int64_t>(static_cast<double>(sample) * length);
            while (active && ticksNow() < start) shortPause(300);
            take(block.data(), 4, 480, start + 100000, 200000);
            for (int c = 0; c < 4; ++c) for (int i = 0; i < 480; ++i) turned[static_cast<size_t>(c) * 480 + i] = block[static_cast<size_t>(i) * 4 + c];
            meter.add(turned.data(), 4, 480, 480);
            beep.look(480, start + 100000, [&](int i) { return turned[i]; });
            if (sample % 48000 == 0 && sample) std::cout << "Heard={\"ppm\":" + std::to_string(line.ppm) + ",\"delayMs\":" + std::to_string(line.delayMs) + ",\"starved\":" + std::to_string(line.starved) + ",\"jumps\":" + std::to_string(line.jumps) + meter.report() + "}\n";
        }
    }
#endif
    void run() override {
#ifdef SDI_SIMULATED
        if (id.starts_with("sim:")) { simulate(); return; }
#endif
        AudioStream stream;
        stream.open(id);
        CComPtr<IAudioRenderClient> render;
        check(stream.client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render)), "Audio output");
        const UINT32 full = std::min(stream.period * 2, stream.buffer);
        BYTE* data = nullptr;
        if (render->GetBuffer(full, &data) == S_OK) render->ReleaseBuffer(full, AUDCLNT_BUFFERFLAGS_SILENT);
        // What waits in the buffer is not all: Windows and the driver hold some more (about 20 ms with USB). The clock of the device tells how much.
        CComPtr<IAudioClock> clock;
        UINT64 frequency = 0;
        if (FAILED(stream.client->GetService(__uuidof(IAudioClock), reinterpret_cast<void**>(&clock))) || FAILED(clock->GetFrequency(&frequency)) || !frequency) clock.Release();
        int64_t written = full, inside = 0;
        int asked = 0;
        check(stream.client->Start(), "Start audio device");
        channels = std::min(stream.channels, 16);
        state = DeviceState::running;
        while (wait(stream)) {
            UINT32 waiting = 0;
            HRESULT result = stream.client->GetCurrentPadding(&waiting);
            const int64_t now = ticksNow();
            UINT64 position = 0, time = 0; // the time is that of ticksNow
            if (SUCCEEDED(result) && clock && clock->GetPosition(&position, &time) == S_OK && position && asked < 1000000) {
                const double played = static_cast<double>(position) * 1e7 / static_cast<double>(frequency) + static_cast<double>(now - static_cast<int64_t>(time));
                const double more = static_cast<double>(written - waiting) * 1e7 / 48000.0 - played;
                if (more > -50000 && more < 3000000) inside += static_cast<int64_t>((std::max(0.0, more) - static_cast<double>(inside)) * std::max(0.01, 1.0 / ++asked)); // it is uneven by some ms: the mean
            }
            if (SUCCEEDED(result) && waiting < full && (result = render->GetBuffer(full - waiting, &data)) == S_OK) {
                take(reinterpret_cast<float*>(data), stream.channels, static_cast<int>(full - waiting), now + static_cast<int64_t>(waiting) * 10000000 / 48000 + inside, static_cast<int64_t>(full) * 10000000 / 48000 + inside);
                render->ReleaseBuffer(full - waiting, 0);
                written += full - waiting;
            }
            if (gone(result)) return;
        }
    }

public:
    DeviceOut(const AudioPlan::Device& device, const std::array<int, 16>& from) : AudioDevice(device), map(from) { begin(); }
    ~DeviceOut() override { end(); }
    // When an output plays this input: how long its picture takes from one SDI socket to the other. The copy takes as long, so it fits that picture.
    std::atomic<int64_t> pictureDelay{0};
    void choose(const std::array<int, 16>& from) { std::lock_guard lock(mutex); map = from; }
};

// The matrix of one running port with its devices. Changes come from the program while it runs; devices are opened and closed on a thread
// of their own, the sound never waits for that.
class AudioDesk {
    struct State {
        AudioPlan plan;
        std::vector<std::shared_ptr<DeviceIn>> inputs;
        std::shared_ptr<DeviceOut> output;
    };
    using Shared = std::shared_ptr<const State>;
    Preview& preview;
    std::mutex mutex;
    std::condition_variable wake;
    Shared current;
    std::vector<Shared> retired; // still in the hands of the sound; closed by `worker` when it has let go
    std::string wanted;
    bool changed = false, closing = false;
    std::thread worker;
    Shared before; // what the last block was mixed with

    Shared state() { std::lock_guard lock(mutex); return current; }

    Shared make(const AudioPlan& plan, const State* old) {
        auto next = std::make_shared<State>();
        next->plan = plan;
        for (const auto& device : plan.inputs) {
            std::shared_ptr<DeviceIn> known;
            if (old) for (const auto& have : old->inputs) if (have->name() == device.id) known = have;
            for (const auto& have : next->inputs) if (have->name() == device.id) known = have;
            if (!known) known = std::make_shared<DeviceIn>(device);
            else if (known->delayMs.exchange(device.delayMs) != device.delayMs) known->line.restart();
            next->inputs.push_back(known);
        }
        if (!plan.output.id.empty()) {
            if (old && old->output && old->output->name() == plan.output.id) {
                next->output = old->output;
                next->output->choose(plan.outMap);
                if (next->output->delayMs.exchange(plan.output.delayMs) != plan.output.delayMs) next->output->line.restart();
            } else next->output = std::make_shared<DeviceOut>(plan.output, plan.outMap);
        }
        return next;
    }
    void work() {
        for (;;) {
            std::string text;
            bool news = false;
            {
                std::unique_lock lock(mutex);
                wake.wait_for(lock, std::chrono::milliseconds(50), [this] { return changed || closing; });
                if (closing) return;
                if ((news = std::exchange(changed, false))) text = wanted;
            }
            if (news) {
                try {
                    auto next = make(AudioPlan::parse(text), state().get());
                    std::lock_guard lock(mutex);
                    retired.push_back(std::exchange(current, std::move(next)));
                } catch (const std::exception& e) { std::cout << std::string(e.what()) + "\n"; }
            }
            for (auto old = retired.begin(); old != retired.end();) if (old->use_count() == 1) old = retired.erase(old); else ++old;
            const auto now = state();
            for (int i = 0; i < 9; ++i) {
                const AudioDevice* device = i == 8 ? static_cast<AudioDevice*>(now->output.get()) : i < static_cast<int>(now->inputs.size()) ? now->inputs[i].get() : nullptr;
                float levels[16]{};
                if (device && i < 8) for (int c = 0; c < 16; ++c) levels[c] = now->inputs[i]->levels[c];
                preview.device(i, device ? static_cast<LONG>(device->state.load()) : 0, device ? device->channels.load() : 0, device ? device->line.ppm.load() : 0, device ? device->line.delayMs.load() : 0, levels);
            }
        }
    }

    // One block for every device that is read; a device is read once, however often its channels are used.
    using Blocks = std::map<DeviceIn*, std::vector<float>>;
    static uint32_t used(const State& state, size_t device) {
        uint32_t mask = 0;
        if (state.plan.matrix) for (const auto& from : state.plan.map) if (from.device == static_cast<int>(device)) mask |= 1u << from.channel;
        return mask;
    }
    static float sample(const State& state, const Blocks& blocks, int channel, const std::vector<int32_t>& sound, int channels, int samples, int i) {
        const auto& from = state.plan.map[channel];
        if (from.device == -1) return from.channel < channels ? static_cast<float>(sound[static_cast<size_t>(i) * channels + from.channel] / 2147483648.0) : 0.0f;
        if (from.device < 0) return 0.0f;
        const auto block = blocks.find(state.inputs[from.device].get());
        return block == blocks.end() ? 0.0f : block->second[static_cast<size_t>(from.channel) * samples + i];
    }

public:
    AudioDesk(const std::string& text, Preview& pictures) : preview(pictures) {
        current = make(AudioPlan::parse(text), nullptr);
        worker = std::thread([this] { work(); });
    }
    ~AudioDesk() {
        { std::lock_guard lock(mutex); closing = true; }
        wake.notify_all();
        worker.join();
    }
    void change(const std::string& text) {
        { std::lock_guard lock(mutex); wanted = text; changed = true; }
        wake.notify_all();
    }

    // The SDI input itself, for the device that gets a copy. `now` = when it came in.
    template <class Sample>
    void hear(int channels, int samples, int64_t now, Sample sample) {
        const auto at = state();
        if (at->output && samples > 0) at->output->line.push(std::min(channels, 16), samples, now - static_cast<int64_t>(samples) * 10000000 / 48000, now, sample);
    }

    // How many samples the devices in use have for the output, the first heard at `heard`; they came in `delay` before.
    int64_t ready(int64_t heard, int64_t delay, int64_t now) {
        int64_t least = INT64_MAX;
        const auto at = state();
        for (size_t d = 0; d < at->inputs.size(); ++d) {
            if (!used(*at, d)) continue;
            auto& device = *at->inputs[d];
            if (const int64_t count = device.line.ready(heard, std::max<int64_t>(0, delay + device.delayMs * 10000LL), now); count >= 0) least = std::min(least, count);
        }
        return least;
    }

    // Interleaved sound for the card, the channels of the source one to one; becomes what the matrix says. heard = 0: the card does not run yet.
    void mix(std::vector<int32_t>& sound, int channels, int samples, int64_t heard, int64_t delay) {
        const auto at = state();
        if (at->output) at->output->pictureDelay = delay;
        const auto last = std::exchange(before, at);
        const bool fade = last && last != at && !(last->plan.matrix == at->plan.matrix && last->plan.map == at->plan.map && last->inputs == at->inputs);
        if (!at->plan.matrix && !(fade && last->plan.matrix)) return;
        Blocks blocks;
        const int64_t now = ticksNow();
        auto fetch = [&](const State& state) {
            for (size_t d = 0; d < state.inputs.size(); ++d) {
                auto& device = *state.inputs[d];
                uint32_t mask = 0; // all channels used by either state
                for (const State* each : {at.get(), last.get()})
                    if (each) for (size_t other = 0; other < each->inputs.size(); ++other) if (each->inputs[other] == state.inputs[d]) mask |= used(*each, other);
                if (!mask || !heard || blocks.contains(&device)) continue;
                auto& block = blocks[&device];
                block.assign(static_cast<size_t>(samples) * 16, 0.0f);
                device.line.read(block, samples, mask, heard, std::max<int64_t>(0, delay + device.delayMs * 10000LL), now);
            }
        };
        fetch(*at);
        if (fade) fetch(*last);
        std::vector<int32_t> out(sound.size(), 0);
        for (int c = 0; c < channels && c < 16; ++c) {
            const auto& from = at->plan.map[c];
            const bool whole = !at->plan.matrix; // one to one
            if (!fade && from.device == -1) { // untouched, to the last bit
                if (from.channel < channels) for (int i = 0; i < samples; ++i) out[static_cast<size_t>(i) * channels + c] = sound[static_cast<size_t>(i) * channels + from.channel];
                continue;
            }
            for (int i = 0; i < samples; ++i) {
                const auto straight = [&] { return static_cast<float>(sound[static_cast<size_t>(i) * channels + c] / 2147483648.0); };
                float value = whole ? straight() : sample(*at, blocks, c, sound, channels, samples, i);
                if (fade && i < 240) { // 5 ms from the old matrix to the new one, so that nothing clicks
                    const float old = last->plan.matrix ? sample(*last, blocks, c, sound, channels, samples, i) : straight();
                    value = old + (value - old) * static_cast<float>(i) / 240.0f;
                }
                out[static_cast<size_t>(i) * channels + c] = pcm32(value);
            }
        }
        sound = std::move(out);
    }

    // For the report of an output, when devices are in use: how far their clocks are from the card and how late their sound is.
    std::string health() {
        const auto at = state();
        if (at->inputs.empty()) return {};
        std::ostringstream text;
        text << ",\"audioDevices\":[";
        for (size_t d = 0; d < at->inputs.size(); ++d) {
            const auto& device = *at->inputs[d];
            text << (d ? "," : "") << "{\"state\":" << static_cast<LONG>(device.state.load()) << ",\"ppm\":" << device.line.ppm << ",\"delayMs\":" << device.line.delayMs
                 << ",\"starved\":" << device.line.starved << ",\"jumps\":" << device.line.jumps << '}';
        }
        return text.str() + "]";
    }
};

// The devices of Windows that can be used, as JSON. Those of the SDI card itself are left out: they are the ports of this program.
void listAudioDevices() {
    CComPtr<IMMDeviceEnumerator> all;
    check(all.CoCreateInstance(__uuidof(MMDeviceEnumerator)), "Audio devices");
    std::cout << '[';
    bool first = true;
    for (const bool input : {true, false}) {
        CComPtr<IMMDeviceCollection> list;
        check(all->EnumAudioEndpoints(input ? eCapture : eRender, DEVICE_STATE_ACTIVE, &list), "Audio devices");
        UINT count = 0;
        list->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            CComPtr<IMMDevice> device;
            CComPtr<IPropertyStore> properties;
            LPWSTR id = nullptr;
            if (FAILED(list->Item(i, &device)) || FAILED(device->GetId(&id)) || FAILED(device->OpenPropertyStore(STGM_READ, &properties))) continue;
            const auto key = utf8(CComBSTR(id));
            CoTaskMemFree(id);
            PROPVARIANT value;
            PropVariantInit(&value);
            properties->GetValue(PKEY_Device_FriendlyName, &value);
            const auto name = value.vt == VT_LPWSTR ? utf8(CComBSTR(value.pwszVal)) : key;
            PropVariantClear(&value);
            if (name.find("Blackmagic") != std::string::npos || name.find("DeckLink") != std::string::npos) continue;
            int channels = 2;
            properties->GetValue(PKEY_AudioEngine_DeviceFormat, &value); // does not open the device
            if (value.vt == VT_BLOB && value.blob.cbSize >= sizeof(WAVEFORMATEX)) channels = std::clamp<int>(reinterpret_cast<WAVEFORMATEX*>(value.blob.pBlobData)->nChannels, 1, 16);
            PropVariantClear(&value);
            std::cout << (first ? "" : ",") << "{\"id\":" << json(key) << ",\"name\":" << json(name) << ",\"input\":" << (input ? "true" : "false") << ",\"channels\":" << channels << '}';
            first = false;
        }
    }
    std::cout << "]\n";
}
