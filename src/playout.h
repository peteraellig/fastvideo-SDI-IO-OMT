// OMT, NDI or SDI -> SDI playout. The output mode is chosen from the first picture (size, frame rate N/D, interlaced flag)
// among the modes the card reports; if the incoming format changes the output is restarted in the new mode. With a fixed output
// format the standards converter (convert.h) stands in between, and the output stays as it is when the source changes.
// Included from main.cpp after capture.h (uses ModeInfo, describe, running, stopRequested, Sender and the helpers).
#pragma once

struct Rate { int n = 0, d = 1; };

// Time of frame `index` in 100 ns units / in 48 kHz samples. Exact for fractional rates (59.94: 800.8 samples per frame).
int64_t frameTime(int64_t index, const ModeInfo& m) { return index * 10000000 * m.rateD / m.rateN; }
int64_t audioPosition(int64_t index, const ModeInfo& m) { return index * 48000 * m.rateD / m.rateN; }

// Two frame rates are the same when they differ by less than 0.01 %. Senders write 59.94 as 60000/1001 or 5994/100; both must
// match, while 59.94 and 60 (0.1 % apart) stay different.
bool sameRate(int64_t n1, int64_t d1, int64_t n2, int64_t d2) {
    if (n1 <= 0 || d1 <= 0 || n2 <= 0 || d2 <= 0) return false;
    return std::llabs(n1 * d2 - n2 * d1) * 10000 < n2 * d1;
}

struct IncomingFormat {
    bool valid = false;
    int width = 0, height = 0, rateN = 0, rateD = 1;
    bool interlaced = false;
    bool operator==(const IncomingFormat& o) const {
        return width == o.width && height == o.height && sameRate(rateN, rateD, o.rateN, o.rateD) && interlaced == o.interlaced;
    }
    std::string text() const {
        char buffer[120];
        sprintf_s(buffer, "%dx%d %.3f fps %s", width, height, rateD > 0 ? static_cast<double>(rateN) / rateD : 0.0,
                  interlaced ? "interlaced" : "progressive");
        return buffer;
    }
};

// Where pictures and sound of an output come from. Pictures only reach the buffer once the owner has said which format it expects.
class Source {
protected:
    const int soundChannels; // channels kept for the output: 2, 4, 8 or 16
    Preview& preview;
    int sourceChannels = 0;  // as last reported
    std::mutex mutex;
    IncomingFormat seen, expected;
    std::string error;
    bool changed = false;
    // A format change only counts once the new format has arrived in `stableFrames` pictures in a row. A single odd picture
    // (a glitch at the sender) is dropped and the output repeats the previous one instead of restarting with black.
    static constexpr int stableFrames = 10;
    IncomingFormat pending;
    int pendingCount = 0;
    int64_t newest = -1, newestArrived = 0; // time of the newest picture, and when it came (ticksNow)

    struct VideoIn {
        int width, height, rateN, rateD;
        bool interlaced, uyvy;
        int64_t timestamp;
        const uint8_t* data;
        int stride;
        int64_t dataLength;
    };
    Source(int channels, Preview& meters) : soundChannels(channels), preview(meters) {}

public:
    MediaBuffer buffer;
    std::atomic<uint64_t> videos{0}, audios{0};
    std::atomic<int64_t> lastVideo{0};
    virtual ~Source() = default;
    std::atomic<bool> every{false}; // the output takes what comes, no channel was chosen that could be missing
    virtual bool local() const { return false; } // an SDI input here: arrives evenly, so nothing has to wait in a buffer

    IncomingFormat seenFormat() { std::lock_guard lock(mutex); return seen; }
    void expect(const IncomingFormat& format) { std::lock_guard lock(mutex); expected = format; changed = false; pendingCount = 0; newest = -1; buffer.clear(); }
    bool formatChanged() { std::lock_guard lock(mutex); return changed; }
    void checkError() { std::lock_guard lock(mutex); if (!error.empty()) throw std::runtime_error(error); }
    // The time at the source at the moment `now`, as far as its pictures tell: that of the newest one plus how long it is here. -1 = none yet.
    int64_t timeAt(int64_t now) { std::lock_guard lock(mutex); return newest < 0 ? -1 : newest + now - newestArrived; }

protected:
    void video(const VideoIn& in, int64_t arrived = ticksNow()) {
        if (in.rateD <= 0 || in.rateN <= 0 || in.timestamp < 0) return;
        IncomingFormat now{true, in.width, in.height, in.rateN, in.rateD, in.interlaced};
        {
            std::lock_guard lock(mutex);
            if (!expected.valid) { seen = now; return; }
            if (!(now == expected)) {
                if (pendingCount > 0 && now == pending) ++pendingCount;
                else { pending = now; pendingCount = 1; }
                if (pendingCount >= stableFrames) { seen = now; changed = true; }
                return;
            }
            seen = now;
            pendingCount = 0;
        }
        if (!in.uyvy || !in.data || in.stride < in.width * 2 || in.stride > 65536 || in.dataLength < static_cast<int64_t>(in.stride) * in.height)
            throw std::runtime_error("The source delivers no usable UYVY picture");
        VideoPicture picture;
        picture.timestamp = in.timestamp;
        picture.width = in.width;
        picture.height = in.height;
        picture.pixels.resize(static_cast<size_t>(in.width) * in.height * 2);
        for (int row = 0; row < in.height; ++row)
            std::memcpy(picture.pixels.data() + static_cast<size_t>(row) * in.width * 2, in.data + static_cast<size_t>(row) * in.stride,
                        static_cast<size_t>(in.width) * 2);
        buffer.push(std::move(picture));
        { std::lock_guard lock(mutex); newest = in.timestamp; newestArrived = arrived; }
        ++videos;
        lastVideo = Capture::nowMs();
    }

    // Planar float in (`planeStride` floats per channel), `soundChannels` planar float channels out, scaled by `gain`. Channels the
    // source does not have stay silent; only for a stereo output a mono source goes to both sides.
    void audio(int64_t timestamp, int samples, int channels, const float* data, int planeStride, float gain) {
        // The meters show what the source delivers, also the channels that are not put on SDI.
        preview.sound(channels, samples, [&](int c, int i) { return data[static_cast<size_t>(c) * planeStride + i] * gain; });
        Sound sound;
        sound.timestamp = timestamp;
        sound.samples = samples;
        sound.planar.resize(static_cast<size_t>(samples) * soundChannels, 0.0f);
        for (int c = 0; c < soundChannels; ++c) {
            const int from = soundChannels == 2 && channels == 1 ? 0 : c;
            if (from >= channels) break;
            const float* in = data + static_cast<size_t>(from) * planeStride;
            float* out = &sound.planar[static_cast<size_t>(samples) * c];
            for (int i = 0; i < samples; ++i) out[i] = in[i] * gain;
        }
        if (channels != sourceChannels) {
            sourceChannels = channels;
            std::ostringstream line; // one write, this is the receiver thread
            line << "Source audio: " << channels << (channels == 1 ? " channel" : " channels");
            if (!every && soundChannels > 2 && channels < soundChannels) line << "; the last " << soundChannels - channels << " of the " << soundChannels << " chosen SDI channels stay silent";
            line << "\n";
            std::cout << line.str();
        }
        buffer.push(std::move(sound));
        ++audios;
    }
};

#include "sdi_source.h"

// Receives from an OMT or NDI sender.
class Receiver : public Source {
    omt_receive_t* handle = nullptr;
    std::unique_ptr<ndi::Runtime> ndiRuntime;
    void* ndiHandle = nullptr;
    std::atomic<bool> active{true};
    const float ndiAudioScale;
    std::thread worker;
    bool audioNoticed = false;
    std::vector<uint8_t> converted; // NDI pictures with alpha, converted to UYVY
    // NDI delivers an interlaced picture as two field frames (format type 2 then 3); the first is kept until its partner arrives.
    std::vector<uint8_t> firstField, woven;
    int firstFieldWidth = 0, firstFieldHeight = 0;
    int64_t firstFieldTimecode = 0;

public:
    // `address` is the OMT address ("HOST (name)") or, with ndiSource, the NDI source name ("HOST (name)").
    // `ndiGain` is the NDI audio level choice (1 = unchanged, ndi::referenceGain = NDI reference level); received audio is divided by it.
    // `channels` is how many audio channels the output needs.
    Receiver(const std::string& address, bool ndiSource, float ndiGain, int channels, Preview& meters)
        : Source(channels, meters), ndiAudioScale(1.0f / ndiGain) {
        if (ndiSource) {
            ndiRuntime = std::make_unique<ndi::Runtime>();
            // Fields must be allowed: without it the SDK deinterlaces. Two fields are woven back into one picture in pollNdi.
            ndi::RecvSettings settings{{address.c_str(), nullptr}, ndi::colorFormatUyvyBgra, ndi::bandwidthHighest, true, "SDI Converter"};
            ndiHandle = ndiRuntime->recvCreate(&settings);
            if (!ndiHandle) throw std::runtime_error("NDI receiver could not start");
        } else {
            handle = omt_receive_create(address.c_str(), static_cast<OMTFrameType>(OMTFrameType_Video | OMTFrameType_Audio),
                                        OMTPreferredVideoFormat_UYVY, OMTReceiveFlags_None);
            if (!handle) throw std::runtime_error("Cannot create OMT receiver");
        }
        worker = std::thread([this, ndiSource] {
            try {
                while (active) { if (ndiSource) pollNdi(); else pollOmt(); }
            } catch (const std::exception& e) { std::lock_guard lock(mutex); error = e.what(); }
        });
    }
    ~Receiver() override {
        active = false;
        if (worker.joinable()) worker.join();
        if (handle) omt_receive_destroy(handle);
        if (ndiHandle) ndiRuntime->recvDestroy(ndiHandle);
    }

private:
    void pollOmt() {
        auto* frame = omt_receive(handle, static_cast<OMTFrameType>(OMTFrameType_Video | OMTFrameType_Audio), 20);
        if (!frame) return;
        if (frame->Type == OMTFrameType_Video) {
            if (frame->Timestamp < 0) throw std::runtime_error("Source must provide valid media timestamps");
            video({frame->Width, frame->Height, frame->FrameRateN, frame->FrameRateD, (frame->Flags & OMTVideoFlags_Interlaced) != 0,
                   frame->Codec == OMTCodec_UYVY, frame->Timestamp, static_cast<const uint8_t*>(frame->Data), frame->Stride, frame->DataLength});
        } else if (frame->Type == OMTFrameType_Audio) {
            if (frame->Codec != OMTCodec_FPA1 || frame->SampleRate != 48000 || frame->Channels < 1 || frame->Channels > 32 ||
                frame->SamplesPerChannel < 1 || frame->SamplesPerChannel > 24000 || !frame->Data ||
                frame->DataLength < static_cast<int64_t>(frame->SamplesPerChannel) * frame->Channels * 4) {
                // Unusable sound (for example 44.1 kHz) must not take the picture off air: play it without sound.
                if (!audioNoticed) std::cout << "Warning: the source sends audio that is not 48 kHz; the output plays without sound\n";
                audioNoticed = true;
                return;
            }
            audio(frame->Timestamp, frame->SamplesPerChannel, frame->Channels, static_cast<const float*>(frame->Data), frame->SamplesPerChannel, 1.0f);
        }
    }

    void pollNdi() {
        ndi::VideoFrame v{};
        ndi::AudioFrame a{};
        const int type = ndiRuntime->recvCapture(ndiHandle, &v, &a, nullptr, 20);
        if (type == 1) {
            // The sender's timecode is the media clock shared by its video and audio.
            const bool field = v.formatType == 2 || v.formatType == 3;
            bool uyvy = v.fourcc == fourcc('U', 'Y', 'V', 'Y');
            const uint8_t* data = v.data;
            int stride = v.stride;
            // A source with alpha arrives as BGRA: convert to UYVY and drop the alpha (SDI has no key channel here).
            if (!uyvy && (v.fourcc == fourcc('B', 'G', 'R', 'A') || v.fourcc == fourcc('B', 'G', 'R', 'X')) && v.data && v.width > 0 &&
                v.width % 2 == 0 && v.height > 0 && v.stride >= v.width * 4) {
                bgraToUyvy(v.data, v.stride, v.width, v.height, (field ? v.height * 2 : v.height) < 720);
                data = converted.data();
                stride = v.width * 2;
                uyvy = true;
            }
            if (field && uyvy && data && stride >= v.width * 2) weaveField(v, data, stride);
            else video({v.width, v.height, v.rateN, v.rateD, v.formatType == 0, uyvy, v.timecode, data, stride,
                        static_cast<int64_t>(stride) * v.height});
            ndiRuntime->freeVideo(ndiHandle, &v);
        } else if (type == 2) {
            if (a.sampleRate == 48000 && a.channels >= 1 && a.samples >= 1 && a.samples <= 24000 && a.data && a.channelStride >= a.samples * 4)
                audio(a.timecode, a.samples, a.channels, a.data, a.channelStride / 4, ndiAudioScale);
            ndiRuntime->freeAudio(ndiHandle, &a);
        }
    }

    static constexpr uint32_t fourcc(char a, char b, char c, char d) {
        return static_cast<uint8_t>(a) | (static_cast<uint8_t>(b) << 8) | (static_cast<uint8_t>(c) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
    }

    // BGRA (full range RGB) to UYVY (limited range), BT.601 for SD and BT.709 for HD; chroma is the average of each pixel pair.
    void bgraToUyvy(const uint8_t* source, int stride, int width, int height, bool sd) {
        const double kr = sd ? 0.299 : 0.2126, kb = sd ? 0.114 : 0.0722, kg = 1 - kr - kb;
        const double ys = 219.0 / 255 * 65536, cs = 224.0 / 255 * 65536;
        const int yr = static_cast<int>(std::lround(kr * ys)), yg = static_cast<int>(std::lround(kg * ys)), yb = static_cast<int>(std::lround(kb * ys));
        const int ur = static_cast<int>(std::lround(-kr / (2 * (1 - kb)) * cs)), ug = static_cast<int>(std::lround(-kg / (2 * (1 - kb)) * cs)),
                  ub = static_cast<int>(std::lround(0.5 * cs));
        const int vr = static_cast<int>(std::lround(0.5 * cs)), vg = static_cast<int>(std::lround(-kg / (2 * (1 - kr)) * cs)),
                  vb = static_cast<int>(std::lround(-kb / (2 * (1 - kr)) * cs));
        auto clamp = [](int value) { return static_cast<uint8_t>(value < 1 ? 1 : value > 254 ? 254 : value); };
        converted.resize(static_cast<size_t>(width) * height * 2);
        for (int row = 0; row < height; ++row) {
            const uint8_t* in = source + static_cast<size_t>(row) * stride;
            uint8_t* out = converted.data() + static_cast<size_t>(row) * width * 2;
            for (int x = 0; x < width; x += 2, in += 8, out += 4) {
                const int b0 = in[0], g0 = in[1], r0 = in[2], b1 = in[4], g1 = in[5], r1 = in[6];
                const int r = r0 + r1, g = g0 + g1, b = b0 + b1;
                out[0] = clamp((ur * r + ug * g + ub * b + (128 << 17) + (1 << 16)) >> 17);
                out[1] = clamp((yr * r0 + yg * g0 + yb * b0 + (16 << 16) + (1 << 15)) >> 16);
                out[2] = clamp((vr * r + vg * g + vb * b + (128 << 17) + (1 << 16)) >> 17);
                out[3] = clamp((yr * r1 + yg * g1 + yb * b1 + (16 << 16) + (1 << 15)) >> 16);
            }
        }
    }

    // `data`/`stride`: the field's UYVY lines (the NDI buffer itself, or `converted` for a source with alpha).
    void weaveField(const ndi::VideoFrame& field, const uint8_t* data, int stride) {
        const size_t rowBytes = static_cast<size_t>(field.width) * 2;
        if (field.formatType == 2) { // field 0: upper lines (0, 2, 4, ...)
            firstField.resize(rowBytes * field.height);
            for (int row = 0; row < field.height; ++row)
                std::memcpy(firstField.data() + row * rowBytes, data + static_cast<size_t>(row) * stride, rowBytes);
            firstFieldWidth = field.width;
            firstFieldHeight = field.height;
            firstFieldTimecode = field.timecode;
            return;
        }
        if (firstFieldHeight != field.height || firstFieldWidth != field.width) return; // field 1 without its partner: drop it
        woven.resize(rowBytes * field.height * 2);
        for (int row = 0; row < field.height; ++row) {
            std::memcpy(woven.data() + static_cast<size_t>(2 * row) * rowBytes, firstField.data() + row * rowBytes, rowBytes);
            std::memcpy(woven.data() + static_cast<size_t>(2 * row + 1) * rowBytes, data + static_cast<size_t>(row) * stride, rowBytes);
        }
        firstFieldHeight = 0;
        video({field.width, field.height * 2, field.rateN, field.rateD, true, true, firstFieldTimecode, woven.data(),
               static_cast<int>(rowBytes), static_cast<int64_t>(woven.size())});
    }
};

// The output mode for an incoming picture: same size, same frame rate (exact N/D), same scan type, and DoesSupportVideoMode agrees.
ModeInfo pickOutputMode(IDeckLinkOutput_v14_2_1* output, const IncomingFormat& in) {
    CComPtr<IDeckLinkDisplayModeIterator> iterator;
    check(output->GetDisplayModeIterator(&iterator), "Output mode iterator");
    for (;;) {
        CComPtr<IDeckLinkDisplayMode> display;
        if (iterator->Next(&display) != S_OK) break;
        ModeInfo mode = describe(display);
        if (mode.width != in.width || mode.height != in.height || mode.interlaced != in.interlaced || !sameRate(in.rateN, in.rateD, mode.rateN, mode.rateD))
            continue;
        BMDDisplayMode actual = mode.id;
        long ok = 0;
        if (output->DoesSupportVideoMode(bmdVideoConnectionSDI, mode.id, bmdFormat8BitYUV, bmdNoVideoOutputConversion,
                                         bmdSupportedVideoModeDefault, &actual, &ok) == S_OK && ok)
            return mode;
    }
    throw std::runtime_error("No SDI output mode for the incoming picture: " + in.text() +
                             ". Choose an output format, or set the source to a size and frame rate the card can output");
}

// The output format the user fixed, by the name the driver gives it ("1080p50").
ModeInfo namedOutputMode(IDeckLinkOutput_v14_2_1* output, const std::string& name) {
    CComPtr<IDeckLinkDisplayModeIterator> iterator;
    check(output->GetDisplayModeIterator(&iterator), "Output mode iterator");
    for (;;) {
        CComPtr<IDeckLinkDisplayMode> display;
        if (iterator->Next(&display) != S_OK) break;
        ModeInfo mode = describe(display);
        if (mode.name != name) continue;
        BMDDisplayMode actual = mode.id;
        long ok = 0;
        if (output->DoesSupportVideoMode(bmdVideoConnectionSDI, mode.id, bmdFormat8BitYUV, bmdNoVideoOutputConversion,
                                         bmdSupportedVideoModeDefault, &actual, &ok) == S_OK && ok) return mode;
    }
    throw std::runtime_error("This SDI output cannot play " + name + "; choose another output format");
}

// What the user wants the standards converter to do. An empty `format` = as the source.
struct Conversion { std::string format; bool smooth = true; Fit fit = Fit::Bars; };

struct AudioOut {
    int firstChannel = 0; // 0-based SDI channel
    bool mono = false, off = false;
    int multi = 0; // 4, 8 or 16: the source's channels one to one from SDI channel `firstChannel` on
    int soundChannels() const { return multi ? multi : 2; }                            // taken from the source
    int embedded() const {                                                             // put on SDI: the card takes 2, 8 or 16
        const int last = firstChannel + (multi ? multi : mono ? 1 : 2);
        return last > 8 ? 16 : multi || mono || last > 2 ? 8 : 2;
    }
};

class Player : public IDeckLinkVideoOutputCallback_v14_2_1 {
    std::atomic<ULONG> refs{1};
    struct Slot {
        CComPtr<IDeckLinkMutableVideoFrame_v14_2_1> frame;
        std::atomic<bool> busy{false};
        std::vector<int32_t> audio;
    };
    std::array<Slot, 12> slots;
    CComPtr<IDeckLinkOutput_v14_2_1> output;
    ModeInfo format;
    // Two separate reserves, which used to add up (buffer B gave B-1 frames of source lag PLUS B frames queued on the card):
    // - `bufferFrames` (the user's buffer setting) is the network reserve: the picture played is B-1 frames behind the newest received.
    // - `cardFrames` is the output queue on the card. It only has to cover the engine thread's timing (it refills every 2 ms and on
    //   each completed frame), so it is fixed at 2 frames.
    int bufferFrames;
    static constexpr int cardFrames = 2;
    bool videoEnabled = false, audioEnabled = false, started = false, closed = false;
    std::atomic<bool> stopped{false};
    std::mutex wakeMutex;
    std::condition_variable wake;
    VideoPicture previous;
    bool havePrevious = false;
    const AudioOut audioOut;
    const int audioChannels;
    Preview& preview;
    AudioDesk& desk;
    // Clock following: the card and the sender run on different clocks. Instead of jumping when they drift apart, the source
    // time read per output frame is scaled by `ratio` (at most +-0.1 %, inaudible) so that the newest received picture stays
    // `lag` ahead of what is played. Video picks the picture nearest to the scaled time, audio is resampled to it.
    int64_t origin = 0, index = 0, lag = 0;
    double videoOffset = 0, audioOffset = 0; // source time (100 ns) after `origin` for the next frame's video / audio
    double filteredError = 0;
    uint64_t generation = 0;
    static constexpr double maxCorrection = 0.001;     // +-1000 ppm
    static constexpr double correctionTicks = 3.0e8;   // an error of 30 s worth of ticks would need full correction: gentle P control

    void anchor(int64_t newest) {
        origin = newest - lag;
        videoOffset = audioOffset = 0;
        filteredError = 0;
        ratio = 1.0;
        havePrevious = false;
    }

    // `direct`: an SDI input as the source, or a fixed output format for any source. Each picture is made for its moment and handed to the
    // card as late as it allows. An SDI input needs no buffer; from the network `networkWait` is added against uneven arrival.
    // All times in 100 ns. The card wants a picture 14 ms before it is shown (measured 2027-01-01, UltraStudio Monitor 3G: 13 ms loses some).
    const bool direct;
    std::unique_ptr<PictureConverter> converter;
    int64_t lead = 0;         // a picture is made this long before it is shown
    bool anchored = false;
    int64_t networkWait = 0;  // 0 = from SDI
    int64_t lineTime = 0;
    int64_t step = 0;         // without a converter: see PictureConverter::steady
    VideoPicture incoming;
    int64_t soundIndex = 0;   // next sample for the card
    int64_t tightest = 10000000; // least time the card had for a picture since the last report; under 14 ms it loses some
    static constexpr int64_t cardNeeds = 140000, cardLead = 160000, arrivalJitter = 30000;
    // The time for the work is an estimate; a slow or busy graphics processor needs more. Then everything is made earlier by `extra`, once or a
    // few times, instead of losing pictures for good.
    static constexpr int64_t mostExtra = 600000;
#ifdef SDI_SIMULATED
    BeepFinder sdiBeep{"SdiBeep="};
#endif
    int64_t extra = 0, tightSince = 0;
    int tight = 0;
    static const char* testLead() { static const char* const value = getenv("SDI_LEAD_MS"); return value; }
    void checkTime(int64_t had, int64_t now) {
        tightest = std::min(tightest, had);
        if (had >= cardNeeds || extra >= mostExtra || testLead()) return; // a test wants to see what gets lost
        if (now - tightSince > 20000000) { tightSince = now; tight = 0; }
        if (++tight < 4) return; // a single one is a hiccup of the PC
        const int64_t more = std::min(std::max<int64_t>(cardLead - had, 0) + 20000, mostExtra - extra);
        extra += more; lead += more; lag += more;
        tight = 0;
        anchored = false;
        std::cout << "Notice: the picture work takes longer than planned on this PC; the delay is " << std::llround(more / 10000.0) << " ms more now\n";
    }

public:
    std::atomic<uint64_t> completed{0}, late{0}, dropped{0};
    uint64_t repeated = 0, black = 0, silentSamples = 0, resyncs = 0, scheduled = 0;
    double ratio = 1.0, lagError = 0; // for the health report

    Player(CComPtr<IDeckLinkOutput_v14_2_1> value, const ModeInfo& mode, int depth, const AudioOut& target, Preview& pictures, AudioDesk& matrix, bool byTime = false)
        : output(value), format(mode), bufferFrames(depth), audioOut(target), audioChannels(target.embedded()), preview(pictures), desk(matrix), direct(byTime) {}

    // What stands between the source and the card from now on; nothing = the pictures go out as they come.
    // `length`: how long a picture of an SDI input is under way in the cable, 0 from the network.
    void convert(std::unique_ptr<PictureConverter> value, int64_t wait, int64_t length) {
        converter = std::move(value);
        lineTime = length;
        networkWait = wait;
        step = 0;
        anchored = havePrevious = false;
        if (!direct) return;
        const char* const test = testLead();
        // Even without conversion 6 ms: on a busy PC 2 ms (enough on the Mac) lost single pictures.
        const int64_t work = !converter ? 60000 : (converter->makesPictures() ? (format.interlaced ? 160000 : 140000) : 60000) * (format.height > 1200 ? 2 : 1);
        lead = (test ? std::atoll(test) * 10000 : cardLead) + work + extra;
        lag = lead + arrivalJitter + networkWait + (converter ? converter->reserve(format) : 0);
    }
    int64_t delay() const { return lag; }
    // From the moment a picture comes in until it goes out. Sound of an audio device gets the same, so a microphone next to the camera fits the picture.
    int64_t soundDelay() const { return direct ? lag + lineTime + (converter ? converter->behind() : 0) : lag + cardFrames * frameTime(1, format); }
    double cardTimeMs() { const double ms = tightest / 10000.0; tightest = 10000000; return ms; }
    const PictureConverter* converting() const { return converter.get(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(IDeckLinkVideoOutputCallback_v14_2_1)) {
            *result = static_cast<IDeckLinkVideoOutputCallback_v14_2_1*>(this);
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
    HRESULT STDMETHODCALLTYPE ScheduledFrameCompleted(IDeckLinkVideoFrame_v14_2_1* frame, _BMDOutputFrameCompletionResult result) override {
        if (result == bmdOutputFrameDisplayedLate) ++late;
        else if (result == bmdOutputFrameDropped) ++dropped;
        if (result != bmdOutputFrameFlushed) ++completed;
        for (auto& slot : slots)
            if (slot.frame.p == frame) { slot.busy.store(false, std::memory_order_release); break; }
        wake.notify_one();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ScheduledPlaybackHasStopped() override { stopped = true; wake.notify_one(); return S_OK; }

    void initialize() {
        check(output->EnableVideoOutput(format.id, bmdVideoOutputFlagDefault), "Enable SDI video (port may be occupied)");
        videoEnabled = true;
        check(output->EnableAudioOutput(bmdAudioSampleRate48kHz, bmdAudioSampleType32bitInteger, audioChannels, bmdAudioOutputStreamTimestamped),
              "Enable embedded SDI audio");
        audioEnabled = true;
        for (auto& slot : slots)
            check(output->CreateVideoFrame(format.width, format.height, format.width * 2, bmdFormat8BitYUV, bmdFrameFlagDefault, &slot.frame),
                  "Allocate SDI frame");
        check(output->SetScheduledFrameCompletionCallback(this), "Install playback callback");
        check(output->BeginAudioPreroll(), "Begin audio preroll");
    }

    // Sound for the card from sample `at` on: the source's channels are put on the chosen SDI channels, all others stay silent.
    // `heard` = when the first sample leaves the card (ticksNow), 0 = it does not run yet.
    void playSound(std::vector<int32_t>& sound, int samples, int64_t at, bool silent, int64_t heard = 0) {
        if (silent || audioOut.off) std::fill(sound.begin(), sound.end(), 0);
        if (const int from = audioOut.soundChannels(); from != audioChannels) {
            std::vector<int32_t> wide(static_cast<size_t>(samples) * audioChannels, 0);
            for (int i = 0; i < samples; ++i) {
                const int32_t* in = &sound[static_cast<size_t>(i) * from];
                int32_t* out = &wide[static_cast<size_t>(i) * audioChannels + audioOut.firstChannel];
                if (audioOut.mono) *out = static_cast<int32_t>((static_cast<int64_t>(in[0]) + in[1]) / 2); // mono mix on one channel
                else std::copy_n(in, from, out);
            }
            sound = std::move(wide);
        }
        desk.mix(sound, audioChannels, samples, heard, soundDelay());
#ifdef SDI_SIMULATED
        if (heard) sdiBeep.look(samples, heard, [&](int i) { return static_cast<float>(sound[static_cast<size_t>(i) * audioChannels + std::min(4, audioChannels - 1)] / 2147483648.0); }); // channel 5
#endif
        unsigned int written = 0;
        check(output->ScheduleAudioSamples(sound.data(), samples, static_cast<__int64>(at), 48000, &written), "Schedule SDI audio");
        if (written != static_cast<unsigned int>(samples)) throw std::runtime_error("SDI audio buffer accepted only a partial packet");
    }
    Slot& freeSlot() {
        for (auto& slot : slots) {
            bool expected = false;
            if (slot.busy.compare_exchange_strong(expected, true)) return slot;
        }
        throw std::runtime_error("SDI frame pool exhausted");
    }
    void blacken(void* data) const {
        auto pixels = static_cast<uint8_t*>(data);
        for (int i = 0; i < format.width * format.height * 2; i += 4) { pixels[i] = 128; pixels[i + 1] = 16; pixels[i + 2] = 128; pixels[i + 3] = 16; }
    }
    int64_t cardTime() {
        __int64 time = 0;
        double speed = 0;
        check(output->GetScheduledStreamTime(10000000, &time, &speed), "Read SDI clock");
        return time;
    }

    // ---- direct: picture and sound are both asked for by source time, which is what keeps them together.
    void drawDirect(Source& source, int64_t target, void* data, bool signal) {
        if (converter) {
            if (signal && converter->render(target, frameTime(1, format), static_cast<uint8_t*>(data))) {
                if (converter->stale) ++repeated;
                preview.offer(static_cast<const uint8_t*>(data), format.width * 2, format.width, format.height);
                return;
            }
        } else {
            const int64_t aim = target + step, period = frameTime(1, format);
            const bool fresh = source.buffer.picture(aim, 0, previous);
            if (const int64_t behind = aim - previous.timestamp; fresh && (behind < period / 10 || behind > period * 9 / 10)) step = step ? 0 : -period / 2;
            if (fresh) havePrevious = previous.width == format.width && previous.height == format.height;
            if (havePrevious && signal) {
                std::memcpy(data, previous.pixels.data(), previous.pixels.size());
                if (!fresh) ++repeated;
                preview.offer(previous.pixels.data(), previous.width * 2, previous.width, previous.height);
                return;
            }
        }
        blacken(data);
        ++black;
    }
    // Sound follows in small pieces as it arrives; the card gets silence only when nothing came in time.
    void soundDirect(Source& source, int64_t now, int64_t moment) {
        const int64_t played = now * 48 / 10000;
        const int64_t heard = moment + soundIndex * 10000 / 48 - now;
        constexpr int64_t least = 12 * 48, most = 80 * 48; // samples ahead of what is played
        int64_t ready = 0;
        if (const int64_t end = source.buffer.soundEnd(); anchored && end >= 0)
            ready = static_cast<int64_t>((static_cast<double>(end - origin) - audioOffset) * 0.0048 / ratio) - Interpolator::half - 1;
        ready = std::min(ready, played + most - soundIndex);
        ready = std::min(ready, std::max(desk.ready(heard, soundDelay(), ticksNow()), played + 20 * 48 - soundIndex)); // the card can wait a little for an audio device
        if (soundIndex + std::max<int64_t>(ready, 0) < played + least) ready = played + least - soundIndex;
        if (ready < 48) return;
        const int samples = static_cast<int>(std::min<int64_t>(ready, 4800));
        uint64_t unused = 0;
        auto sound = source.buffer.sound(origin, audioOffset, ratio, samples, audioOut.soundChannels(), anchored ? silentSamples : unused);
        audioOffset += samples * ratio * 10000000.0 / 48000.0;
        playSound(sound, samples, soundIndex, !anchored, heard);
        soundIndex += samples;
    }
    void fillDirect(Source& source) {
        const int64_t period = frameTime(1, format);
        for (;;) {
            const int64_t now = cardTime(), moment = ticksNow();
            soundDirect(source, now, moment);
            // At once, not only when the output needs it: the graphics processor takes the fields apart while there is time.
            if (converter) while (source.buffer.next(incoming)) converter->add(incoming);
            if (frameTime(index, format) - now > lead) return;
            if (frameTime(index, format) <= now) { // too late for this one: go on with the next that can be reached
                index = now * format.rateN / (10000000LL * format.rateD) + 1;
                ++resyncs;
                anchored = false;
            }
            const int64_t start = frameTime(index, format), at = source.timeAt(moment); // source time now; at the start of the frame it is start - now later
            const bool signal = at >= 0 && source.lastVideo > 0 && Capture::nowMs() - source.lastVideo < 500;
            if (at >= 0) {
                const int64_t wanted = at + (start - now) - lag;
                const int64_t error = wanted - origin - std::llround(videoOffset);
                const auto current = source.buffer.state().generation;
                if (!anchored || current != generation || 
                    (signal && (networkWait ? std::fabs(filteredError) > static_cast<double>(std::max<int64_t>(networkWait, 400000)) || std::llabs(error) > 5000000
                                            : std::llabs(error) > std::max<int64_t>(period, 400000) * 3 / 2))) {
                    if (anchored) ++resyncs;
                    origin = wanted;
                    videoOffset = 0;
                    audioOffset = (static_cast<double>(soundIndex) - static_cast<double>(start) * 0.0048) * 10000000.0 / 48000.0 - (converter ? converter->behind() : 0);
                    filteredError = lagError = 0;
                    ratio = 1.0;
                    generation = current;
                    anchored = true;
                } else if (signal) {
                    filteredError += (static_cast<double>(error) - filteredError) * 0.02;
                    ratio = 1.0 + std::clamp(filteredError / correctionTicks, -maxCorrection, maxCorrection);
                    lagError = static_cast<double>(error);
                }
            }
            Slot& slot = freeSlot();
            void* data = nullptr;
            check(slot.frame->GetBytes(&data), "Access SDI frame");
            drawDirect(source, origin + std::llround(videoOffset), data, signal && anchored);
            videoOffset += 10000000.0 * format.rateD / format.rateN * ratio;
            check(output->ScheduleVideoFrame(slot.frame, index * format.rateD, format.rateD, format.rateN), "Schedule SDI video");
            checkTime(start - cardTime(), now);
            ++index;
            ++scheduled;
        }
    }
    void startDirect(Source& source) {
        // Black until the clock runs; the first picture is made for a real moment.
        const int64_t frames = lead / frameTime(1, format) + 2;
        for (; index < frames; ++index) {
            Slot& slot = freeSlot();
            void* data = nullptr;
            check(slot.frame->GetBytes(&data), "Access SDI frame");
            blacken(data);
            check(output->ScheduleVideoFrame(slot.frame, index * format.rateD, format.rateD, format.rateN), "Schedule SDI video");
        }
        std::vector<int32_t> silence(static_cast<size_t>(960) * audioOut.soundChannels(), 0);
        playSound(silence, 960, 0, true);
        soundIndex = 960;
        check(output->EndAudioPreroll(), "End audio preroll");
        check(output->StartScheduledPlayback(0, format.rateN, 1.0), "Start SDI playback");
        started = true;
        generation = source.buffer.state().generation;
    }

    void fill(Source& receiver) {
        unsigned int pending = 0;
        check(output->GetBufferedVideoFrameCount(&pending), "Read output buffer");
        const int64_t period = frameTime(1, format);
        const double exactPeriod = 10000000.0 * format.rateD / format.rateN;
        while (pending < static_cast<unsigned int>(cardFrames)) {
            auto state = receiver.buffer.state();
            int64_t target = origin + std::llround(videoOffset);
            const bool signal = receiver.lastVideo > 0 && Capture::nowMs() - receiver.lastVideo < 500;
            // Hard re-anchor only for a new stream or an error the gentle correction cannot catch up with.
            const int64_t error = state.last - target - lag;
            if (state.generation != generation || (started && signal && (error > period * 6 || state.last < target - period * 3))) {
                anchor(state.last);
                target = origin;
                generation = state.generation;
                ++resyncs;
            } else if (started && signal) {
                // Low-pass the error (the newest timestamp jumps by one frame per arrival), then steer the read speed.
                filteredError += (static_cast<double>(error) - filteredError) * 0.02;
                ratio = 1.0 + std::clamp(filteredError / correctionTicks, -maxCorrection, maxCorrection);
            }
            lagError = static_cast<double>(error);
            Slot* free = &freeSlot();
            const bool fresh = receiver.buffer.picture(target, period / 3, previous);
            // Never copy a picture of another size into the card's buffer (one may slip in while the format changes).
            if (fresh) havePrevious = previous.width == format.width && previous.height == format.height;
            void* data = nullptr;
            check(free->frame->GetBytes(&data), "Access SDI frame");
            if (havePrevious && signal) {
                std::memcpy(data, previous.pixels.data(), previous.pixels.size());
                if (!fresh) ++repeated;
            } else {
                blacken(data);
                ++black;
            }
            const int samples = static_cast<int>(audioPosition(index + 1, format) - audioPosition(index, format));
            free->audio = receiver.buffer.sound(origin, audioOffset, ratio, samples, audioOut.soundChannels(), silentSamples);
            audioOffset += samples * ratio * 10000000.0 / 48000.0;
            videoOffset += exactPeriod * ratio;
            int64_t heard = 0;
            if (started) { const int64_t now = cardTime(); heard = ticksNow() + audioPosition(index, format) * 10000 / 48 - now; }
            playSound(free->audio, samples, audioPosition(index, format), !signal, heard);
            check(output->ScheduleVideoFrame(free->frame, index * format.rateD, format.rateD, format.rateN), "Schedule SDI video");
            ++index;
            ++scheduled;
            ++pending;
            if (havePrevious && signal) preview.offer(previous.pixels.data(), previous.width * 2, previous.width, previous.height);
        }
    }
    void start(Source& receiver) {
        if (direct) { startDirect(receiver); return; }
        auto state = receiver.buffer.state();
        lag = frameTime(bufferFrames - 1, format);
        anchor(state.last);
        generation = state.generation;
        fill(receiver);
        check(output->EndAudioPreroll(), "End audio preroll");
        check(output->StartScheduledPlayback(0, format.rateN, 1.0), "Start SDI playback");
        started = true;
    }
    void tick(Source& receiver) {
        if (direct) {
            fillDirect(receiver);
            shortPause(700);
            return;
        }
        __int64 streamTime = 0;
        double speed = 0;
        check(output->GetScheduledStreamTime(format.rateN, &streamTime, &speed), "Read SDI clock");
        const int64_t frame = streamTime / format.rateD;
        if (frame >= index) { // The card ran past what was scheduled: skip ahead and re-anchor.
            index = frame + cardFrames;
            anchor(receiver.buffer.state().last);
            ++resyncs;
        }
        fill(receiver);
        std::unique_lock lock(wakeMutex);
        wake.wait_for(lock, std::chrono::milliseconds(2));
    }
    unsigned int buffered() {
        unsigned int value = 0;
        check(output->GetBufferedVideoFrameCount(&value), "Read buffered frames");
        return value;
    }
    void close() noexcept {
        if (closed) return;
        closed = true;
        if (started) {
            __int64 actual = 0;
            output->StopScheduledPlayback(0, &actual, format.rateN);
            std::unique_lock lock(wakeMutex);
            wake.wait_for(lock, std::chrono::seconds(2), [this] { return stopped.load(); });
        }
        if (audioEnabled) output->DisableAudioOutput();
        if (videoEnabled) output->DisableVideoOutput();
        output->SetScheduledFrameCompletionCallback(nullptr);
    }
    ~Player() { close(); }
};

// One playout session in one format. Returns true when the incoming format changed (the caller starts a new session).
bool playSession(Source& receiver, IDeckLink* device, IncomingFormat incoming, int seconds, int depth, const AudioOut& audioOut, Preview& preview, AudioDesk& desk,
                 int64_t& startedAt, const Conversion& conversion) {
    CComPtr<IDeckLinkOutput_v14_2_1> output;
    check(device->QueryInterface(__uuidof(IDeckLinkOutput_v14_2_1), reinterpret_cast<void**>(&output)), "DeckLink output interface");
    const ModeInfo mode = conversion.format.empty() ? pickOutputMode(output, incoming) : namedOutputMode(output, conversion.format);
    // The converter for what arrives; nothing when it already is what goes out.
    auto wait = [&](const IncomingFormat& in) { return receiver.local() ? 0 : (depth - 1) * 10000000LL * in.rateD / in.rateN; };
    auto length = [&](const IncomingFormat& in) -> int64_t { return receiver.local() ? 10000000LL * in.rateD / in.rateN : 0; };
    auto converterFor = [&](const IncomingFormat& in) -> std::unique_ptr<PictureConverter> {
        if (in.width == mode.width && in.height == mode.height && in.interlaced == mode.interlaced && sameRate(in.rateN, in.rateD, mode.rateN, mode.rateD)) return nullptr;
        const auto keep = static_cast<size_t>((wait(in) + 1000000) * in.rateN * (in.interlaced ? 2 : 1) / (10000000LL * in.rateD) + 4);
        return std::make_unique<PictureConverter>(in.width, in.height, in.rateN, in.rateD, in.interlaced, mode, conversion.smooth, conversion.fit, keep);
    };
    const bool byTime = receiver.local() || !conversion.format.empty();
    auto first = converterFor(incoming);
    // A source that changes later may need the converter: make its programs ready now, that takes most of a second.
    if (!first && !conversion.format.empty()) try { Graphics::get(); } catch (const std::exception& e) { std::cout << e.what() << "\n"; }
    struct Urgent { // pictures are made at the last moment: no other program may come in between
        const int before = GetThreadPriority(GetCurrentThread());
        explicit Urgent(bool wanted) { if (wanted) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL); }
        ~Urgent() { SetThreadPriority(GetCurrentThread(), before); }
    } urgent(byTime);
    std::cout << "Output mode: " << mode.name << " for incoming " << incoming.text() << "\n";
    receiver.expect(incoming);
    auto begin = Capture::nowMs();
    while (running && receiver.buffer.state().count < static_cast<size_t>(receiver.local() ? 1 : depth)) {
        receiver.checkError();
        if (stopRequested()) { running = false; return false; }
        if (receiver.formatChanged()) { std::cout << "Incoming format changed; restarting the output\n"; return true; }
        // The source stalled before enough pictures arrived: go back to waiting for it instead of giving up.
        if (Capture::nowMs() - begin > 15000) { std::cout << "Notice: source stalled before the output could start; waiting again\n"; return true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!running) return false;
    CComPtr<Player> player;
    player.Attach(new Player(output, mode, depth, audioOut, preview, desk, byTime));
    player->convert(std::move(first), wait(incoming), length(incoming));
    try { player->initialize(); player->start(receiver); } catch (...) { player->close(); throw; }
    std::cout << "Started scheduled SDI output\n";
    if (!startedAt) startedAt = Capture::nowMs();
    auto lastReport = Capture::nowMs();
    bool changed = false;
    try {
        while (running && (seconds == 0 || Capture::nowMs() - startedAt < static_cast<int64_t>(seconds) * 1000)) {
            receiver.checkError();
            if (stopRequested()) { running = false; break; }
            if (receiver.formatChanged() && !conversion.format.empty()) { // the output goes on in its own format
                incoming = receiver.seenFormat();
                std::cout << "Source changed to " << incoming.text() << "; the output stays " << mode.name << "\n";
                auto next = converterFor(incoming);
                receiver.expect(incoming);
                player->convert(std::move(next), wait(incoming), length(incoming));
            }
            if (receiver.formatChanged()) { changed = true; std::cout << "Incoming format changed; restarting the output\n"; break; }
            player->tick(receiver);
            auto now = Capture::nowMs();
            if (now - lastReport >= 1000) {
                lastReport = now;
                auto state = receiver.buffer.state();
                std::cout << "Health={\"mode\":" << json(mode.name) << ",\"receivedVideo\":" << receiver.videos << ",\"receivedAudio\":" << receiver.audios
                          << ",\"sourceAgeMs\":" << (receiver.lastVideo ? now - receiver.lastVideo.load() : -1) << ",\"queueFrames\":" << state.count
                          << ",\"queueDrops\":" << state.discarded << ",\"completed\":" << player->completed << ",\"late\":" << player->late
                          << ",\"dropped\":" << player->dropped << ",\"repeated\":" << player->repeated << ",\"black\":" << player->black
                          << ",\"silentSamples\":" << player->silentSamples << ",\"resyncs\":" << player->resyncs
                          << ",\"clockPpm\":" << std::llround((player->ratio - 1.0) * 1e6) << ",\"lagErrorMs\":" << std::llround(player->lagError / 10000.0)
                          << ",\"buffered\":" << player->buffered();
                if (byTime) // from SDI: what the card needs to take a picture in is its length and about 6 ms more; from the network: since its arrival
                    std::cout << ",\"delayMs\":" << std::llround(player->delay() / 10000.0 + (receiver.local() ? 1000.0 * incoming.rateD / incoming.rateN + 6 : 0)) << ",\"cardTimeMs\":" << player->cardTimeMs() << ",\"incoming\":" << json(incoming.text());
                if (const auto* c = player->converting())
                    std::cout << ",\"between\":" << c->interpolated << ",\"cuts\":" << c->cuts << ",\"starved\":" << c->starved;
                std::cout << desk.health() << "}\n";
            }
        }
    } catch (...) { player->close(); throw; }
    player->close();
    return changed;
}

// Where the audio goes on the SDI output: a stereo pair (firstChannel, firstChannel + 1) or, for "Mono n", the mix of both
// channels on channel n only, or the source's first 4 / 8 / 16 channels one to one (a group starts at its own SDI channel). "Off" plays silence.
AudioOut parseOutputAudio(const std::string& text) {
    AudioOut result;
    if (text == "Off") { result.off = true; return result; }
    if (const auto block = channelBlock(text); block.count) { result.firstChannel = block.first; result.multi = block.count; return result; }
    for (int pair = 0; pair < 4; ++pair)
        if (text == "Stereo " + std::to_string(pair * 2 + 1) + "&" + std::to_string(pair * 2 + 2)) { result.firstChannel = pair * 2; return result; }
    if (const int mono = monoChannel(text); mono >= 0) { result.mono = true; result.firstChannel = mono; return result; }
    throw std::runtime_error("SDI audio must be Off, Stereo 1&2, 3&4, 5&6, 7&8, Mono 1..16, Group 1..4, 8 channels or 16 channels, or All");
}

void runPlay(int outputIndex, const std::string& address, int seconds, int depth, const std::string& kind, const std::string& audioText, const std::string& expectedKey,
             const std::string& ndiLevel, const Conversion& conversion, const std::string& matrix) {
    const bool ndiSource = kind == "ndi", sdiSource = kind == "sdi";
    AudioOut audioOut;
    const bool every = audioText == "All";
    if (!every) audioOut = parseOutputAudio(audioText);
    const float ndiGain = ndi::parseAudioLevel(ndiLevel);
    if (depth < 2 || depth > 10) throw std::runtime_error("Output buffer must be 2 to 10 frames");
    auto all = devices();
    IDeckLink* device = deviceAt(all, outputIndex);
    const auto key = deviceKey(device, outputIndex);
    if (!expectedKey.empty() && key != expectedKey) throw std::runtime_error("SDI device order changed; refresh ports before starting");
    PortLease lease(key);
    // "All" (an SDI input as the source, or the matrix): every channel one to one, as many as this card has.
    const int available = requireAudioChannels(device, audioOut.embedded());
    if (every) audioOut.multi = available >= 16 ? 16 : available >= 8 ? 8 : 0;

    CComPtr<IDeckLinkStatus> status;
    device->QueryInterface(__uuidof(IDeckLinkStatus), reinterpret_cast<void**>(&status));
    __int64 busy = 0;
    if (status && status->GetInt(bmdDeckLinkStatusBusy, &busy) == S_OK && busy) throw std::runtime_error("Port is busy (used by another program)");
    if (!capable(device, bmdDeviceSupportsPlayback)) throw std::runtime_error("Selected device is not configured for playback; check Desktop Video Setup");
    Preview preview;
    AudioDesk desk(matrix, preview);
    DeskCommands commands(desk);
    std::unique_ptr<Source> source;
    if (sdiSource) source = std::make_unique<SdiSource>(address, audioOut.soundChannels(), preview, desk);
    else source = std::make_unique<Receiver>(address, ndiSource, ndiGain, audioOut.soundChannels(), preview);
    Source& receiver = *source;
    receiver.every = every;
    int64_t startedAt = 0;
    const auto runBegin = Capture::nowMs(); // SECONDS (test runs) also limits waiting; the GUI passes 0 = unlimited
    do {
        // Wait as long as it takes for the source (it may start after the converter); the port stays reserved meanwhile.
        auto lastNotice = Capture::nowMs() - 60000;
        IncomingFormat incoming;
        while (running && !(incoming = receiver.seenFormat()).valid) {
            receiver.checkError();
            if (stopRequested()) return;
            if (seconds && Capture::nowMs() - runBegin >= static_cast<int64_t>(seconds) * 1000) { std::cout << "Stopped\n"; return; }
            if (Capture::nowMs() - lastNotice >= 10000) {
                if (sdiSource) std::cout << "Notice: waiting for a signal at the SDI input\n";
                else std::cout << "Notice: waiting for " << (ndiSource ? "NDI" : "OMT") << " source " << address << "\n";
                lastNotice = Capture::nowMs();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!running) break;
        // Let the sender settle: take the latest seen format after a short moment.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        incoming = receiver.seenFormat();
        if (!playSession(receiver, device, incoming, seconds, depth, audioOut, preview, desk, startedAt, conversion)) break;
    } while (running);
    std::cout << "Stopped\n";
}

// Synthetic OMT sender for loop tests: a moving bar, shifted by 200 px on odd lines when interlaced (so both fields differ),
// and a 1 kHz tone: both channels at -20 dBFS, or with more than 2 channels channel n at n * 0.05, so a mixed-up channel shows.
void runTestSource(const std::string& name, int width, int height, int rateN, int rateD, bool interlaced, int seconds, bool ndiOutput, int channels) {
    if (channels < 1 || channels > 16) throw std::runtime_error("Test source: 1 to 16 audio channels");
    std::unique_ptr<Sink> sink;
    if (ndiOutput) sink = std::make_unique<NdiSink>(name);
    else sink = std::make_unique<OmtSink>(name, OMTQuality_Default);
    std::cout << "Test source " << sink->describe() << ": " << width << "x" << height << " " << rateN << "/" << rateD << (interlaced ? " interlaced" : " progressive") << "\n";
    ModeInfo timing;
    timing.rateN = rateN;
    timing.rateD = rateD;
    std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 2);
    const bool flash = getenv("SDI_TEST_FLASH"); // instead: 100 ms white and the tone together, once a second (--probe then tells how far apart they arrive)
    const auto begin = std::chrono::steady_clock::now();
    int64_t audioDone = 0;
    for (int64_t frameIndex = 0; running && !stopRequested(); ++frameIndex) {
        if (seconds && frameTime(frameIndex, timing) > static_cast<int64_t>(seconds) * 10000000) break;
        for (int y = 0; y < height; ++y) {
            const int shift = interlaced && (y & 1) ? 200 : 0;
            const int bar = static_cast<int>((frameIndex * 16 + shift) % width);
            unsigned char* row = pixels.data() + static_cast<size_t>(y) * width * 2;
            for (int x = 0; x < width; ++x) {
                const bool white = flash ? frameTime(frameIndex, timing) % 10000000 < 1000000 : ((x - bar + width) % width) < 64;
                row[x * 2] = 128;
                row[x * 2 + 1] = white ? 235 : flash ? 16 : 64;
            }
        }
        Packet videoPacket;
        videoPacket.video = pixels; // the sinks read the picture from the packet
        OMTMediaFrame& v = videoPacket.frame;
        v.Type = OMTFrameType_Video;
        v.Codec = OMTCodec_UYVY;
        v.Width = width;
        v.Height = height;
        v.Stride = width * 2;
        v.Flags = interlaced ? OMTVideoFlags_Interlaced : OMTVideoFlags_None;
        v.FrameRateN = rateN;
        v.FrameRateD = rateD;
        v.AspectRatio = height < 720 ? 4.0f / 3 : 16.0f / 9;
        v.ColorSpace = height < 720 ? OMTColorSpace_BT601 : OMTColorSpace_BT709;
        v.Timestamp = frameTime(frameIndex, timing);
        v.Data = videoPacket.video.data();
        v.DataLength = static_cast<int>(pixels.size());
        sink->send(videoPacket);
        const int64_t endSample = audioPosition(frameIndex + 1, timing);
        const int count = static_cast<int>(endSample - audioDone);
        std::vector<float> tone(static_cast<size_t>(count) * channels);
        for (int i = 0; i < count; ++i) {
            const float s = flash && (audioDone + i) % 48000 >= 4800 ? 0 : static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * (audioDone + i) / 48000.0));
            for (int c = 0; c < channels; ++c) tone[static_cast<size_t>(count) * c + i] = s * (channels > 2 ? 0.05f * (c + 1) : 0.1f);
        }
        Packet audioPacket;
        audioPacket.audio = std::move(tone);
        OMTMediaFrame& a = audioPacket.frame;
        a.Type = OMTFrameType_Audio;
        a.Codec = OMTCodec_FPA1;
        a.SampleRate = 48000;
        a.Channels = channels;
        a.SamplesPerChannel = count;
        a.Timestamp = audioDone * 10000000 / 48000;
        a.Data = audioPacket.audio.data();
        a.DataLength = count * channels * 4;
        sink->send(audioPacket);
        audioDone = endSample;
        std::this_thread::sleep_until(begin + std::chrono::nanoseconds(frameTime(frameIndex + 1, timing) * 100));
        // SDI_TEST_JITTER=ms: each picture leaves up to that much too late, like on a busy network
        if (static const char* const jitter = getenv("SDI_TEST_JITTER"); jitter) std::this_thread::sleep_for(std::chrono::microseconds(std::rand() % (std::atoi(jitter) * 1000 + 1)));
    }
}

void listSources() {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    int count = 0;
    char** addresses = omt_discovery_getaddresses(&count);
    std::cout << '[';
    for (int i = 0; i < count; ++i) std::cout << (i ? "," : "") << json(addresses[i]);
    std::cout << "]\n";
}

// For the window: keeps searching until "stop" and reports every change at once, so a source that appears later is in the list by itself.
// "settled" comes after the first seconds; until then more sources are to be expected.
void watchSources() {
    std::unique_ptr<ndi::Runtime> runtime;
    void* finder = nullptr;
    std::string ndiError, sent;
    try {
        runtime = std::make_unique<ndi::Runtime>();
        ndi::FindSettings settings{true, nullptr, nullptr};
        finder = runtime->findCreate(&settings);
        if (!finder) throw std::runtime_error("NDI search could not start");
    } catch (const std::exception& e) { ndiError = e.what(); } // OMT works without NDI
    for (int round = 0; running && !stopRequested(); ++round) {
        std::set<std::string> omt, ndiNames; // sorted: another order is not a change
        int count = 0;
        char** addresses = omt_discovery_getaddresses(&count);
        for (int i = 0; i < count; ++i) omt.insert(addresses[i]);
        if (finder) {
            uint32_t found = 0;
            const ndi::Source* sources = runtime->findSources(finder, &found);
            for (uint32_t i = 0; i < found; ++i) ndiNames.insert(sources[i].name);
        }
        auto list = [](const std::set<std::string>& names) {
            std::string text;
            for (auto& name : names) text += (text.empty() ? "" : ",") + json(name);
            return "[" + text + "]";
        };
        const std::string line = "Sources={\"OMT\":" + list(omt) + ",\"NDI\":" + list(ndiNames) + ",\"ndiError\":" + json(ndiError) +
                                 ",\"settled\":" + (round >= 12 ? "true" : "false") + "}\n";
        if (line != sent) std::cout << (sent = line);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (finder) runtime->findDestroy(finder);
}

void listNdiSources() {
    ndi::Runtime runtime;
    std::cout << '[';
    bool first = true;
    for (auto& name : ndi::findNdiSources(runtime, 3)) {
        std::cout << (first ? "" : ",") << json(name);
        first = false;
    }
    std::cout << "]\n";
}
