using System.Text.Json;

namespace SdiConverter;

/// <summary>One line of the log. Key: the port it is about, "share" for LANshare, or empty. Level: info, warning, error.</summary>
public sealed record LogEntry(string Time, string Key, int Number, string Level, string Text);

/// <summary>All ports of all cards: detection, start/stop of all, network sources, settings. No controls in here.</summary>
public sealed class Converter(ChannelConfiguration configuration)
{
    private readonly SystemLoad load = new();
    private bool batch, cancelBatch, refreshing, closing, polling;
    private int highLoad, ticks;

    public List<Channel> Channels { get; } = [];
    public MeterWindow Meters => configuration.Meters;
    public MeterWindow MatrixWindow => configuration.MatrixWindow;
    /// <summary>The audio devices of Windows; looked up while the window with the matrix is open.</summary>
    public List<AudioDevice> AudioDevices { get; private set; } = [];
    private bool findingAudio;
    public ShareWindow ShareWindow => configuration.Share;
    private LanShare? share;
    public LanShare Share => share ??= new LanShare(configuration.Share, Save, (level, text) => Write("share", 0, level, text));
    public string Message { get; private set; } = "";
    public int MessageId { get; private set; }
    public string Problem { get; private set; } = "";
    public bool Busy => batch || refreshing || closing;
    public bool Refreshing => refreshing;
    public bool Scanned { get; private set; }
    public bool Searching { get; private set; }
    public bool Searched { get; private set; }
    public Dictionary<string, List<string>> Sources { get; } = new() { ["OMT"] = [], ["NDI"] = [] };
    public Dictionary<string, string> SourceErrors { get; } = new() { ["OMT"] = "", ["NDI"] = "" };
    public SystemLoadSample Load { get; private set; } = new("—", "—", "—", "—", "—");
    public bool HighLoad => highLoad >= 5;

    public List<LogEntry> Log { get; } = [];
    public int LogVersion { get; private set; }

    private void Write(Channel? channel, string level, string text) => Write(channel?.Key ?? "", channel is null ? 0 : channel.Device.Index + 1, level, text);

    private void Write(string key, int number, string level, string text)
    {
        Log.Add(new LogEntry(DateTime.Now.ToString("HH:mm:ss"), key, number, level, text));
        if (Log.Count > 400) Log.RemoveRange(0, Log.Count - 400);
        LogVersion++;
    }

    /// <summary>A line about the program itself.</summary>
    public void Note(string level, string text) => Write(null, level, text);

    public void ClearLog() { Log.Clear(); LogVersion++; }

    private void Trouble(string problem)
    {
        if (problem.Length > 0 && problem != Problem) Write(null, "error", problem);
        Problem = problem;
    }

    /// <summary>A short note for the user; the page shows it for a moment without moving anything.</summary>
    public void Say(string text) { Message = text; MessageId++; }

    public async Task RefreshAsync()
    {
        if (Busy) return;
        refreshing = true;
        try { Apply(await SdiDevice.DiscoverAsync()); Trouble(""); }
        catch (Exception ex) { Trouble("Port detection failed: " + ex.Message); }
        finally { refreshing = false; Scanned = true; }
    }

    private void Apply(List<SdiDevice> found)
    {
        var devices = found.Where(d => d.Capture || d.Playback).ToList();
        if (devices.Select(d => d.Key).Distinct().Count() != devices.Count)
            throw new InvalidOperationException("The driver returned ambiguous port identities. Check the card configuration.");
        // Ports that are still there keep their channel (also a running one); a port that has gone stays visible while it is active.
        var suggestedOutput = devices.LastOrDefault(d => d.Playback && d.Busy == 0);
        var added = false;
        foreach (var device in devices)
        {
            if (Channels.Find(c => c.Key == device.Key) is { } known) { known.Update(device); continue; }
            var settings = configuration.Channels.GetValueOrDefault(device.Key) ?? new ChannelSettings
            {
                Direction = !device.Capture || device == suggestedOutput && devices.Count > 1 ? "Output" : "Input",
                Sender = $"SDI {device.Index + 1}"
            };
            var channel = new Channel(device, settings) { StartCheck = CheckStart, HeldBy = HeldBy, PortName = PortName, MatrixOf = key => Channels.Find(c => c.Key == key)?.Settings.Matrix };
            channel.SettingsChanged += () => { TakeSource(channel); foreach (var each in Channels) each.UpdateAudio(); Save(); };
            channel.BecameOutput += () => LetGo(channel);
            channel.HoldingChanged += () => { foreach (var other in Channels) if (other != channel) other.Recheck(); };
            channel.Logged += (level, text) => Write(channel, level, text);
            Channels.Add(channel);
            added = true;
        }
        foreach (var channel in Channels.Where(c => devices.All(d => d.Key != c.Key)).ToList())
        {
            if (channel.Active) channel.Update(null);
            else Channels.Remove(channel);
        }
        Channels.Sort((a, b) => a.Device.Index.CompareTo(b.Device.Index));
        if (added) foreach (var channel in Channels.ToArray()) TakeSource(channel);
    }

    private static string Label(Channel c) => $"SDI {c.Device.Index + 1}";
    private string PortName(string key) => Channels.Find(c => c.Key == key) is { } port ? Label(port) : "a port that is not there";
    private string? HeldBy(Channel port) => Channels.Find(c => c != port && c.Active && c.FromSdi && c.Settings.Source == port.Key) is { } output ? Label(output) : null;

    // A port that an output has as its SDI source is an input, whatever it was before. A running one stays as it is until it has been stopped.
    private void TakeSource(Channel output)
    {
        if (!output.FromSdi || Channels.Find(c => c.Key == output.Settings.Source) is not { IsInput: false, Active: false } source || source == output) return;
        if (source.Set("direction", JsonSerializer.SerializeToElement("Input")) is null) Write(source, "info", $"Is an input now: {Label(output)} has it as its source");
    }
    // The other way round: an input that is made an output is no longer a source.
    private void LetGo(Channel port)
    {
        foreach (var output in Channels.Where(c => c != port && !c.Active && c.FromSdi && c.Settings.Source == port.Key).ToArray())
        {
            output.Set("source", JsonSerializer.SerializeToElement(""));
            Write(output, "info", $"Has no source now: {Label(port)} is an output");
        }
    }
    private Refusal? CheckStart(Channel starting)
    {
        var refusal = Conflict(starting);
        if (refusal is null) TakeSource(starting); // it was running as an output when it was chosen
        return refusal;
    }

    // An SDI input can be opened once: either it sends to the network or one output plays it directly.
    private Refusal? Conflict(Channel starting)
    {
        if (HeldBy(starting) is { } output) return new($"stop {output} first", $"{output} plays this port directly. Stop it first.");
        if (!starting.FromSdi) return NameConflict(starting);
        if (starting.Settings.Source == starting.Key) return new("choose another input", "A port cannot be its own source.");
        if (Channels.Find(c => c.Key == starting.Settings.Source) is not { } source) return new("choose another input", "The SDI input chosen as the source is not there.");
        if (source.Active) return new($"stop {Label(source)} first", $"{Label(source)} is running as {(source.IsInput ? "an input to the network" : "an output")}. Stop it first.");
        return Channels.Find(c => c != starting && c.Active && c.FromSdi && c.Settings.Source == source.Key) is { } other ? new($"stop {Label(other)} first", $"{Label(other)} already plays {Label(source)}.") : null;
    }

    // The engine finds names of other programs on the network; two own ports starting together would not see each other yet.
    private Refusal? NameConflict(Channel starting) => !starting.IsInput ? null
        : Channels.Find(c => c != starting && c.Active && c.IsInput && string.Equals(c.Settings.Sender, starting.Settings.Sender, StringComparison.OrdinalIgnoreCase)) is { } other
            ? new("choose another name", $"{other.Device.Name} already sends under this name.") : null;

    /// <summary>
    /// Starts the search again and waits for its first result. The search process then goes on: sources that appear or go later change the list by themselves.
    /// </summary>
    public async Task FindSourcesAsync()
    {
        if (Searching || closing) return;
        Searching = true;
        StopFinder();
        var settled = new TaskCompletionSource<string>();
        try
        {
            StartFinder(settled);
            var problem = await settled.Task.WaitAsync(TimeSpan.FromSeconds(15));
            SourceErrors["OMT"] = problem;
            if (problem.Length > 0) Write(null, "warning", "Source search: " + problem);
            if (SourceErrors["NDI"].Length > 0) Write(null, "warning", "NDI search: " + SourceErrors["NDI"]);
        }
        catch (Exception ex) { SourceErrors["OMT"] = ex.Message; Write(null, "warning", "Source search: " + ex.Message); }
        finally { Searching = false; Searched = true; }
        Write(null, "info", $"Sources found: {Sources["OMT"].Count} OMT, {Sources["NDI"].Count} NDI");
    }

    private EngineProcess? finder;

    private void StartFinder(TaskCompletionSource<string>? settled)
    {
        var context = SynchronizationContext.Current!;
        var run = new EngineProcess("--watch-sources");
        var message = "";
        run.Line += line => context.Post(_ =>
        {
            if (finder != run) return;
            if (!line.StartsWith("Sources=", StringComparison.Ordinal)) { message = line; return; }
            using var document = JsonDocument.Parse(line[8..]);
            var state = document.RootElement;
            var done = state.GetProperty("settled").GetBoolean();
            // The first search fills the list as it finds; a repeated one leaves the old list until it is complete.
            if (!done && (Searched || !Searching)) return;
            foreach (var kind in new[] { "OMT", "NDI" })
                Sources[kind] = state.GetProperty(kind).EnumerateArray().Select(x => x.GetString() ?? "").Where(x => x.Length > 0)
                    .Distinct().OrderBy(x => x, StringComparer.OrdinalIgnoreCase).ToList();
            SourceErrors["NDI"] = state.GetProperty("ndiError").GetString() ?? "";
            if (done) settled?.TrySetResult("");
        }, null);
        run.Exited += code => context.Post(_ =>
        {
            run.Dispose();
            if (finder != run) return;
            finder = null; // TickAsync starts it again
            settled?.TrySetResult(message.Length > 0 ? message : $"ended by itself (exit code {code})");
        }, null);
        finder = run;
        try { run.Start(); }
        catch { finder = null; run.Dispose(); throw; }
    }

    private void StopFinder()
    {
        var run = finder;
        finder = null;
        run?.RequestStop(); // it also ends when this program is gone
    }

    public async Task FindAudioAsync()
    {
        if (findingAudio || closing) return;
        findingAudio = true;
        try { AudioDevices = await AudioDevice.DiscoverAsync(); }
        catch (Exception ex) { Say("Audio devices: " + ex.Message); }
        finally { findingAudio = false; }
    }

    public async Task StartAllAsync()
    {
        // An input that an output is to play directly is left to that output.
        bool Given(Channel c) => Channels.Any(o => o != c && o.FromSdi && !o.Missing && !o.InUse && o.Settings.Source == c.Key);
        bool Ready(Channel c) => (c.IsInput ? c.Settings.Sender : c.Settings.Source).Length > 0 && !Given(c);
        static string Names(IEnumerable<Channel> channels) => string.Join(", ", channels.Select(c => $"SDI {c.Device.Index + 1}"));
        await StartAsync(Ready);
        var open = Names(Channels.Where(c => !c.Active && !c.Missing && !c.InUse && !Ready(c) && !Given(c)));
        var inUse = Names(Channels.Where(c => c.InUse && c.Holder is null));
        string[] notes = [open.Length > 0 ? "No source or name yet: " + open : "", inUse.Length > 0 ? "In use by another program: " + inUse : ""];
        if (open.Length + inUse.Length > 0) Say(string.Join(" · ", notes.Where(n => n.Length > 0)));
    }
    public Task StartMarkedAsync() => StartAsync(c => c.Settings.AutoStart);

    private async Task StartAsync(Func<Channel, bool> which)
    {
        if (Busy) return;
        batch = true; cancelBatch = false;
        try
        {
            // One after the other; running channels remain independent.
            foreach (var channel in Channels.ToArray())
            {
                if (closing || cancelBatch) break;
                if (!channel.Active && !channel.Missing && !channel.InUse && which(channel)) await channel.StartAsync();
            }
        }
        finally { batch = false; }
    }

    public async Task StopAllAsync()
    {
        if (cancelBatch) return;
        cancelBatch = true;
        try
        {
            while (batch) await Task.Delay(25);
            await Task.WhenAll(Channels.ToArray().Select(c => c.StopAsync()));
        }
        finally { cancelBatch = false; }
    }

    /// <summary>Stops everything for the end of the program. Returns false when a channel could not be stopped.</summary>
    public async Task<bool> CloseAsync()
    {
        closing = true;
        while (batch || refreshing) await Task.Delay(25);
        await StopAllAsync();
        if (Channels.Any(c => c.Active)) { closing = false; return false; }
        StopFinder();
        await Share.StopAsync(remember: false);
        Save();
        return true;
    }

    /// <summary>Once a second. Every third time the driver is asked again, so ports taken or released by other programs show up by themselves.</summary>
    public async Task TickAsync()
    {
        Load = load.Read(null);
        highLoad = load.LastCpuPercent >= 85 ? highLoad + 1 : 0;
        foreach (var channel in Channels) channel.Tick();
        if (finder is null && Searched && !Searching && !closing && ticks % 10 == 9)
            try { StartFinder(null); } catch (Exception) { } // the list stays as it was; the next try follows
        if (++ticks % 3 != 0 || polling || Busy || !Scanned || Channels.Any(c => c.Transitioning)) return;
        polling = true;
        try
        {
            var found = await SdiDevice.DiscoverAsync();
            if (!Busy) { Apply(found); Trouble(""); }
        }
        catch (Exception ex) { Trouble("Port detection failed: " + ex.Message); }
        finally { polling = false; }
    }

    public void Save()
    {
        foreach (var channel in Channels) configuration.Channels[channel.Key] = channel.Settings;
        try { configuration.Save(); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { Say("Could not save settings: " + ex.Message); Write(null, "error", Message); }
    }
}
