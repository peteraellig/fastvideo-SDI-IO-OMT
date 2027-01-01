using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace SdiConverter;

/// <summary>
/// LANshare (Z:\Projects\OMT-Lanshare): shows the OMT and NDI sources of the network in the browser of an iPad. It is a program of its own,
/// run here without its window: fvb.exe --child reports "Status={json}" on stdout and ends with "stop" or when this program is gone.
/// The SDI ports do not depend on it. Its settings are its own (%LOCALAPPDATA%\FastVideoBrowser2), shared with the separately installed LANshare.
/// </summary>
public sealed class LanShare(ShareWindow settings, Action save, Action<string, string> log)
{
    internal static string Folder = Path.Combine(AppContext.BaseDirectory, "lanshare", "bin");
    private static string Server => Path.Combine(Folder, "fvb.exe");
    private static string Media => Path.Combine(Folder, "fvb-media.exe");

    private Process? process;
    private TaskCompletionSource? ended;
    private string lastLine = "";
    private bool ranBefore, closing;
    private int pause;      // seconds before the next start after a crash
    private long onSince;

    /// <summary>checking, unavailable, off, starting, on, stopping or error.</summary>
    public string Phase { get; private set; } = "checking";
    public string Problem { get; private set; } = "";
    /// <summary>The graphics card that encodes, or empty.</summary>
    public string Gpu { get; private set; } = "";
    public int Port { get; private set; }
    public string[] Addresses { get; private set; } = [];
    public bool Firewall { get; private set; }
    public bool Access { get; private set; }
    public int Viewers { get; private set; }
    public bool Running => process is not null;
    /// <summary>Counts the starts, so that the window knows when to load the settings page again.</summary>
    public int Run { get; private set; }

    /// <summary>At the start of the program: is there a video encoder? Then LANshare starts if it was on the last time.</summary>
    public async Task CheckAsync()
    {
        if (!File.Exists(Server) || !File.Exists(Media)) { Unavailable("LANshare is not part of this installation."); return; }
        try
        {
            using var check = new Process { StartInfo = Command(Media, "--check-gpu") };
            check.Start();
            check.StandardInput.Close();
            var output = check.StandardOutput.ReadToEndAsync();
            var errors = check.StandardError.ReadToEndAsync();
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(20));
            try { await check.WaitForExitAsync(timeout.Token); }
            catch (OperationCanceledException) { check.Kill(true); throw new TimeoutException("the graphics card did not answer"); }
            if (check.ExitCode == 0) Gpu = (await output).Trim();
            else
            {
                var text = await errors;
                var at = text.LastIndexOf("MEDIA_ERROR ", StringComparison.Ordinal);
                throw new InvalidOperationException(at >= 0 ? text[(at + 12)..].Trim() : $"exit code {check.ExitCode}");
            }
        }
        catch (Exception ex) { Unavailable($"LANshare needs an NVIDIA graphics card or Intel Quick Sync ({ex.Message})."); return; }
        Phase = "off";
        if (settings.On && !closing) Launch();
    }

    private void Unavailable(string reason)
    {
        Phase = "unavailable"; Problem = reason;
        log(settings.On ? "warning" : "info", reason);
    }

    private static ProcessStartInfo Command(string file, string argument) => new(file, argument)
    {
        UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Folder,
        RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
        StandardInputEncoding = new UTF8Encoding(false), StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
    };

    public void Start()
    {
        if (process is not null || Phase is "checking" or "unavailable" || closing) return;
        settings.On = true; save();
        ranBefore = false; pause = 0;
        Launch();
    }

    private void Launch()
    {
        Phase = "starting"; Problem = ""; lastLine = "";
        var context = SynchronizationContext.Current!;
        var run = new Process { StartInfo = Command(Server, "--child"), EnableRaisingEvents = true };
        run.OutputDataReceived += (_, e) => { if (e.Data is { } line) context.Post(_ => { if (process == run) OnStatus(line); }, null); };
        run.ErrorDataReceived += (_, e) => { if (!string.IsNullOrWhiteSpace(e.Data)) context.Post(_ => { if (process == run) OnLog(e.Data); }, null); };
        run.Exited += (_, _) => { run.WaitForExit(); var code = run.ExitCode; context.Post(_ => OnEnd(run, code), null); };
        process = run; ended = new TaskCompletionSource();
        try { run.Start(); run.BeginOutputReadLine(); run.BeginErrorReadLine(); }
        catch (Exception ex) { lastLine = ex.Message; OnEnd(run, -1); }
    }

    private void OnStatus(string line)
    {
        if (!line.StartsWith("Status=", StringComparison.Ordinal)) return;
        using var document = JsonDocument.Parse(line[7..]);
        var state = document.RootElement;
        Port = state.GetProperty("port").GetInt32();
        Addresses = [.. state.GetProperty("addresses").EnumerateArray().Select(a => a.GetString()!)];
        Firewall = state.GetProperty("firewall").GetBoolean();
        Access = state.GetProperty("access").GetBoolean();
        Viewers = state.GetProperty("viewers").GetInt32();
        if (Phase != "starting") return;
        Phase = "on"; Problem = ""; ranBefore = true; onSince = Environment.TickCount64; Run++;
        log("info", "On, in the browser: " + Addresses.FirstOrDefault());
        if (!Firewall) log("warning", $"The Windows firewall has no rule for port {Port} yet: other devices do not get through. Open it in the LANshare window.");
    }

    // The lines of its log file without the date. Its addresses are announced here once, not one line for each.
    private void OnLog(string line)
    {
        if (line.Length > 20 && line[4] == '/' && line[7] == '/' && line[19] == ' ') line = line[20..];
        if (line.StartsWith("On the iPad open") || line.StartsWith("Setup on this PC") || line.StartsWith("FastVideo OMT LANshare ") || line == "Stopped.") return;
        // Everyday lines say nothing about the reason of an end.
        if (!line.StartsWith("Viewer ") && !line.Contains(": GPU ")) lastLine = line;
        if (Phase == "on") log(line.Contains("MEDIA_ERROR ") ? "warning" : "info", line.Replace("MEDIA_ERROR ", ""));
    }

    private async void OnEnd(Process run, int code)
    {
        if (process != run) return;
        process = null; run.Dispose();
        Viewers = 0; Addresses = [];
        // Whoever waits for the end goes on at once and may start it again: the state is complete before.
        var waiting = ended!;
        if (Phase == "stopping" || closing) { Phase = "off"; log("info", "Off"); waiting.TrySetResult(); return; }
        var problem = lastLine.Contains("is in use") ? InUse() : $"LANshare ended by itself (exit code {code}{(lastLine.Length > 0 ? ", last message: " + lastLine : "")}).";
        // What ran before comes back by itself; a start that fails at once waits for the user.
        if (Problem != problem) log("error", problem + (ranBefore ? " It starts again by itself." : ""));
        Problem = problem;
        if (!ranBefore) { Phase = "error"; waiting.TrySetResult(); return; }
        if (Environment.TickCount64 - onSince > 60000) pause = 0;
        pause = Math.Min(60, Math.Max(2, pause * 2));
        Phase = "starting";
        waiting.TrySetResult();
        var number = Run;
        await Task.Delay(pause * 1000);
        if (Phase == "starting" && process is null && settings.On && !closing && number == Run) { Launch(); Problem = problem; }
    }

    private string InUse()
    {
        var separate = Process.GetProcessesByName("fvb");
        foreach (var other in separate) other.Dispose();
        return separate.Length > 0 ? "FastVideo OMT LANshare is already open as a program of its own. Close it there, then switch it on here."
            : $"LANshare cannot start: {lastLine}";
    }

    /// <summary>Switches it off. `remember` = false at the end of the program: then it is on again at the next start.</summary>
    public async Task StopAsync(bool remember = true)
    {
        if (remember) { settings.On = false; save(); } else closing = true;
        if (process is not { } run) { if (Phase is "starting" or "error") { Phase = "off"; Problem = ""; } return; }
        Phase = "stopping"; Problem = "";
        try { run.StandardInput.WriteLine("stop"); run.StandardInput.Flush(); }
        catch (Exception ex) when (ex is IOException or InvalidOperationException) { }
        var end = ended!.Task;
        if (await Task.WhenAny(end, Task.Delay(4000)) == end) return;
        try { run.Kill(true); } catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
        await end;
    }
}
