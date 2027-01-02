using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace SdiConverter;

/// <summary>
/// fastvideo-update.exe (Z:\Projects\fastvideo_updater) looks for a newer version and asks in a window of its own. It reports "Update={json}" on
/// stdout, "show" opens its window, and it ends with this program. Without the file there are simply no update notes.
/// </summary>
public sealed class Updater(Action<string, string> log, Action leave)
{
    internal static string Executable = Path.Combine(AppContext.BaseDirectory, "fastvideo-update.exe");
    private Process? process;

    /// <summary>The newer version, or empty.</summary>
    public string Version { get; private set; } = "";

    public void Start()
    {
        if (process is not null || !File.Exists(Executable)) return;
        var context = SynchronizationContext.Current!;
        var start = new ProcessStartInfo(Executable)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
        };
        string[] arguments = ["-program", "io-sdi-omt", "-name", AppInfo.Name, "-version", AppInfo.Version, "-file", "https://fastvideo.ch/updates/io-sdi-omt/windows/update.json",
            "-note", "All SDI ports and LANshare stop while the setup runs.", "-icon", Environment.ProcessPath ?? "", "-config", Path.Combine(ChannelConfiguration.Folder, "update.json")];
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        var run = new Process { StartInfo = start };
        run.OutputDataReceived += (_, e) => { if (e.Data is { } line) context.Post(_ => OnLine(line), null); };
        run.ErrorDataReceived += (_, e) => { if (!string.IsNullOrWhiteSpace(e.Data)) context.Post(_ => log("info", "Update: " + e.Data), null); };
        try { run.Start(); run.BeginOutputReadLine(); run.BeginErrorReadLine(); process = run; }
        catch (Exception ex) { log("info", "Update: " + ex.Message); }
    }

    private void OnLine(string line)
    {
        if (!line.StartsWith("Update=", StringComparison.Ordinal)) return;
        using var document = JsonDocument.Parse(line[7..]);
        var state = document.RootElement;
        Version = state.GetProperty("available").GetBoolean() ? state.GetProperty("version").GetString() ?? "" : "";
        if (state.GetProperty("phase").GetString() == "leaving") leave();
    }

    public void Show() => Tell("show");
    /// <summary>After an update it ends by itself a moment later; it also ends when this program is gone.</summary>
    public void Stop() => Tell("stop");

    private void Tell(string line)
    {
        try { process?.StandardInput.WriteLine(line); process?.StandardInput.Flush(); }
        catch (Exception ex) when (ex is IOException or InvalidOperationException) { }
    }
}
