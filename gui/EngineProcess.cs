using System.Diagnostics;
using System.Text;

namespace SdiConverter;

/// <summary>One run of sdi_converter_engine.exe: lines arrive on any thread, "stop" is sent on stdin.</summary>
public sealed class EngineProcess : IDisposable
{
    public static readonly string EnginePath = Path.Combine(AppContext.BaseDirectory, "sdi_converter_engine.exe");

    private readonly Process process;
    public event Action<string>? Line;
    public event Action<int>? Exited;
    public Process Process => process;

    public EngineProcess(params string[] args)
    {
        if (!File.Exists(EnginePath)) throw new FileNotFoundException("The engine is missing from the application folder.", EnginePath);
        var start = new ProcessStartInfo(EnginePath)
        {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            StandardInputEncoding = new UTF8Encoding(false),
            WorkingDirectory = AppContext.BaseDirectory,
        };
        foreach (var arg in args) start.ArgumentList.Add(arg);
        process = new Process { StartInfo = start, EnableRaisingEvents = true };
        process.OutputDataReceived += (_, e) => { if (e.Data is not null) Line?.Invoke(e.Data); };
        process.ErrorDataReceived += (_, e) => { if (!string.IsNullOrWhiteSpace(e.Data)) Line?.Invoke("Error: " + e.Data); };
    }

    /// <summary>Before Start: where the engine leaves its small live pictures.</summary>
    public void ShowIn(PreviewMemory preview) => process.StartInfo.Environment["SDI_PREVIEW"] = preview.Name;

    public void Start()
    {
        // Subscribe before starting: failures may exit immediately.
        process.Exited += (_, _) => { process.WaitForExit(); Exited?.Invoke(process.ExitCode); };
        process.Start();
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();
    }

    /// <summary>Asks the engine to stop; the owner hears about the end through Exited.</summary>
    public void RequestStop()
    {
        try { process.StandardInput.WriteLine("stop"); process.StandardInput.Flush(); }
        catch (Exception ex) when (ex is IOException or InvalidOperationException) { }
    }

    /// <summary>Another audio matrix for the running engine.</summary>
    public void SendAudio(string text)
    {
        try { process.StandardInput.WriteLine("audio " + text); process.StandardInput.Flush(); }
        catch (Exception ex) when (ex is IOException or InvalidOperationException) { }
    }

    public void Kill()
    {
        try { process.Kill(true); }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception) { }
    }

    /// <summary>Runs a short query command and returns its output.</summary>
    public static async Task<string> QueryAsync(params string[] args)
    {
        using var engine = new EngineProcess(args);
        var text = new StringBuilder();
        var errors = new StringBuilder();
        engine.process.OutputDataReceived += (_, e) => { if (e.Data is not null) lock (text) text.AppendLine(e.Data); };
        engine.process.ErrorDataReceived += (_, e) => { if (e.Data is not null) lock (errors) errors.AppendLine(e.Data); };
        engine.process.Start();
        engine.process.BeginOutputReadLine();
        engine.process.BeginErrorReadLine();
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(15));
        try { await engine.process.WaitForExitAsync(timeout.Token); }
        catch (OperationCanceledException)
        {
            try { engine.process.Kill(true); } catch (InvalidOperationException) { }
            await engine.process.WaitForExitAsync();
            throw new TimeoutException("Engine query timed out.");
        }
        engine.process.WaitForExit();
        if (engine.process.ExitCode != 0) throw new InvalidOperationException(errors.ToString().Trim());
        return text.ToString();
    }

    public void Dispose() => process.Dispose();
}
