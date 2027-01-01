using System.Diagnostics;
using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using SdiConverter;

// Simulated ports (tests\FakeEngine instead of the real engine).
//   --test  channel logic without a window     --ui  the real window and page, operated by script, with pictures in evidence\
//   --shot  with the real engine copied into the folder: real ports, one picture after 12 s (or the seconds given), then the end
//   (none)  the window with simulated ports to try out by hand
internal static class Program
{
    private static readonly string Evidence = Path.Combine(AppContext.BaseDirectory, "evidence");

    [STAThread]
    static void Main(string[] args)
    {
        ApplicationConfiguration.Initialize();
        Directory.CreateDirectory(Evidence);
        var mode = args.FirstOrDefault() ?? "";
        var path = Path.Combine(AppContext.BaseDirectory, $"fixture-settings{mode}.json");
        if (mode is "--test" or "--ui") File.Delete(path);
        if (mode == "--test")
        {
            SynchronizationContext.SetSynchronizationContext(new WindowsFormsSynchronizationContext());
            SynchronizationContext.Current!.Post(async _ => { await Run(() => Logic(path)); Application.ExitThread(); }, null);
            Application.Run();
            return;
        }
        var converter = new Converter(ChannelConfiguration.Load(path));
        using var form = new MainForm(converter);
        if (mode == "--ui") Updater.Executable = Path.Combine(LanShare.Folder, "fastvideo-update.exe");
        if (mode == "--ui")
            form.Shown += async (_, _) =>
            {
                await Run(() => Ui(form, converter));
                await converter.StopAllAsync(); await converter.Share.StopAsync(false);
                form.Dispose(); Application.ExitThread();
            };
        if (mode == "--shot")
            form.Shown += async (_, _) =>
            {
                if (converter.ShareWindow.On) { while (!form.PageReady) await Task.Delay(100); await form.Page!.ExecuteScriptAsync("document.getElementById('btnShare').click()"); }
                await Task.Delay(args.Length > 1 ? int.Parse(args[1]) * 1000 : 12000);
                await using (var file = File.Create(Path.Combine(Evidence, "shot.png"))) await form.Page!.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, file);
                if (form.Meters is { PageReady: true } window) await using (var file = File.Create(Path.Combine(Evidence, "shot-meters.png"))) await window.Page!.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, file);
                if (form.Share is { PageReady: true } sharing)
                {
                    await using (var file = File.Create(Path.Combine(Evidence, "shot-share.png"))) await sharing.Page!.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, file);
                    await using (var file = File.Create(Path.Combine(Evidence, "shot-share-setup.png"))) await sharing.Setup!.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, file);
                }
                Console.WriteLine($"LANshare: {converter.Share.Phase}, start {converter.Share.Run}, {converter.Share.Gpu}, {string.Join(" ", converter.Share.Addresses)}");
                foreach (var x in converter.Log.Where(x => x.Level != "info" || x.Key is "share" or "")) Console.WriteLine($"  {x.Time} {x.Key} {x.Level}: {x.Text}");
                foreach (var c in converter.Channels) Console.WriteLine($"{c.Device.Name}: {c.Phase} | {c.Status} | {c.Format} | {string.Join(", ", c.Figures.Select(f => f[0] + " " + f[1]))} | CPU {c.CpuPercent:0.0}%");
                var closed = Stopwatch.StartNew(); await converter.StopAllAsync(); await converter.Share.StopAsync(false);
                Console.WriteLine($"stopped in {closed.ElapsedMilliseconds} ms, active: {converter.Channels.Count(c => c.Active)}");
                form.Dispose(); Application.ExitThread();
            };
        Application.Run(form);
    }

    static async Task Run(Func<Task> test)
    {
        try { await test(); Console.WriteLine("PASS: all checks"); }
        catch (Exception ex) { Console.Error.WriteLine(ex); Environment.ExitCode = 1; }
        finally { Case(null); }
    }

    static void Case(string? name) => Environment.SetEnvironmentVariable("SDI_TEST_CASE", name);
    static JsonElement Json(object value) => JsonSerializer.SerializeToElement(value);

    static async Task Logic(string path)
    {
        var converter = new Converter(ChannelConfiguration.Load(path));
        await converter.RefreshAsync();
        var c = converter.Channels;
        Check(c.Count == 4, "Four detected ports create four channels");
        Check(c.Count(x => x.IsInput) == 3 && !c[3].IsInput, "Default routing is three inputs / one output");
        Check(c[3].Connect("OMT", "TEST (source)") is null, "A source can be connected to an idle port");
        await converter.StartAllAsync();
        await Until(() => c.All(x => x.Phase == "running"), "Four independent engine processes run simultaneously");
        Check(c.Take(3).All(x => x.Status == "Sending · 1 receiver") && c[3].Status == "Playing", "Health reports reach the correct channels");
        Check(c[0].SendingAs.StartsWith("OMT TESTPC ("), "The announced sender name is shown");
        foreach (var x in c) x.Tick();
        Check(c.All(x => x.RamBytes > 0), "Per-channel memory measurement covers all engines");
        Check(c.All(x => x.NewPicture() is null), "No pictures are made while nobody looks");
        foreach (var x in c) x.PreviewWanted = true;
        await Until(() => c.All(x => x.NewPicture() is { } jpeg && jpeg[0] == 0xFF && jpeg[1] == 0xD8), "Every engine hands over live pictures");
        Check(c[0].ReadLevels() == 16 && c[3].ReadLevels() == 2 && Math.Abs(c[0].Levels[1] - 0.25f) < 0.001f, "Every engine hands over the audio levels of all its channels");
        Check(converter.Log.Count(x => x.Text.StartsWith("Started as")) == 4 && converter.Log.Any(x => x.Number == 1 && x.Text.StartsWith("Sending as OMT")), "The log tells what was started");
        Check(c.All(x => x.Fault is null) && converter.Log.All(x => x.Level == "info"), "No warning while everything is fine");
        Check(c[0].Set("direction", Json("Output")) is not null && c[0].IsInput, "A running port refuses a change of direction");
        Check(c[0].Connect("OMT", "TEST (source)") is not null && c[0].IsInput, "A running port refuses a new connection");
        Check(c[0].Set("autoStart", Json(true)) is null && c[0].Set("autoStart", Json(false)) is null, "Start options can be changed while running");
        await c[1].StopAsync();
        Check(!c[1].Active && c.Where((_, i) => i != 1).All(x => x.Active), "Stopping one channel leaves the other three running");
        c[1].Set("sender", Json(c[0].Settings.Sender.ToUpperInvariant()));
        await c[1].StartAsync();
        Check(!c[1].Active && c[1].Status.Contains("already sends"), "Two own ports cannot send under the same name");
        c[1].Set("sender", Json("Küche"));
        await c[1].StartAsync(); await Until(() => c[1].Phase == "running", "Stopped channel restarts");
        Check(c[1].SendingAs.Contains("Küche"), "Umlauts survive the way to the engine and back");
        Case("lost");
        for (int i = 0; i < 3; i++) await converter.TickAsync();
        Check(c.Count == 4 && c[0].Missing && c[0].Active, "A running port that disappears stays visible");
        Case(null);
        for (int i = 0; i < 3; i++) await converter.TickAsync();
        Check(!c[0].Missing, "It is found again by itself");
        await converter.StopAllAsync();
        Check(c.All(x => !x.Active && x.Phase == "idle"), "Stop all releases every process");
        Check(c.All(x => x.Device.Busy == 0), "A stopped port is not shown as taken");
        Case("onebusy");
        for (int i = 0; i < 3; i++) await converter.TickAsync();
        Check(c[2].Device.Busy == 1 && c[0].Device.Busy == 0 && c[2].Fault is null, "A port taken by another program is noticed by itself");
        for (int i = 0; i < 3; i++) await converter.TickAsync();
        Check(c[2].InUse && c[2].Fault is { Word: "In use", Level: "info" }, "It is marked when the driver says so twice, and not as a warning");
        await converter.StartAllAsync();
        Check(c[0].Active && c[1].Active && !c[2].Active && c[2].InUse && converter.Message == "In use by another program: SDI 3", "Start all leaves it out and says so");
        await converter.StopAllAsync();
        Case(null); for (int i = 0; i < 3; i++) await converter.TickAsync();
        Check(!c[2].InUse && c[2].Fault is null && converter.Log[^1].Text == "The port is free again", "It can be used again as soon as it is free");
        Case("busy");
        await c[0].StartAsync(); Check(!c[0].Active && c[0].Status.Contains("busy") && c[0].Phase == "idle" && c[0].InUse, "Busy port is rejected and shown as in use at once");
        Case("removed");
        await c[0].StartAsync(); Check(!c[0].Active && c[0].Status.Contains("disconnected"), "Disconnected port is rejected");
        Case("reorder");
        c[0].Set("output", Json("NDI")); c[0].Set("ndiReferenceLevel", Json(true)); c[0].Set("audio", Json("16 channels"));
        await c[0].StartAsync(); await Until(() => c[0].Phase == "running", "Port starts after a reordered enumeration");
        var command = JsonSerializer.Deserialize<string[]>(File.ReadAllText(Path.Combine(Evidence, "args-3.json")))!;
        Check(command[1] == "3" && command[^2] == "fixture-0", "Reordered enumeration is resolved through persistent identity");
        Check(command[^1] == "ndi" && command[5] == "ndi", "NDI output and reference level reach the engine");
        Check(command[6] == "16 channels", "The choice of 16 audio channels reaches the engine");
        await c[0].StopAsync();
        Case("slow");
        var start = c[0].StartAsync(); var stop = c[0].StopAsync(); await Task.WhenAll(start, stop);
        Check(!c[0].Active, "Stop during preflight waits and cleans up the newly started engine");
        Case(null);
        c[0].Set("sender", Json("crash"));
        await c[0].StartAsync();
        await Until(() => c[0].Status.Contains("Synthetic startup failure") && c[0].Status.Contains("restarting in 3 s"), "Engine failure schedules an automatic restart");
        await Until(() => c[0].Status.Contains("restarting in 6 s"), "Automatic restart runs and backs off while failing");
        Check(c[0].Fault is { Level: "error", Word: "Error" } && converter.Log.Count(x => x.Text.Contains("Synthetic startup failure")) == 1, "A failure that repeats is marked at the port and fills one line of the log");
        await c[0].StopAsync();
        Check(!c[0].Active && c[0].Status == "Stopped" && c[0].Fault is null, "Stop cancels a pending restart and clears the mark");
        c[0].Set("sender", Json("dropout")); await c[0].StartAsync();
        await Until(() => c[0].Fault?.Word == "No signal", "A lost SDI signal is marked at the port");
        await Until(() => c[0].Fault is null && c[0].Phase == "running", "The mark goes away by itself when the signal is back");
        Check(converter.Log[^2] is { Level: "warning" } lost && lost.Text.Contains("No SDI signal") && converter.Log[^1].Text == "The SDI signal is back", "Both are in the log");
        await c[0].StopAsync(); c[0].Set("sender", Json("lossy")); await c[0].StartAsync();
        await Until(() => c[0].Fault?.Word == "Losses", "Lost pictures are marked at the port");
        await Until(() => c[0].Fault is null, "The mark for losses ends after some seconds");
        Check(converter.Log[^1].Text == "No more losses, 3 in total", "The log says how many were lost");
        await c[0].StopAsync(); c[0].Set("sender", Json("crash"));
        c[0].Set("autoRestart", Json(false));
        await c[0].StartAsync();
        await Until(() => !c[0].Active && c[0].Phase == "error" && c[0].Status.Contains("Synthetic startup failure"), "Without auto restart a failure returns the channel to idle");
        c[0].Set("sender", Json("hang")); Channel.SilenceLimitMs = 600;
        await c[0].StartAsync(); await Task.Delay(700); c[0].Tick();
        await Until(() => c[0].Phase == "error" && c[0].Status.Contains("did not respond"), "An engine that hangs is ended");
        Channel.SilenceLimitMs = 30000;
        c[0].Set("sender", Json(""));
        await c[0].StartAsync(); Check(!c[0].Active && c[0].Status.Contains("sender name"), "Missing configuration does not launch an engine");
        c[2].Connect("OMT", "PC (absent)"); await c[2].StartAsync();
        await Until(() => c[2].Phase == "waiting", "An output shows that it waits for its source");
        Check(c[2].Fault is null, "A short wait at the start is no warning");
        await Until(() => { c[2].Tick(); return c[2].Fault?.Word == "Waiting"; }, "A longer wait is one");
        await c[2].StopAsync(); Check(c[2].Phase == "idle", "A waiting output can be stopped");
        await converter.FindSourcesAsync();
        Check(converter.Sources["OMT"].Contains("STUDIO (Küche)") && converter.Sources["NDI"].Count == 1, "Source search fills both lists");
        var saved = ChannelConfiguration.Load(path);
        Check(saved.Channels.Count == 4 && saved.Channels["fixture-3"].Source == "TEST (source)", "Independent channel settings persist");
        Check(saved.Channels["fixture-0"].NdiReferenceLevel && !saved.Channels["fixture-0"].AutoRestart && saved.Channels["fixture-1"].AutoRestart && saved.Channels["fixture-0"].Audio == "16 channels", "Choices persist per channel");
        int[] On(string direction, string audio) => new ChannelSettings { Direction = direction, Audio = audio }.PassedOn;
        Check(On("Input", "Group 3").SequenceEqual([8, 9, 10, 11]) && On("Input", "Stereo 5&6").SequenceEqual([4, 5]) && On("Input", "Mono 16").SequenceEqual([15]) && On("Input", "16 channels").Length == 16 && On("Input", "Off").Length == 0,
            "The meters know which SDI channels an input sends");
        Check(On("Output", "Group 3").SequenceEqual([0, 1, 2, 3]) && On("Output", "Stereo 5&6").SequenceEqual([0, 1]) && On("Output", "Mono 9").SequenceEqual([0, 1]) && On("Output", "8 channels").Length == 8,
            "and which channels of the source an output takes");
        saved.Meters.Open = true; saved.Meters.Left = 77; saved.Save();
        Check(ChannelConfiguration.Load(path).Meters is { Open: true, OnTop: true, Left: 77 }, "The place of the meters window is kept");
        File.WriteAllText(path, "{ broken"); Check(ChannelConfiguration.Load(path).Channels.Count == 0 && File.Exists(path + ".bad"), "An unreadable settings file is kept as a copy");
        File.WriteAllText(path, "{\"Channels\":{\"a\":null,\"b\":{\"Audio\":\"x\",\"Buffer\":99}}}"); saved = ChannelConfiguration.Load(path);
        Check(saved.Channels.Count == 1 && saved.Channels["b"].Audio == "Stereo 1&2" && saved.Channels["b"].Buffer == 8, "Invalid values fall back to valid ones");
        converter.ClearLog(); Check(converter.Log.Count == 0, "The log can be emptied");
        await Share(path);
        Case("inputonly");
        var limited = new Converter(ChannelConfiguration.Load(path)); await limited.RefreshAsync();
        Check(limited.Channels[0].Set("direction", Json("Output")) is not null && limited.Channels[0].Connect("OMT", "x") is not null, "A direction the driver does not offer is refused");
    }

    static async Task Share(string path)
    {
        var converter = new Converter(ChannelConfiguration.Load(path));
        var share = converter.Share;
        Case("nogpu"); await share.CheckAsync();
        Check(share.Phase == "unavailable" && share.Problem == "LANshare needs an NVIDIA graphics card or Intel Quick Sync (No matching NVIDIA/Intel GPU).", "Without a video encoder LANshare says why it cannot run");
        share.Start(); Check(!share.Running && !converter.ShareWindow.On, "and it cannot be switched on");
        Case(null); await share.CheckAsync();
        Check(share.Phase == "off" && share.Gpu == "Simulated RTX" && !share.Running, "With one it is ready and stays off");
        Case("shareinuse"); share.Start();
        await Until(() => share.Phase == "error", "A port in use is an error at the start");
        Check(share.Problem.Contains("LANshare") && converter.Log.Count(x => x is { Key: "share", Level: "error" }) == 1, "The reason is in the log once: " + share.Problem);
        await share.StopAsync(); Check(share.Phase == "off" && share.Problem == "", "Switching off clears it");
        Case(null); share.Start();
        await Until(() => share is { Phase: "on", Viewers: 1, Firewall: true }, "Switched on it reports address and viewers");
        Check(share.Addresses[0] == $"http://fastvideo.local:{share.Port}/" && converter.Log.Any(x => x is { Key: "share", Text: "Viewer 192.0.2.20: TESTPC (SDI 1)" }) && converter.Log.All(x => !x.Text.Contains("On the iPad open")), "Its own messages are in the log without date and repetition");
        Check(ChannelConfiguration.Load(path).Share.On, "On is remembered");
        await converter.RefreshAsync(); converter.Channels[0].Set("sender", Json("Studio")); await converter.Channels[0].StartAsync();
        await Until(() => converter.Channels[0].Phase == "running", "A port runs beside it");
        foreach (var server in Process.GetProcessesByName("fvb").Where(p => p.MainModule!.FileName.StartsWith(AppContext.BaseDirectory, StringComparison.OrdinalIgnoreCase) && p.StartTime > DateTime.Now.AddSeconds(-20) && Parent(p) == Environment.ProcessId)) server.Kill();
        await Until(() => share.Phase == "starting" && share.Problem.Contains("ended by itself"), "A LANshare that dies is noticed");
        Check(converter.Channels[0].Phase == "running", "The port goes on");
        await Until(() => share is { Phase: "on", Run: 2 }, "LANshare comes back by itself");
        Case("sharecrash"); await share.StopAsync(); share.Start();
        await Until(() => share is { Phase: "starting" } && share.Problem.Contains("synthetic crash"), "One that dies again and again waits before the next start");
        await share.StopAsync(); await Task.Delay(2500); Check(share.Phase == "off" && !share.Running, "Switching off ends that");
        Case(null); share.Start(); await Until(() => share.Phase == "on", "It can be switched on again");
        Check(await converter.CloseAsync() && !share.Running && converter.ShareWindow.On && ChannelConfiguration.Load(path).Share.On, "The end of the program stops it and keeps it marked as on");
        var again = new Converter(ChannelConfiguration.Load(path)); await again.Share.CheckAsync();
        await Until(() => again.Share.Phase == "on", "It starts with the program when it was on"); await again.Share.StopAsync();
        Check(!ChannelConfiguration.Load(path).Share.On, "Off is remembered, too");
    }

    // The other test group runs at the same time with its own LANshare.
    private static int Parent(Process process)
    {
        var data = new IntPtr[6];
        return NtQueryInformationProcess(process.Handle, 0, data, IntPtr.Size * 6, out _) == 0 ? (int)data[5] : 0;
    }
    [System.Runtime.InteropServices.DllImport("ntdll.dll")] private static extern int NtQueryInformationProcess(IntPtr process, int what, IntPtr[] data, int size, out int length);

    static async Task Ui(MainForm form, Converter converter)
    {
        await Until(() => form.PageReady && converter.Searched, "The page loads and the source search ends");
        var page = form.Page!;
        var c = converter.Channels;
        async Task<string> Js(string code) => await page.ExecuteScriptAsync(code);
        async Task Picture(string name, CoreWebView2? other = null)
        {
            await Task.Delay(450);
            await using var file = File.Create(Path.Combine(Evidence, name + ".png"));
            await (other ?? page).CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, file);
        }
        string E(int port, string field) => $"document.querySelector('[data-id=\"fixture-{port}|{field}\"]')";
        Task Click(int port, string field) => Js(E(port, field) + ".click()");
        Task Choose(int port, string field, string value) => Js($"(()=>{{const e={E(port, field)};e.value={JsonSerializer.Serialize(value)};e.dispatchEvent(new Event('change',{{bubbles:true}}))}})()");
        // places and sizes of everything that must not move
        const string Places = "[...document.querySelectorAll('section,#log')].map(e=>e.offsetHeight)+'|'+[...document.querySelectorAll('.port')].map(e=>e.dataset.key+':'+Math.round(e.getBoundingClientRect().left)).sort()";
        await Js("window.errors=[];addEventListener('error',e=>errors.push(e.message))");
        await Until(async () => await Js("document.querySelectorAll('.port').length") == "4", "Four ports are drawn");
        Check(await Js("document.querySelectorAll('#gIn .port').length+'/'+document.querySelectorAll('#gOut .port').length") == "\"3/1\"", "Inputs stand below, outputs above");
        await Until(async () => await Js("document.getElementById('btnShare').textContent") == "\"○ LANshare off\"", "The button shows that LANshare is off");
        await Picture("ui-1-start");
        var places = await Js(Places);
        await Click(1, "dir");
        await Until(async () => !c[1].IsInput && await Js("document.querySelectorAll('#gOut .port').length") == "2", "One button turns an input into an output, and the port moves up");
        await Until(async () => await Js("document.activeElement.dataset.id") == "\"fixture-1|source\"", "The choice of the source is ready at once");
        Check(await Js(Places) == places, "Nothing else moves when a port changes its side");
        await Click(0, "dir"); await Until(() => !c[0].IsInput, "Port 1 becomes an output");
        await Until(async () => await Js("document.activeElement.dataset.id") == "\"fixture-0|source\"", "and shows its source");
        await Click(0, "dir"); await Until(async () => await Js("document.activeElement.dataset.id") == "\"fixture-0|sender\"", "Back as an input the name can be typed at once");
        await page.CallDevToolsProtocolMethodAsync("Input.insertText", "{\"text\":\"Halle <b>Süd</b>\"}"); // like typing, over the selected old name
        await Js("document.activeElement.blur()");
        await Until(() => c[0].Settings.Sender == "Halle <b>Süd</b>", "A typed name is taken over when the field is left");
        Check(await Js($"[...{E(1, "source")}.options].map(o=>o.value).join()") == "\",OMT|STUDIO (Küche),OMT|TEST (source),NDI|VMIX-PC (vMix - Output 1)\"", "The list offers all sources found");
        await Choose(1, "source", "OMT|STUDIO (Küche)");
        await Until(() => c[1].Settings is { SourceKind: "OMT", Source: "STUDIO (Küche)" }, "An OMT source is chosen from the list");
        await Js(E(3, "run") + ".click()");
        await Until(async () => (await Js("document.getElementById('note').textContent")).Contains("choose a source first") && !c[3].Active, "An output without a source says what is missing");
        await Choose(3, "source", "NDI|VMIX-PC (vMix - Output 1)");
        await Until(() => c[3].Settings is { SourceKind: "NDI", Source: "VMIX-PC (vMix - Output 1)" }, "An NDI source is chosen from the same list");
        Check(JsonSerializer.Deserialize<string[]>(await Js($"[...{E(0, "audio")}.options].map(o=>o.value)"))!.SequenceEqual(ChannelSettings.Audios), "The page offers exactly the audio choices the program knows");
        await Choose(0, "audio", "Group 2"); await Choose(0, "output", "OMT + NDI");
        await Until(() => c[0].Settings is { Audio: "Group 2", Output: "OMT + NDI" }, "Audio group and network type can be chosen");
        await Js("document.getElementById('refresh').click()");
        await Until(() => converter.Log.Count(x => x.Text.StartsWith("Sources found")) == 2, "Refresh next to the sources searches again");
        await Js("document.getElementById('btnStart').click()");
        await Until(() => c.All(x => x.Phase == "running"), "Start all starts all ports");
        await Until(async () => await Js("[...document.querySelectorAll('.pic img')].filter(i=>i.offsetWidth>0&&i.naturalWidth>100).length") == "4", "Every running port shows its live picture");
        Check(await Js(Places) == places, "Nothing moves when ports start");
        // height of the audio bar at a port in percent: channel 1 has -6 dB, group 2 starts with 0.5 / 5 = -20 dB
        string Bar(int port) => $"(()=>{{const e=document.querySelector('[data-key=\"fixture-{port}\"] .lev');return e.offsetWidth?Math.round(100-parseFloat(e.firstChild.style.clipPath.slice(6))):-1}})()";
        await Until(async () => await Js(Bar(0)) == "67" && await Js(Bar(2)) == "90", "The bar at the picture shows the level of the channels that go on");
        await Click(0, "dir"); await Until(async () => (await Js("document.getElementById('note').textContent")).Contains("Stop the port first") && c[0].IsInput, "A running port does not change its side");
        Check(await Js(E(0, "sender") + ".disabled&&" + E(1, "source") + ".disabled") == "true", "Fields of a running port are locked");
        await Js("document.getElementById('btnUpdate').style.display='none'"); // this picture is the one of the README
        await Picture("ui-2-running");
        await Js("document.getElementById('btnUpdate').style.display=''");
        await Click(1, "set");
        await Until(async () => await Js("document.getElementById('dlg').open&&document.querySelectorAll('#figs div').length==6&&document.getElementById('dLog').children.length>0&&document.getElementById('fBuffer').disabled") == "true", "Settings of a port show figures and its own log");
        await Picture("ui-3-settings");
        await Js("document.getElementById('dClose').click()");
        await Click(1, "run");
        await Until(() => !c[1].Active && c[0].Active, "The button on the port stops only this port");
        await Click(1, "set"); await Js("(()=>{const e=document.getElementById('fBuffer');e.value='5';e.dispatchEvent(new Event('change',{bubbles:true}))})()");
        await Until(() => c[1].Settings.Buffer == 5, "The buffer is set in the settings of the port");
        await Js("document.getElementById('dClose').click()");
        await converter.StopAllAsync();
        Check(await Js("[...document.querySelectorAll('.pic img')].every(i=>i.offsetWidth==0)") == "true" || await StoppedPictures(), "A stopped port shows no old picture");
        async Task<bool> StoppedPictures() { await Task.Delay(500); return await Js("[...document.querySelectorAll('.pic img')].every(i=>i.offsetWidth==0)") == "true"; }
        Check(await Js("[...document.querySelectorAll('.lev')].every(e=>!e.offsetWidth)") == "true", "A stopped port shows no audio bar");
        // the floating window
        var width = await Js("document.getElementById('btnShare').offsetWidth");
        await Js("document.getElementById('btnShare').click()");
        await Until(() => form.Share is { PageReady: true }, "The button opens the LANshare window");
        var sharing = form.Share!;
        Task<string> Sharing(string code) => sharing.Page!.ExecuteScriptAsync(code);
        await Until(async () => await Sharing("document.getElementById('state').textContent") == "\"○ LANshare is off\"", "It says in words that it is off");
        Check(!sharing.SetupShown && !sharing.ShowInTaskbar, "There are no settings while it is off"); await Picture("ui-10-share-off", sharing.Page);
        await Sharing("document.getElementById('switch').click()");
        await Until(async () => await Js("document.getElementById('btnShare').textContent") == "\"● LANshare on · 1\"", "Switched on there, the button shows it with the number of viewers");
        await Until(async () => sharing.SetupShown && await sharing.Setup!.ExecuteScriptAsync("document.title") == "\"fake setup\"", "LANshare's own page with the settings appears below");
        await Until(async () => (await Sharing("document.getElementById('more').textContent")).Contains("http://fastvideo.local:"), "The address for the iPad stands on top");
        await sharing.Setup!.ExecuteScriptAsync("location.href='https://example.com/'"); await Task.Delay(300);
        Check(sharing.Setup.Source.StartsWith("http://localhost:"), "No other page can be opened in it");
        await Picture("ui-11-share-on", sharing.Page);
        Check(await Js(Places) == places && await Js("document.getElementById('btnShare').offsetWidth") == width, "Nothing moves in the main window");
        await Sharing("document.getElementById('switch').click()");
        await Until(async () => converter.Share is { Phase: "off", Running: false } && !sharing.SetupShown && await Js("document.getElementById('btnShare').textContent") == "\"○ LANshare off\"", "Switched off it is gone");
        await Js("document.getElementById('btnShare').click()"); await Until(() => form.Share is null, "The button closes the window again");
        await Js("(()=>{const e=document.getElementById('lPort');e.value='share';e.dispatchEvent(new Event('change'))})()");
        await Until(async () => (await Js("[...new Set([...document.querySelectorAll('.ln')].map(e=>e.children[1].textContent))].join()")) == "\"LANshare\"", "The log can be limited to LANshare");
        await Js("document.getElementById('lAll').click()");
        await Js("document.getElementById('btnMeters').click()");
        await Until(() => form.Meters is { PageReady: true }, "The button opens the window with the meters");
        var window = form.Meters!; var meters = window.Page!;
        Check(window.TopMost && !window.ShowInTaskbar && window.Visible, "It floats above other programs");
        await meters.ExecuteScriptAsync("window.errors=[];addEventListener('error',e=>errors.push(e.message))");
        async Task<string> State(int port) => JsonSerializer.Deserialize<string>(await meters.ExecuteScriptAsync($"(document.querySelector('[data-key=\"fixture-{port}\"] .s')||{{textContent:''}}).textContent"))!;
        string before = c[0].Settings.Sender, third = c[2].Settings.Sender;
        await Until(async () => await State(0) == "■ Stopped", "It shows stopped ports");
        c[0].Set("sender", Json("pair3")); c[0].Set("audio", Json("Stereo 1&2")); c[2].Set("sender", Json("silent")); c[1].Connect("OMT", "STUDIO (Küche)");
        await converter.StartAllAsync();
        await Until(async () => await State(1) == "♪ −6 dB" && await State(3) == "♪ −6 dB", "Level of a source with sound");
        await Until(async () => await State(0) == "⚠ Sound only on ch 5, 6, not sent", "Sound on channels that are not chosen is pointed out");
        await Until(async () => await State(2) == "– Silent", "A silent signal is named");
        Check(await meters.ExecuteScriptAsync("[...document.querySelectorAll('.p')].map(p=>p.querySelectorAll('.b.none').length+'/'+p.querySelectorAll('.n.on').length).join()") == "\"0/2,14/2,0/2,0/2\"", "Missing channels and the channels that go on are marked");
        await Picture("ui-7-meters", meters);
        await c[2].StopAsync(); c[2].Set("sender", Json("noaudio")); await c[2].StartAsync();
        await Until(async () => await State(2) == "✕ No audio", "A source without audio is named");
        form.WindowState = FormWindowState.Minimized; await Task.Delay(300);
        Check(window.Visible, "It stays when the main window is minimised");
        form.WindowState = FormWindowState.Normal;
        await meters.ExecuteScriptAsync("document.getElementById('top').click()");
        await Until(() => !window.TopMost && !converter.Meters.OnTop, "Always on top can be switched off");
        await converter.StopAllAsync();
        c[0].Set("sender", Json(before)); c[2].Set("sender", Json(third));
        c[0].Set("sender", Json("nosignal")); c[1].Connect("OMT", "PC (absent)"); c[2].Set("sender", Json("crash"));
        await c[0].StartAsync(); await c[1].StartAsync(); await c[2].StartAsync();
        await Until(async () => await Js("document.querySelectorAll('.warnb').length+'/'+document.querySelectorAll('.port.error').length+'/'+document.querySelectorAll('.port.warning').length") == "\"3/1/2\"", "Faults show a triangle at the port, errors and warnings apart");
        Check(await Js(Places) == places, "Nothing moves when a fault appears");
        await Picture("ui-4-faults");
        await Js("document.querySelector('[data-key=\"fixture-0\"] .warnb').click()");
        await Until(async () => await Js("document.querySelectorAll('.ln').length+document.querySelector('.ln').textContent") is var text && text.StartsWith("\"1") && text.Contains("No SDI signal"), "A click on the triangle shows the reason in the log");
        await Js("document.getElementById('lAll').click()");
        Check(int.Parse(await Js("document.querySelectorAll('.ln').length")) == converter.Log.Count, "All shows the whole log again");
        await converter.StopAllAsync();
        await Js("document.getElementById('lClear').click()");
        await Until(async () => converter.Log.Count == 0 && await Js("document.querySelectorAll('.ln').length") == "0", "Clear log empties the log");
        Case("onebusy");
        await Until(async () => c[2].InUse && await Js($"['run','dir','sender','output','audio','set'].every(f=>document.querySelector('[data-id=\"fixture-2|'+f+'\"]').disabled)&&document.querySelectorAll('.port.taken').length==1&&!document.querySelector('.port.taken .warnb')&&['sender','output','audio'].every(f=>getComputedStyle(document.querySelector('[data-id=\"fixture-2|'+f+'\"]')).opacity<0.5)") == "true",
            "A port taken by another program is grey and cannot be operated");
        Check(await Js(Places) == places, "Nothing moves when a port is taken");
        await Until(async () => await State(2) == "⊘ In use by another program", "The meters say so, too");
        await Picture("ui-8-in-use");
        Case(null);
        await Until(async () => await Js("document.querySelectorAll('.port.taken').length") == "0" && await Js(E(2, "sender") + ".disabled") == "false", "It can be operated again when it is free");
        Case("eight");
        await Until(async () => await Js("document.querySelectorAll('.port').length+'/'+document.querySelectorAll('.cardname').length") == "\"8/2\"", "Two cards with four ports each are drawn with their names");
        await converter.StartAllAsync(); await Picture("ui-5-eight"); await Picture("ui-9-meters-eight", meters);
        Check(await meters.ExecuteScriptAsync("document.querySelectorAll('.p').length+'/'+errors.length+'/'+(document.documentElement.scrollWidth<=innerWidth)") == "\"8/0/true\"", "Eight ports in the meters, without script errors");
        await Js("document.getElementById('btnMeters').click()");
        await Until(() => form.Meters is null && !converter.Meters.Open, "The button closes the meters again");
        Check(await Js("[...document.querySelectorAll('.g .l')].every(e=>e.getBoundingClientRect().left<60)&&document.getElementById('main').scrollHeight<=document.getElementById('main').clientHeight") == "true", "With two cards the names of the rows stand on the left and everything fits without scrolling");
        form.ClientSize = form.MinimumSize; await Picture("ui-6-eight-small");
        Check(await Js("document.documentElement.scrollWidth<=innerWidth&&document.getElementById('log').getBoundingClientRect().bottom<=innerHeight") == "true", "In the smallest window the log stays visible and the page does not slide sideways");
        Check(await Js("[...document.querySelectorAll('.run span')].every(e=>e.scrollWidth<=e.clientWidth)") == "true", "The status is readable in narrow columns");
        await converter.StopAllAsync(); Case(null);
        Check(await Js("errors.length") == "0", "No script errors: " + await Js("errors.join()"));
        Check(await Js("document.getElementById('btnUpdate').textContent+document.getElementById('btnUpdate').hidden") == "\"↑ Update 9.9.9.9false\"", "A newer version is shown above the ports");
        Check(await Js("(()=>{const e=document.querySelector('.bar'),n=document.getElementById('note');const at=()=>document.getElementById('btnShare').getBoundingClientRect().left,x=at(),u=document.getElementById('btnUpdate');u.hidden=true;const same=at()===x;u.hidden=false;return same&&e.scrollWidth<=e.clientWidth&&n.clientWidth>130})()") == "true", "It moves no other button and leaves room for messages in the smallest window");
        await converter.Channels[1].StartAsync(); converter.Share.Start(); await Until(() => converter.Channels[1].Active && converter.Share.Phase == "on", "With a port and LANshare running");
        form.FormClosed += (_, _) =>
        {
            Check(!converter.Channels.Any(x => x.Active) && !converter.Share.Running && converter.ShareWindow.On, "the setup of an update closes the program without a question, in good order");
            Console.WriteLine("PASS: all checks");
        };
        await Js("document.getElementById('btnUpdate').click()");
        await Until(() => form.IsDisposed, "The window is closed");
    }

    static Task Until(Func<bool> condition, string message) => Until(() => Task.FromResult(condition()), message);
    static async Task Until(Func<Task<bool>> condition, string message)
    {
        var watch = Stopwatch.StartNew();
        while (!await condition()) { if (watch.ElapsedMilliseconds > 15000) Check(false, message); await Task.Delay(30); }
        Check(true, message);
    }
    static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception("FAIL: " + message);
        Console.WriteLine("PASS: " + message);
    }
}
