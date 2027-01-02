using System.Text.Json;
using System.Text.Json.Serialization;

namespace SdiConverter;

/// <summary>One SDI port as the driver reports it. Busy: bit 1 capture, bit 2 playback, bit 4 serial port; null = unknown.</summary>
public sealed record SdiDevice(int Index, string Key, string Name, bool Capture, bool Playback, long? Busy)
{
    public string Model { get; init; } = "";
    public long Group { get; init; }
    public int SubDevice { get; init; }
    public int SubDevices { get; init; }
    public string Duplex { get; init; } = "unknown";
    public string Inputs { get; init; } = "";
    public string Outputs { get; init; } = "";

    public static async Task<List<SdiDevice>> DiscoverAsync() => Parse(await EngineProcess.QueryAsync("--list"));

    public static List<SdiDevice> Parse(string json)
    {
        using var doc = JsonDocument.Parse(json);
        return doc.RootElement.EnumerateArray().Select(d => new SdiDevice(
            d.GetProperty("index").GetInt32(), d.GetProperty("key").GetString()!, d.GetProperty("name").GetString()!,
            d.GetProperty("capture").GetBoolean(), d.GetProperty("playback").GetBoolean(),
            d.GetProperty("busy").ValueKind == JsonValueKind.Number ? d.GetProperty("busy").GetInt64() : null)
        {
            Model = d.TryGetProperty("model", out var model) ? model.GetString() ?? "" : "",
            Group = d.TryGetProperty("group", out var group) ? group.GetInt64() : 0,
            SubDevice = d.TryGetProperty("subDevice", out var sub) ? sub.GetInt32() : 0,
            SubDevices = d.TryGetProperty("subDevices", out var count) ? count.GetInt32() : 0,
            Duplex = d.TryGetProperty("duplex", out var duplex) ? duplex.GetString() ?? "unknown" : "unknown",
            Inputs = Join(d, "inputs"),
            Outputs = Join(d, "outputs"),
        }).ToList();
    }

    private static string Join(JsonElement device, string name) =>
        device.TryGetProperty(name, out var list) ? string.Join(", ", list.EnumerateArray().Select(x => x.GetString())) : "";
}

public sealed class ChannelSettings
{
    public static readonly string[] Outputs = ["OMT", "NDI", "OMT + NDI"];
    /// <summary>SDI = an input of this computer goes straight to the output, through the standards converter. Its Source is the key of the port.</summary>
    public static readonly string[] Kinds = ["OMT", "NDI", "SDI"];
    public const string AsSource = "As the source";
    /// <summary>Output formats by the names the driver gives them; a port that lacks the chosen one says so at the start.</summary>
    public static readonly string[] OutputFormats = [AsSource, "625i50 PAL", "525i59.94 NTSC", "720p50", "720p59.94", "720p60", "1080i50", "1080i59.94", "1080i60",
        "1080p23.98", "1080p24", "1080p25", "1080p29.97", "1080p30", "1080p50", "1080p59.94", "1080p60",
        "2160p23.98", "2160p24", "2160p25", "2160p29.97", "2160p30", "2160p50", "2160p59.94", "2160p60"];
    public static readonly string[] Motions = ["Smooth", "Fast"];
    public static readonly string[] Fits = ["Bars", "Crop", "Stretch"];
    public static readonly string[] Qualities = ["High", "Normal", "Low"];
    public static readonly string[] Duplicates = ["Abort", "Add a number", "Retry until free", "Retry 10 minutes"];
    public static readonly string[] Audios = ["Group 1", "Group 2", "Group 3", "Group 4", "8 channels", "16 channels",
        "Stereo 1&2", "Stereo 3&4", "Stereo 5&6", "Stereo 7&8", .. Enumerable.Range(1, 16).Select(n => $"Mono {n}"), UseMatrix, "Off"];
    /// <summary>Only for an output: the audio matrix decides.</summary>
    public const string UseMatrix = "Matrix";

    public string Direction { get; set; } = "Input";
    public string Sender { get; set; } = "";
    public string Output { get; set; } = "OMT";
    public string SourceKind { get; set; } = "OMT";
    public string Source { get; set; } = "";
    public string Quality { get; set; } = "Normal";
    public string Audio { get; set; } = "Stereo 1&2";
    public AudioMatrix Matrix { get; set; } = new();
    /// <summary>The matrix decides which sound goes out. From SDI that is a choice of its own, so the choice for a network source stays.</summary>
    [JsonIgnore] public bool Mixes => Direction == "Output" && (SourceKind == "SDI" ? !Matrix.Unchanged : Audio == UseMatrix);
    public string Duplicate { get; set; } = "Abort";
    public int Buffer { get; set; } = 3;
    /// <summary>The standards converter: output format, how 50 becomes 60 and back (new pictures, or repeat and leave out), and 4:3 against 16:9.</summary>
    public string OutputFormat { get; set; } = AsSource;
    public string Motion { get; set; } = "Smooth";
    public string Fit { get; set; } = "Bars";
    /// <summary>false = NDI audio unchanged in both directions (default); true = NDI reference level (x10 send, x0.1 receive).</summary>
    public bool NdiReferenceLevel { get; set; }
    public bool AutoRestart { get; set; } = true;
    public bool AutoStart { get; set; }

    /// <summary>
    /// Which of the arriving channels (from 0) go on: on an input the SDI channels that are sent, on an output the channels of the source
    /// that are put on SDI. The same rules as in the engine (src/capture.h, src/playout.h).
    /// </summary>
    [JsonIgnore]
    public int[] PassedOn
    {
        get
        {
            if (Mixes) return [.. Matrix.Map.Where(m => m[0] == 's').Select(m => int.Parse(m[1..]) - 1).Distinct().Order()];
            if (Direction == "Output" && SourceKind == "SDI") return [.. Enumerable.Range(0, 16)]; // from SDI to SDI always all
            if (Audio == "Off") return [];
            var number = Audio[^1] - '1';
            var (first, count) = Audio switch
            {
                "8 channels" => (0, 8),
                "16 channels" => (0, 16),
                _ when Audio.StartsWith("Group") => (number * 4, 4),
                _ when Audio.StartsWith("Mono") => (int.Parse(Audio[5..]) - 1, 1),
                _ => (number - 1, 2)
            };
            return Direction == "Input" ? [.. Enumerable.Range(first, count)] : [.. Enumerable.Range(0, Math.Max(count, 2))];
        }
    }

    /// <summary>Values from a hand-edited or older file that the engine would reject fall back to the defaults.</summary>
    public void Normalize()
    {
        static string One(string[] allowed, string? value, string fallback) => value is not null && allowed.Contains(value) ? value : fallback;
        Direction = One(["Input", "Output"], Direction, "Input");
        Output = One(Outputs, Output, "OMT");
        SourceKind = One(Kinds, SourceKind, "OMT");
        Quality = One(Qualities, Quality, "Normal");
        Audio = One(Audios, Audio, "Stereo 1&2");
        if (Direction == "Input" && Audio == UseMatrix) Audio = "Stereo 1&2";
        (Matrix ??= new()).Normalize();
        Duplicate = One(Duplicates, Duplicate, "Abort");
        OutputFormat = One(OutputFormats, OutputFormat, AsSource);
        Motion = One(Motions, Motion, "Smooth");
        Fit = One(Fits, Fit, "Bars");
        Buffer = Math.Clamp(Buffer, 2, 8);
        Sender = (Sender ?? "").Trim();
        Source = (Source ?? "").Trim();
    }
}

/// <summary>The floating window with the audio meters. Width 0 = not placed yet.</summary>
public sealed class MeterWindow
{
    public bool Open { get; set; }
    public bool OnTop { get; set; } = true;
    public int Left { get; set; }
    public int Top { get; set; }
    public int Width { get; set; }
    public int Height { get; set; }
}

/// <summary>LANshare: on = it starts with the program. Its other settings are its own. Left and Top: the place of its window, 0/0 = not placed yet.</summary>
public sealed class ShareWindow
{
    public bool On { get; set; }
    public int Left { get; set; }
    public int Top { get; set; }
}

public sealed class ChannelConfiguration
{
    public Dictionary<string, ChannelSettings> Channels { get; set; } = new();
    public MeterWindow Meters { get; set; } = new();
    /// <summary>The place of the window with the audio matrix.</summary>
    public MeterWindow MatrixWindow { get; set; } = new();
    public ShareWindow Share { get; set; } = new();
    public static string Folder => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "SDI Converter 2");
    [JsonIgnore] public string StoragePath { get; set; } = Path.Combine(Folder, "channels.json");

    public static ChannelConfiguration Load(string? path = null)
    {
        var file = path ?? new ChannelConfiguration().StoragePath;
        ChannelConfiguration value;
        try { value = JsonSerializer.Deserialize<ChannelConfiguration>(File.ReadAllText(file)) ?? new(); }
        catch (JsonException)
        {
            // Unreadable: keep a copy, because the next save writes a new file over it.
            try { File.Copy(file, file + ".bad", true); } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { }
            value = new();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { value = new(); }
        value.StoragePath = file;
        value.Meters ??= new();
        value.MatrixWindow ??= new();
        value.Share ??= new();
        value.Channels = (value.Channels ?? new()).Where(c => c.Value is not null).ToDictionary(c => c.Key, c => c.Value);
        foreach (var channel in value.Channels.Values) channel.Normalize();
        return value;
    }

    public void Save()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(StoragePath)!);
        File.WriteAllText(StoragePath + ".tmp", JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        File.Move(StoragePath + ".tmp", StoragePath, true);
    }
}
