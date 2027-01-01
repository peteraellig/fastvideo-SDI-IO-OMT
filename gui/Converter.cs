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
        foreach (var device in devices)
        {
            if (Channels.Find(c => c.Key == device.Key) is { } known) { known.Update(device); continue; }
            var settings = configuration.Channels.GetValueOrDefault(device.Key) ?? new ChannelSettings
            {
                Direction = !device.Capture || device == suggestedOutput && devices.Count > 1 ? "Output" : "Input",
                Sender = $"SDI {device.Index + 1}"
            };
            var channel = new Channel(device, settings) { StartCheck = NameConflict };
            channel.SettingsChanged += Save;
            channel.Logged += (level, text) => Write(channel, level, text);
            Channels.Add(channel);
        }
        foreach (var channel in Channels.Where(c => devices.All(d => d.Key != c.Key)).ToList())
        {
            if (channel.Active) channel.Update(null);
            else Channels.Remove(channel);
        }
        Channels.Sort((a, b) => a.Device.Index.CompareTo(b.Device.Index));
    }

    // The engine finds names of other programs on the network; two own ports starting together would not see each other yet.
    private string? NameConflict(Channel starting) => !starting.IsInput ? null
        : Channels.Find(c => c != starting && c.Active && c.IsInput && string.Equals(c.Settings.Sender, starting.Settings.Sender, StringComparison.OrdinalIgnoreCase)) is { } other
            ? $"{other.Device.Name} already sends under this name." : null;

    public async Task FindSourcesAsync()
    {
        if (Searching || closing) return;
        Searching = true;
        try { await Task.WhenAll(Find("OMT", "--sources"), Find("NDI", "--ndi-sources")); }
        finally { Searching = false; Searched = true; }
        Write(null, "info", $"Sources found: {Sources["OMT"].Count} OMT, {Sources["NDI"].Count} NDI");

        async Task Find(string kind, string command)
        {
            try
            {
                using var doc = JsonDocument.Parse(await EngineProcess.QueryAsync(command));
                Sources[kind] = doc.RootElement.EnumerateArray().Select(x => x.GetString() ?? "").Where(x => x.Length > 0)
                    .Distinct().OrderBy(x => x, StringComparer.OrdinalIgnoreCase).ToList();
                SourceErrors[kind] = "";
            }
            catch (Exception ex) { Sources[kind] = []; SourceErrors[kind] = ex.Message; Write(null, "warning", $"{kind} search: {ex.Message}"); }
        }
    }

    public async Task StartAllAsync()
    {
        static bool Ready(Channel c) => (c.IsInput ? c.Settings.Sender : c.Settings.Source).Length > 0;
        static string Names(IEnumerable<Channel> channels) => string.Join(", ", channels.Select(c => $"SDI {c.Device.Index + 1}"));
        await StartAsync(Ready);
        var open = Names(Channels.Where(c => !c.Active && !c.Missing && !c.InUse && !Ready(c)));
        var inUse = Names(Channels.Where(c => c.InUse));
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
