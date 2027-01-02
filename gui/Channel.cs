using System.Globalization;
using System.Text.Json;

namespace SdiConverter;

/// <summary>What is wrong with a port right now. Level: info (used by another program), warning or error; Word: short, for the status; Hint: in place of the picture.</summary>
/// <summary>Why a port may not start now: what to do in a few words, and the whole sentence.</summary>
public sealed record Refusal(string Hint, string Text);
public sealed record Fault(string Level, string Word, string Hint, string Text);

/// <summary>
/// One SDI port with its settings and its own engine process. Holds no controls; everything runs on the thread that created it
/// (engine callbacks are posted there through the synchronization context).
/// </summary>
public sealed class Channel
{
    /// <summary>An engine that says nothing for this long hangs (a waiting engine reports every 10 s, a running one every second).</summary>
    public static int SilenceLimitMs = 30000;

    private readonly SynchronizationContext context = SynchronizationContext.Current ?? new SynchronizationContext();
    private readonly SystemLoad load = new();
    private EngineProcess? engine;
    private PreviewMemory? preview;
    private TaskCompletionSource? engineEnded;
    private bool transitioning, stopping;
    private string lastError = "", failure = "";
    private long previousLoss = -1, engineStartedAt, lastLineAt, lossUntil, lossSum, waitingSince;
    private int withoutPicture, takenSeen, soundBlocks;
    private long soundAt;
    // Automatic restart after a failure: waits 3 s, doubling up to 30 s while the engine keeps failing quickly.
    private CancellationTokenSource? restartPending;
    private int restartDelay;

    public Channel(SdiDevice device, ChannelSettings settings)
    {
        Device = device;
        Settings = settings;
        settings.Normalize();
        if (settings.Direction == "Input" && !device.Capture) settings.Direction = "Output";
        if (settings.Direction == "Output" && !device.Playback) settings.Direction = "Input";
    }

    public event Action? SettingsChanged;
    /// <summary>The user made an input an output: it can no longer be the source of another port.</summary>
    public event Action? BecameOutput;
    /// <summary>A line for the log: level (info, warning, error) and text.</summary>
    public event Action<string, string>? Logged;
    /// <summary>Lets the owner refuse a start, for example because another port already sends under this name.</summary>
    public Func<Channel, Refusal?>? StartCheck;
    private Refusal? refused;
    /// <summary>Which own output plays this port directly as its SDI source ("SDI 4"), or null.</summary>
    public Func<Channel, string?>? HeldBy;
    /// <summary>How a port is called, by its key.</summary>
    public Func<string, string>? PortName;
    /// <summary>The copy for a Windows audio device that is set at the port with this key.</summary>
    public Func<string, AudioMatrix?>? MatrixOf;
    /// <summary>This output took an SDI input or let go of it: that port has to look at its own state at once.</summary>
    public event Action? HoldingChanged;
    private string holding = "";
    public void Recheck() => CheckFault();
    /// <summary>The output has a format of its own, whatever the source sends.</summary>
    private bool Converts => !IsInput && Settings.OutputFormat != ChannelSettings.AsSource;
    public bool FromSdi => !IsInput && Settings.SourceKind == "SDI";
    private string SourceName => FromSdi ? PortName?.Invoke(Settings.Source) ?? Settings.Source : Settings.Source;

    public SdiDevice Device { get; private set; }
    public ChannelSettings Settings { get; }
    public string Key => Device.Key;
    public bool IsInput => Settings.Direction == "Input";
    public bool Missing { get; private set; }
    public bool Active => engine != null || transitioning || restartPending != null;
    public bool Transitioning => transitioning;
    /// <summary>idle, starting, running, waiting, stopping, restarting, error</summary>
    public string Phase { get; private set; } = "idle";
    public string Status { get; private set; } = "Ready";
    public string Warning { get; private set; } = "";
    public string Format { get; private set; } = "";
    /// <summary>What arrives at an output from its source, as "1080p50"; empty while nothing does.</summary>
    public string Incoming { get; private set; } = "";
    public string SendingAs { get; private set; } = "";
    public int Receivers { get; private set; }
    /// <summary>true while pictures really flow (SDI signal present, or source pictures on the output).</summary>
    public bool Picture { get; private set; }
    public bool RecentLoss { get; private set; }
    public IReadOnlyList<string[]> Figures { get; private set; } = [];
    public double CpuPercent { get; private set; }
    public long RamBytes { get; private set; }
    public Fault? Fault { get; private set; }
    /// <summary>What another program does with the port: capture, playback, other, unknown, or nothing. An active port is held by its own engine.</summary>
    public string Taken => Active ? "" : Device.Busy switch { null => "unknown", 0 => "", var busy when (busy & 1) != 0 => "capture", var busy when (busy & 2) != 0 => "playback", _ => "other" };
    /// <summary>Another program uses the port: nothing can be done with it here until it is free.</summary>
    public bool InUse => !Active && (takenSeen >= 2 || Holder is not null);
    public string? Holder => Active ? null : HeldBy?.Invoke(this);
    /// <summary>Peak level of every arriving channel, 1 = full scale.</summary>
    public float[] Levels { get; } = new float[16];
    /// <summary>How many audio channels arrive now (SDI channels of an input, channels of the source of an output); 0 = no sound arrives. Updates Levels.</summary>
    public int ReadLevels()
    {
        if (preview is null || engine is null) return 0;
        var (channels, blocks) = preview.ReadLevels(Levels);
        if (blocks != soundBlocks) { soundBlocks = blocks; soundAt = Environment.TickCount64; }
        return blocks != 0 && Environment.TickCount64 - soundAt < 500 ? channels : 0;
    }
    /// <summary>The audio devices of the running engine: the sources of the matrix in their order, and as the ninth the one that gets a copy of the input.</summary>
    public DeviceReport[] ReadDevices() => preview is null || engine is null || audioText.Length == 0 ? [] : [.. Enumerable.Range(0, 9).Select(preview.ReadDevice)];

    private string audioText = "";
    private long deviceBrokenSince;
    private AudioMatrix? Copied => IsInput ? Settings.Matrix : FromSdi ? MatrixOf?.Invoke(Settings.Source) : null;
    // What the engine has to do besides the choice of channels (src/audio_desk.h); empty = nothing
    private string AudioText() => string.Join(";", new[] { Settings.Mixes ? Settings.Matrix.SourceText() : "", Copied?.CopyText() ?? "" }.Where(t => t.Length > 0));
    /// <summary>Hands a changed matrix, its own or that of the SDI input it plays, to the running engine.</summary>
    public void UpdateAudio()
    {
        if (engine is null || stopping || AudioText() is var text && text == audioText) return;
        audioText = text;
        engine.SendAudio(text);
    }

    private string? DeviceFault()
    {
        var found = "";
        if (preview is not null && engine is not null && audioText.Length > 0)
        {
            var uses = Settings.Mixes ? Settings.Matrix.Inputs : [];
            for (var i = 0; i <= uses.Count && found.Length == 0; i++)
            {
                var target = i == uses.Count;
                var device = target ? Copied is { Send: true } copied ? copied.Target : null : uses[i];
                if (device is null || !target && !Settings.Matrix.Map.Any(m => m[0] == 'a' + i)) continue;
                found = preview.ReadDevice(target ? 8 : i).State switch
                {
                    DeviceReport.Missing => $"The audio device \"{device.Name}\" is not there. {(target ? "It gets no sound" : "Its channels are silent")} until it is back",
                    DeviceReport.Denied => $"Windows blocks the audio device \"{device.Name}\". Allow it in the Windows settings under Privacy, Microphone",
                    DeviceReport.Failed => $"The audio device \"{device.Name}\" cannot be opened. {(target ? "It gets no sound" : "Its channels are silent")}",
                    _ => ""
                };
            }
        }
        if (found.Length == 0) { deviceBrokenSince = 0; return null; }
        if (deviceBrokenSince == 0) deviceBrokenSince = Environment.TickCount64;
        return Environment.TickCount64 - deviceBrokenSince >= 2000 ? found : null;
    }

    /// <summary>Whether somebody looks at the live pictures.</summary>
    public bool PreviewWanted { get; set; }
    /// <summary>The newest small picture (JPEG), or null when there is no new one.</summary>
    public byte[]? NewPicture()
    {
        if (preview is null) return null;
        preview.Wanted = PreviewWanted;
        return PreviewWanted ? preview.ReadNew() : null;
    }

    /// <summary>Takes over what the driver reports now (index, busy state); `current` is null when the port has gone.</summary>
    public void Update(SdiDevice? current)
    {
        Missing = current is null;
        if (current is not null) Device = current;
        // Twice in a row: an answer of the driver from just before our own engine let go of the port does not count.
        takenSeen = Taken is "" or "unknown" || Holder is not null ? 0 : takenSeen + 1;
        CheckFault();
    }

    /// <summary>Changes one setting. Returns the reason when it cannot be changed now.</summary>
    public string? Set(string field, JsonElement value)
    {
        string Text() => value.ValueKind == JsonValueKind.String ? value.GetString()!.Trim() : "";
        bool Flag() => value.ValueKind == JsonValueKind.True;
        if (field is not ("autoRestart" or "autoStart" or "matrix") && Active) return "Stop the port first.";
        switch (field)
        {
            case "direction":
                if (Text() == "Input" ? !Device.Capture : !Device.Playback) return "The driver does not offer this direction for the port.";
                if (Settings.Direction == Text()) break;
                if (Holder is { } holder) return $"{holder} plays this port directly. Stop it first.";
                Settings.Direction = Text(); ClearResult();
                if (!IsInput) BecameOutput?.Invoke();
                break;
            case "sender": Settings.Sender = Text(); break;
            case "output": Settings.Output = Text(); break;
            case "sourceKind":
                if (Settings.SourceKind != Text()) { Settings.SourceKind = Text(); Settings.Source = ""; }
                break;
            case "source": Settings.Source = Text(); break;
            case "quality": Settings.Quality = Text(); break;
            case "audio": Settings.Audio = Text(); break;
            case "matrix":
                try { Settings.Matrix = value.Deserialize<AudioMatrix>(JsonSerializerOptions.Web) ?? new(); }
                catch (JsonException) { return "Unknown audio matrix."; }
                break;
            case "duplicate": Settings.Duplicate = Text(); break;
            case "outputFormat": Settings.OutputFormat = Text(); break;
            case "motion": Settings.Motion = Text(); break;
            case "fit": Settings.Fit = Text(); break;
            case "buffer": if (value.ValueKind == JsonValueKind.Number && value.TryGetInt32(out var frames)) Settings.Buffer = frames; break;
            case "ndiReferenceLevel": Settings.NdiReferenceLevel = Flag(); break;
            case "autoRestart": Settings.AutoRestart = Flag(); break;
            case "autoStart": Settings.AutoStart = Flag(); break;
            default: return "Unknown setting.";
        }
        Settings.Normalize();
        SettingsChanged?.Invoke();
        return null;
    }

    /// <summary>A cable from a network source to this port: the port becomes an output that plays it.</summary>
    public string? Connect(string kind, string source)
    {
        if (Active) return "Stop the port first.";
        if (!Device.Playback) return "The driver does not offer this port as an output.";
        if (!ChannelSettings.Kinds.Contains(kind)) return "Unknown source type.";
        if (Settings.Direction != "Output") ClearResult();
        Settings.Direction = "Output";
        Settings.SourceKind = kind;
        Settings.Source = source.Trim();
        SettingsChanged?.Invoke();
        return null;
    }

    private void ClearResult()
    {
        if (Phase == "error") Phase = "idle";
        if (!Active) { Status = "Ready"; Format = SendingAs = failure = ""; Figures = []; }
        CheckFault();
    }

    public Task StartAsync() { restartDelay = 0; return StartAsync(false); }

    private async Task StartAsync(bool automatic)
    {
        if (Active) return;
        transitioning = true;
        Phase = automatic ? "restarting" : "starting";
        Status = "Checking port …";
        refused = null;
        CheckFault();
        var inUse = false;
        try
        {
            if (IsInput && Settings.Sender.Length == 0) throw new InvalidOperationException("Enter a sender name.");
            if (!IsInput && Settings.Source.Length == 0) throw new InvalidOperationException("Choose a source.");
            if ((refused = StartCheck?.Invoke(this)) is not null) throw new InvalidOperationException(refused.Text);
            var current = (await SdiDevice.DiscoverAsync()).SingleOrDefault(d => d.Key == Key);
            if (current is null || current.Name != Device.Name) throw new InvalidOperationException("Port changed or disconnected. Refresh ports.");
            if (current.Busy is null) throw new InvalidOperationException("Cannot verify port availability. Check Desktop Video and refresh ports.");
            if (current.Busy > 0) { inUse = true; Device = current; throw new InvalidOperationException("Port is busy in another application."); }
            if (IsInput ? !current.Capture : !current.Playback)
                throw new InvalidOperationException("Direction is unavailable in the current card profile. Refresh ports.");
            Update(current);
            var s = Settings;
            var index = current.Index.ToString(CultureInfo.InvariantCulture);
            var level = s.NdiReferenceLevel ? "ndi" : "unity";
            audioText = AudioText();
            string[] matrix = audioText.Length > 0 ? [audioText] : [];
            string[] args = IsInput
                ? ["--capture", index, s.Sender, "0", s.Quality, s.Output == "OMT + NDI" ? "omt+ndi" : s.Output.ToLowerInvariant(), s.Audio,
                    s.Duplicate switch { "Add a number" => "increment", "Retry until free" => "retry", "Retry 10 minutes" => "retry10", _ => "abort" }, Key, level, .. matrix]
                : ["--play", index, s.Source, "0", s.Buffer.ToString(CultureInfo.InvariantCulture), s.SourceKind.ToLowerInvariant(), FromSdi || s.Mixes ? "All" : s.Audio, Key, level,
                    .. FromSdi || Converts || matrix.Length > 0 ? new[] { s.OutputFormat == ChannelSettings.AsSource ? "source" : s.OutputFormat, s.Motion.ToLowerInvariant(), s.Fit.ToLowerInvariant() } : [], .. matrix];
            previousLoss = -1; lastError = ""; stopping = false; withoutPicture = 0; lossUntil = lossSum = 0;
            if (!automatic) failure = "";
            Format = SendingAs = Warning = ""; Figures = [];
            var created = new EngineProcess(args);
            var ended = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            created.Line += line => context.Post(_ => { if (engine == created) HandleLine(line); }, null);
            created.Exited += code => context.Post(_ => Ended(created, ended, code), null);
            engine = created; engineEnded = ended;
            engineStartedAt = lastLineAt = Environment.TickCount64;
            try { created.ShowIn(preview ??= new PreviewMemory()); } catch (IOException) { } // without live pictures rather than not at all
            created.Start();
            Status = automatic ? "Restarting …" : "Starting …";
            if (!automatic)
                Log(IsInput ? $"Started as input: \"{s.Sender}\" over {s.Output}, audio {s.Audio}" : FromSdi ? $"Started as output: {SourceName} directly, format {s.OutputFormat.ToLowerInvariant()}, {(s.Mixes ? "audio matrix" : "all audio channels")}"
                    : $"Started as output: {s.SourceKind} source \"{s.Source}\", audio {s.Audio}, buffer {s.Buffer}{(Converts ? ", format " + s.OutputFormat : "")}");
        }
        catch (Exception ex)
        {
            engine?.Dispose(); engine = null; engineEnded = null;
            if (inUse && !automatic) { takenSeen = 2; Phase = "idle"; Status = ex.Message; return; } // not a failure: shown as "In use"
            failure = "Cannot start: " + ex.Message;
            if (automatic && Settings.AutoRestart) ScheduleRestart(ex.Message, false);
            else { Phase = "error"; Status = failure; }
        }
        finally { transitioning = false; CheckFault(); }
    }

    private void Ended(EngineProcess ending, TaskCompletionSource ended, int code)
    {
        if (engine == ending)
        {
            engine = null; engineEnded = null;
            ending.Dispose();
            preview?.Dispose(); preview = null;
            Device = Device with { Busy = 0 }; // what the driver said while our own engine held the port; the next scan corrects it
            Picture = RecentLoss = false; Incoming = ""; Receivers = 0; Warning = Format = SendingAs = "";
            var reason = lastError.Length > 0 ? lastError : $"engine exited ({code})";
            if (stopping || code == 0) { Phase = "idle"; Status = "Stopped"; Log("Stopped"); }
            else
            {
                failure = "Stopped: " + reason;
                if (Settings.AutoRestart) ScheduleRestart(reason, Environment.TickCount64 - engineStartedAt > 60000);
                else { Phase = "error"; Status = "Error: " + reason; }
            }
            CheckFault();
        }
        ended.TrySetResult();
    }

    // A failed channel keeps its port and settings and tries again until the user stops it.
    private void ScheduleRestart(string reason, bool ranLong)
    {
        restartDelay = ranLong ? 3 : Math.Min(Math.Max(restartDelay * 2, 3), 30);
        var pending = new CancellationTokenSource();
        restartPending = pending;
        Phase = "restarting";
        Status = $"Error: {reason} · restarting in {restartDelay} s";
        _ = RestartAfterAsync(restartDelay, pending);
    }

    private async Task RestartAfterAsync(int seconds, CancellationTokenSource pending)
    {
        try { await Task.Delay(TimeSpan.FromSeconds(seconds), pending.Token); }
        catch (OperationCanceledException) { return; }
        if (restartPending != pending) return;
        restartPending = null; pending.Dispose();
        await StartAsync(true);
    }

    public async Task StopAsync()
    {
        // A start preflight must finish before Stop all / closing can complete.
        while (transitioning) await Task.Delay(25);
        if (restartPending is { } pending)
        {
            restartPending = null; pending.Cancel(); pending.Dispose();
            Phase = "idle"; Status = "Stopped"; Log("Stopped");
            CheckFault();
        }
        if (engine is not { } current || engineEnded is not { } ended) return;
        transitioning = true; stopping = true; Phase = "stopping"; Status = "Stopping …";
        try
        {
            current.RequestStop();
            if (await Task.WhenAny(ended.Task, Task.Delay(6000)) != ended.Task)
            {
                current.Kill();
                if (await Task.WhenAny(ended.Task, Task.Delay(5000)) != ended.Task) { Phase = "error"; Status = "Stop failed: the engine does not end"; }
            }
        }
        finally { transitioning = false; CheckFault(); }
    }

    /// <summary>Once a second: CPU/RAM of the engine, and the watchdog for an engine that hangs.</summary>
    public void Tick()
    {
        load.Read(engine?.Process);
        CpuPercent = engine is null ? 0 : load.LastEngineCpuPercent;
        RamBytes = engine is null ? 0 : load.LastEngineRamBytes;
        if (engine is not null && !stopping && Environment.TickCount64 - lastLineAt > SilenceLimitMs)
        {
            lastError = "the engine did not respond and was ended";
            lastLineAt = Environment.TickCount64;
            engine.Kill();
        }
        CheckFault();
    }

    private void Log(string text, string level = "info") => Logged?.Invoke(level, text);

    private Fault? FindFault()
    {
        if (Missing) return new("error", "Not found", "not found", "The port is not there any more. Check the card and its driver");
        if (Holder is { } holder) return new("info", "In use", "in use", $"{holder} plays this input directly");
        if (InUse) return new("info", "In use", "in use", "Another program uses this port" + Taken switch { "capture" => " as an input", "playback" => " as an output", _ => "" });
        if (Phase == "error" && refused is not null) return new("error", "Not started", refused.Hint, failure);
        if (Phase is "error" or "restarting" && failure.Length > 0)
            return new("error", "Error", "no picture", Settings.AutoRestart && Phase == "restarting" ? failure + " (tries again by itself)" : failure);
        if (!Active) return null;
        // Every output waits a moment for its source; only a longer wait is worth a warning.
        if (Phase == "waiting" && Environment.TickCount64 - waitingSince < 3000) return null;
        if (Phase == "waiting") return new("warning", "Waiting", IsInput ? "no picture" : "no source", char.ToUpperInvariant(Status[0]) + Status[1..]);
        if (Phase != "running") return null;
        if (!Picture)
            return withoutPicture < 2 ? Fault?.Level == "warning" ? Fault : null // right after a start the first report may still be empty
                : IsInput ? new("warning", "No signal", "no signal", "No SDI signal at the input")
                : FromSdi ? new("warning", "No signal", "no signal", $"No SDI signal at {SourceName}, the output is black")
                : new("warning", "No source", "no source", $"The source \"{Settings.Source}\" sends no picture, the output is black");
        if (Environment.TickCount64 < lossUntil) return new("warning", "Losses", "", "Pictures or sound are being lost. Check source, network and CPU load");
        if (DeviceFault() is { } device) return new("warning", "Audio", "", device);
        return Warning.Length > 0 ? new("warning", "Warning", "", Warning) : null;
    }

    /// <summary>Finds out what is wrong now. Only a change goes to the log, so a fault that lasts for hours fills one line.</summary>
    private void CheckFault()
    {
        // The obstacle is gone: the message would only mislead.
        if (Phase == "error" && refused is not null && StartCheck?.Invoke(this) is null) { refused = null; Phase = "idle"; Status = "Stopped"; }
        var holds = Active && FromSdi ? Settings.Source : "";
        if (holds != holding) { holding = holds; HoldingChanged?.Invoke(); }
        var before = Fault;
        Fault = FindFault();
        if (Fault == before) return;
        if (Fault is not null) { Log(Fault.Text, Fault.Level); return; }
        if (before!.Word == "In use" && !Active) Log("The port is free again");
        else if (Phase == "running")
            Log(before.Word switch { "No signal" => "The SDI signal is back", "No source" => "The source is back", "Losses" => $"No more losses, {lossSum} in total", "Audio" => "The audio device works again", _ => "Running" });
    }

    // "1920x1080 25.000 fps interlaced" -> "1080i50", as the card calls it
    private static string ShortFormat(string text)
    {
        var part = text.Split(' ', 'x');
        if (part.Length != 5 || !double.TryParse(part[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var rate)) return "";
        var fields = part[4] == "interlaced";
        return (part[1] switch { "486" => "525", "576" => "625", var lines => lines }) + (fields ? "i" : "p") + Math.Round(fields ? rate * 2 : rate, 2).ToString("0.##", CultureInfo.InvariantCulture);
    }

    private void HandleLine(string line)
    {
        lastLineAt = Environment.TickCount64;
        if (!line.StartsWith("Health="))
        {
            if (line.StartsWith("Error:"))
            {
                // Normally one line, the reason for the end, which is reported then. An earlier different one must not get lost.
                var error = line[6..].Trim();
                if (lastError.Length > 0 && lastError != error) Log(lastError);
                lastError = error;
            }
            else if (line.StartsWith("Warning:")) Warning = line[8..].Trim();
            else if (line.StartsWith("Sending as "))
            {
                var end = line.IndexOf(" (starting mode", StringComparison.Ordinal);
                SendingAs = end > 11 ? line[11..end] : line[11..];
                Log("Sending as " + SendingAs);
            }
            else if (line.StartsWith("Notice:"))
            {
                if (stopping) return;
                Status = line[7..].Trim();
                if (Status.Contains("waiting") && Phase != "waiting") waitingSince = Environment.TickCount64;
                if (Status.Contains("waiting")) { Phase = "waiting"; Picture = false; Format = ""; }
                else Log(char.ToUpperInvariant(Status[0]) + Status[1..]);
            }
            else if (line is not ("Stopped" or "Started scheduled SDI output")) Log(line);
            CheckFault();
            return;
        }
        if (stopping) return;
        try
        {
            using var doc = JsonDocument.Parse(line[7..]);
            var h = doc.RootElement;
            long Number(string key) => h.TryGetProperty(key, out var value) && value.TryGetInt64(out var n) ? n : 0;
            double Decimal(string key) => h.TryGetProperty(key, out var value) && value.TryGetDouble(out var n) ? n : 0;
            static string Ms(double value) => value.ToString("0.0", CultureInfo.InvariantCulture) + " ms";
            var mode = h.GetProperty("mode").GetString() ?? "";
            long loss;
            if (IsInput)
            {
                var connections = Number("connections");
                // Every receiver opens one connection for pictures and one for sound, on OMT and on NDI.
                Receivers = (int)((connections + 1) / 2);
                Picture = h.GetProperty("signal").GetBoolean() && Number("videoAgeMs") is >= 0 and <= 500;
                Status = !Picture ? "No SDI signal" : Receivers == 0 ? "Sending · no receiver yet" : $"Sending · {Receivers} receiver{(Receivers == 1 ? "" : "s")}";
                if (Picture && Format != mode) Log($"Signal at the input: {mode}, {Number("width")} × {Number("height")}");
                if (Picture) Format = mode;
                loss = Number("videoLost") + Number("audioLostSamples") + Number("errors");
                Figures = [["Pictures", $"{Number("captured")}"], ["Lost pictures", $"{Number("videoLost")}"], ["Lost audio samples", $"{Number("audioLostSamples")}"],
                    ["Errors", $"{Number("errors")}"], ["Encode average", Ms(Decimal("videoAverageMs"))], ["Encode P95", Ms(Decimal("videoP95Ms"))]];
            }
            else
            {
                Picture = Number("sourceAgeMs") is >= 0 and <= 500;
                Status = Picture ? "Playing" : "No source picture · output black";
                Format = mode;
                Incoming = Picture && h.TryGetProperty("incoming", out var arrives) ? ShortFormat(arrives.GetString() ?? "") : "";
                loss = Number("late") + Number("dropped");
                Figures = [["Pictures", $"{Number("receivedVideo")}"], ["Late", $"{Number("late")}"], ["Dropped", $"{Number("dropped")}"],
                    ["Repeated", $"{Number("repeated")}"], FromSdi || Converts ? ["Delay", $"about {Number("delayMs")} ms"] : ["Resyncs", $"{Number("resyncs")}"], ["Silent samples", $"{Number("silentSamples")}"]];
            }
            Phase = "running";
            withoutPicture = Picture ? 0 : withoutPicture + 1;
            RecentLoss = previousLoss >= 0 && loss > previousLoss;
            if (RecentLoss)
            {
                if (Environment.TickCount64 >= lossUntil) lossSum = 0;
                lossSum += loss - previousLoss;
                lossUntil = Environment.TickCount64 + 10000; // shown for 10 s, so that a short loss can be seen
            }
            previousLoss = loss;
            CheckFault();
        }
        catch (Exception ex) when (ex is JsonException or InvalidOperationException or KeyNotFoundException) { Status = "Invalid engine report"; }
    }
}
