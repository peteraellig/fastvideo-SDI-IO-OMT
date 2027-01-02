using System.Globalization;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;

namespace SdiConverter;

/// <summary>A Windows audio device as the engine lists it (--audio-devices).</summary>
public sealed record AudioDevice(string Id, string Name, bool Input, int Channels)
{
    public static async Task<List<AudioDevice>> DiscoverAsync() =>
        JsonSerializer.Deserialize<List<AudioDevice>>(await EngineProcess.QueryAsync("--audio-devices"), new JsonSerializerOptions(JsonSerializerDefaults.Web)) ?? [];
}

/// <summary>A device that a port uses. The name is kept for the time when the device is not there. Delay in ms on top of that of the picture.</summary>
public sealed class DeviceUse
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public int Channels { get; set; } = 2;
    public int Delay { get; set; }

    [JsonIgnore] public bool Valid => Id.Length > 0 && !Id.Any(c => c is ';' or '@' or '"' || c <= ' ' || c > '~');
    public void Normalize()
    {
        Id ??= ""; Name = string.IsNullOrWhiteSpace(Name) ? Id : Name;
        Channels = Math.Clamp(Channels, 1, 16); Delay = Math.Clamp(Delay, -200, 500);
    }
}

/// <summary>What an engine says about a device. State as in src/audio_desk.h; Levels: peak of each channel, 1 = full scale.</summary>
public sealed record DeviceReport(int State, int Channels, int Ppm, int DelayMs, float[] Levels)
{
    public const int Missing = 3, Denied = 4, Failed = 5;
    public bool Broken => State >= Missing;
}

/// <summary>
/// The audio matrix of a port. As an output: which channel of the source or of a Windows audio device goes on which SDI channel. As an input:
/// the copy for a Windows audio device. Changes reach a running engine at once.
/// </summary>
public sealed partial class AudioMatrix
{
    /// <summary>From SDI to SDI every channel goes on as it comes; the matrix is kept for later.</summary>
    public bool Unchanged { get; set; } = true;
    /// <summary>The devices a, b, c ... in this order.</summary>
    public List<DeviceUse> Inputs { get; set; } = [];
    /// <summary>For the SDI channels 1 to 16: "s1" = channel 1 of the source, "a2" = channel 2 of device a, "-" = silence.</summary>
    public List<string> Map { get; set; } = [];
    public bool Send { get; set; }
    public DeviceUse? Target { get; set; }
    /// <summary>For the channels of the target: the SDI channel from 1, 0 = silence.</summary>
    public List<int> OutMap { get; set; } = [];

    [GeneratedRegex("^[sa-h]([1-9]|1[0-6])$")] private static partial Regex From();

    public void Normalize()
    {
        Inputs = (Inputs ?? []).Where(d => d is { Valid: true }).DistinctBy(d => d.Id).Take(8).ToList();
        Inputs.ForEach(d => d.Normalize());
        if (Target is { Valid: false }) Target = null;
        Target?.Normalize();
        // never touched: one to one
        Map = Map is null or { Count: 0 } ? [.. Enumerable.Range(1, 16).Select(n => $"s{n}")]
            : [.. Map.Concat(Enumerable.Repeat("-", 16)).Take(16).Select(m => m is not null && From().IsMatch(m) && (m[0] == 's' || m[0] - 'a' < Inputs.Count) ? m : "-")];
        OutMap = OutMap is null or { Count: 0 } ? [.. Enumerable.Range(1, 16)] : [.. OutMap.Concat(Enumerable.Repeat(0, 16)).Take(16).Select(n => n is >= 1 and <= 16 ? n : 0)];
    }

    private static string Use(DeviceUse device) => device.Id + "@" + device.Delay.ToString(CultureInfo.InvariantCulture);
    public string SourceText() => string.Concat(Inputs.Select(d => $"in={Use(d)};")) + "map=" + string.Join(",", Map);
    public string CopyText() => Send && Target is not null ? $"out={Use(Target)};outmap=" + string.Join(",", OutMap.Select(n => n == 0 ? "-" : n.ToString(CultureInfo.InvariantCulture))) : "";
}
