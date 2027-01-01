using System.IO.MemoryMappedFiles;
using System.Text.Json;

// Hardware-free process fixture. Never distributed with the application.
Console.OutputEncoding = new System.Text.UTF8Encoding(false);
var scenario = Environment.GetEnvironmentVariable("SDI_TEST_CASE") ?? "";
if (args[0] == "--list")
{
    if (scenario == "slow") await Task.Delay(400);
    var devices = Enumerable.Range(0, scenario == "eight" ? 8 : 4).Select(i => new
    {
        index = scenario == "reorder" ? 3 - i : i, key = "fixture-" + i, name = $"Simulated SDI ({i + 1})",
        capture = true, playback = scenario != "inputonly" || i > 0, model = "Simulated Duo 2", group = 100 + i / 4, subDevice = i % 4, subDevices = 4, duplex = "half",
        inputs = new[] { "SDI" }, outputs = new[] { "SDI" },
        busy = scenario == "busy" || scenario == "onebusy" && i == 2 ? 1 : 0
    });
    Console.WriteLine(JsonSerializer.Serialize(scenario == "removed" ? devices.Take(0) : scenario == "lost" ? devices.Skip(1) : devices)); return;
}
if (args[0] == "--sources") { Console.WriteLine("[\"TEST (source)\",\"STUDIO (Küche)\"]"); return; }
if (args[0] == "--ndi-sources") { Console.WriteLine("[\"VMIX-PC (vMix - Output 1)\"]"); return; }
// LANshare: the test script puts this program as fvb.exe and fvb-media.exe into lanshare\bin.
if (args[0] == "--check-gpu")
{
    if (scenario != "nogpu") { Console.WriteLine("Simulated RTX"); return; }
    Console.Error.WriteLine("OMT some other line\nMEDIA_ERROR No matching NVIDIA/Intel GPU"); Environment.ExitCode = 1; return;
}
if (args[0] == "-program")
{
    Console.WriteLine("Update={\"available\":true,\"version\":\"9.9.9.9\",\"phase\":\"\"}");
    while (Console.ReadLine() is { } line && line != "stop")
        if (line == "show") Console.WriteLine("Update={\"available\":true,\"version\":\"9.9.9.9\",\"phase\":\"leaving\"}");
    return;
}
if (args[0] == "--child")
{
    void Log(string text) => Console.Error.WriteLine($"{DateTime.Now:yyyy\\/MM\\/dd HH:mm:ss} {text}");
    if (scenario == "shareinuse") { Log("port 8895 is in use (already running?): listen tcp4 0.0.0.0:8895"); Environment.ExitCode = 1; return; }
    var probe = new System.Net.Sockets.TcpListener(System.Net.IPAddress.Loopback, 0); probe.Start(); var port = ((System.Net.IPEndPoint)probe.LocalEndpoint).Port; probe.Stop();
    var web = new System.Net.HttpListener(); web.Prefixes.Add($"http://localhost:{port}/"); web.Start();
    _ = Task.Run(async () =>
    {
        while (true)
        {
            var request = await web.GetContextAsync(); request.Response.ContentType = "text/html";
            request.Response.OutputStream.Write("<title>fake setup</title><body style='background:#111923;color:#fff'>LANshare setup page"u8); request.Response.Close();
        }
    });
    void Status(int viewers) => Console.WriteLine("Status=" + JsonSerializer.Serialize(new { port, addresses = new[] { $"http://fastvideo.local:{port}/", $"http://192.0.2.7:{port}/" }, firewall = scenario != "sharefirewall", access = false, viewers, active = Array.Empty<object>() }));
    Log($"On the iPad open  http://fastvideo.local:{port}/");
    Status(0);
    if (scenario == "sharecrash") { await Task.Delay(300); Log("synthetic crash"); Environment.ExitCode = 3; return; }
    await Task.Delay(300); Log("Viewer 192.0.2.20: TESTPC (SDI 1)"); Status(1);
    while (Console.ReadLine() is { } line && line != "stop") { }
    return;
}
if (args[2] == "crash") { Console.Error.WriteLine("Synthetic startup failure"); Environment.ExitCode = 7; return; }
if (args[2] == "hang") { Thread.Sleep(60000); return; }
var directory = Path.Combine(AppContext.BaseDirectory, "evidence"); Directory.CreateDirectory(directory);
File.WriteAllText(Path.Combine(directory, $"args-{args[1]}.json"), JsonSerializer.Serialize(args));
var stop = Task.Run(() => Console.ReadLine());
int frames = 0;
// A small picture and audio levels like the real engine leaves them (layout: src/preview.h). An input has 16 channels with sound on
// 1 to 8, the OMT source two channels; the names "silent", "noaudio" and "pair3" (sound only on 5 and 6) are for the meters.
var levels = new float[16];
var channels = args[0] == "--play" && !args[2].StartsWith("VMIX") ? 2 : 16;
for (int i = 0; i < 16; i++) levels[i] = args[2] == "silent" || args[2] == "pair3" && i is not (4 or 5) || i >= Math.Min(channels, 8) ? 0 : 0.5f / (1 + i);
var picture = Convert.FromBase64String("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");
#pragma warning disable CA1416
using var memory = Environment.GetEnvironmentVariable("SDI_PREVIEW") is { Length: > 0 } name ? MemoryMappedFile.OpenExisting(name) : null;
using var view = memory?.CreateViewAccessor();
#pragma warning restore CA1416
if (args[0] == "--capture") Console.WriteLine($"Sending as OMT TESTPC ({args[2]}) (starting mode 1080p50, follows the incoming format). Ctrl+C to stop.");
if (args[0] == "--play" && args[2].Contains("absent")) { Console.WriteLine("Notice: waiting for OMT source " + args[2]); await stop; return; }
while (!stop.IsCompleted)
{
    await Task.WhenAny(stop, Task.Delay(70));
    if (view is not null && args[2] != "noaudio") { view.WriteArray(24, levels, 0, 16); view.Write(20, channels); view.Write(16, view.ReadInt32(16) + 1); }
    if (view is not null && view.ReadInt32(4) != 0)
    {
        var sequence = view.ReadInt32(8);
        view.Write(8, sequence + 1); view.WriteArray(96, picture, 0, picture.Length); view.Write(12, picture.Length); view.Write(8, sequence + 2);
    }
    Console.WriteLine("Health=" + JsonSerializer.Serialize(new
    {
        mode = "1080p50", signal = args[2] != "nosignal" && (args[2] != "dropout" || frames is < 10 or > 30), connections = 2, videoAgeMs = 0, width = 1920, height = 1080,
        frameRateN = 50, frameRateD = 1, captured = ++frames, videoLost = args[2] == "lossy" && frames > 10 ? 3 : 0, audioLostSamples = 0, errors = 0,
        videoAverageMs = 1.0, videoP95Ms = 1.2, videoMaximumMs = 2.0, sourceAgeMs = 0,
        receivedVideo = frames, late = 0, dropped = 0, repeated = 0, queueFrames = 3, buffered = 3, resyncs = 0, silentSamples = 0
    }));
}
