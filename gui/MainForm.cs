using System.Diagnostics;
using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

namespace SdiConverter;

/// <summary>
/// The window: a WebView2 showing ui\index.html from the program folder (virtual host, no network port), like FastVideo Media Player.
/// The page sends commands with chrome.webview.postMessage, the window answers with the whole state whenever it changed.
/// </summary>
public sealed class MainForm : Form
{
    internal const string Host = "https://sdi-io.app/";
    private static readonly JsonSerializerOptions JsonOptions = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };

    private readonly Converter converter;
    private readonly WebView2 web = new() { Dock = DockStyle.Fill, DefaultBackgroundColor = Color.FromArgb(11, 37, 71) };
    private readonly System.Windows.Forms.Timer timer = new() { Interval = 200 }, levelTimer = new() { Interval = 50 };
    private CoreWebView2Environment? environment;
    private MeterForm? meters;
    private MatrixForm? matrix;
    private long audioAt;
    private ShareForm? share;
    private string sentState = "", sentLevels = "";
    private int sentLog = -1;
    private long lastSecond;
    private bool ready, closing, closeReady, updating;
    private readonly Updater updater;

    public CoreWebView2? Page => web.CoreWebView2;
    public bool PageReady => ready;
    public MeterForm? Meters => meters;
    public MatrixForm? Matrix => matrix;
    public ShareForm? Share => share;

    public MainForm(Converter converter)
    {
        this.converter = converter;
        updater = new Updater((level, text) => converter.Note(level, text), () => { updating = true; Close(); });
        Text = AppInfo.Name;
        BackColor = Color.FromArgb(11, 37, 71);
        StartPosition = FormStartPosition.Manual;
        try { Icon = new Icon(Path.Combine(AppContext.BaseDirectory, "Branding", "sdi_converter.ico")); } catch (Exception ex) when (ex is IOException or ArgumentException) { }
        Controls.Add(web);
        timer.Tick += (_, _) => OnTimer();
        levelTimer.Tick += (_, _) => PushLevels();
        Load += async (_, _) => { FitToScreen(); await StartAsync(); };
        FormClosing += OnClosing;
    }

    private void FitToScreen()
    {
        var scale = DeviceDpi / 96f;
        var area = Screen.FromControl(this).WorkingArea;
        Size Clamp(Size size) => new(Math.Min(size.Width, area.Width), Math.Min(size.Height, area.Height));
        MinimumSize = Clamp(SizeFromClientSize(new Size((int)(1240 * scale), (int)(720 * scale))));
        Size = Clamp(SizeFromClientSize(new Size((int)(1560 * scale), (int)(900 * scale))));
        Location = new Point(area.Left + (area.Width - Width) / 2, area.Top + (area.Height - Height) / 2);
    }

    private async Task StartAsync()
    {
        timer.Start(); levelTimer.Start();
        // The ports do not wait for the page: channels marked for it start even if the page cannot be shown.
        var page = ShowPageAsync();
        var sharing = converter.Share.CheckAsync();
        await converter.RefreshAsync();
        await converter.StartMarkedAsync();
        await page;
        if (converter.Meters.Open) await OpenMetersAsync();
        updater.Start();
        await converter.FindSourcesAsync();
        await sharing;
    }

    private async Task ShowPageAsync()
    {
        try
        {
            environment = await CoreWebView2Environment.CreateAsync(null,
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "SDI Converter 2", "webview"));
            await web.EnsureCoreWebView2Async(environment);
            Prepare(web.CoreWebView2, () => ready = false);
            web.CoreWebView2.WebMessageReceived += OnMessage;
            web.CoreWebView2.Navigate(Host + "index.html");
        }
        catch (Exception ex) when (!IsDisposed)
        {
            MessageBox.Show(this, "The window cannot be shown. It needs the Microsoft Edge WebView2 runtime (part of Windows 11).\n\n" + ex.Message,
                AppInfo.Name, MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    /// <summary>A page from the program folder.</summary>
    internal static void Prepare(CoreWebView2 core, Action lost)
    {
        core.SetVirtualHostNameToFolderMapping("sdi-io.app", Path.Combine(AppContext.BaseDirectory, "ui"), CoreWebView2HostResourceAccessKind.DenyCors);
        Limit(core, lost, uri => uri.AbsoluteUri.StartsWith(Host, StringComparison.Ordinal));
    }

    /// <summary>What all pages have in common: only own addresses, no browser functions, and a crashed page comes back by itself (`lost` is called before).</summary>
    internal static void Limit(CoreWebView2 core, Action lost, Func<Uri, bool> own)
    {
        core.Settings.IsStatusBarEnabled = false;
        core.Settings.AreDefaultContextMenusEnabled = false;
        core.Settings.IsZoomControlEnabled = false;
        core.Settings.AreBrowserAcceleratorKeysEnabled = false;
        core.NavigationStarting += (_, e) => { if (!Uri.TryCreate(e.Uri, UriKind.Absolute, out var uri) || !own(uri)) e.Cancel = true; };
        core.NewWindowRequested += (_, e) => e.Handled = true;
        // The engines are separate processes and keep running meanwhile.
        core.ProcessFailed += (_, e) =>
        {
            if (e.ProcessFailedKind != CoreWebView2ProcessFailedKind.RenderProcessExited) return;
            lost();
            SynchronizationContext.Current!.Post(_ => core.Reload(), null);
        };
    }

    private async Task OpenMetersAsync()
    {
        if (meters is not null || environment is null) return;
        var form = meters = new MeterForm(converter.Meters, converter.Channels.Count, converter.Save);
        form.FormClosed += (_, _) => meters = null;
        converter.Meters.Open = true;
        form.Show();
        try { await form.LoadAsync(environment); }
        catch (Exception ex) { if (!form.IsDisposed) form.Close(); converter.Say("Audio meters: " + ex.Message); return; }
        converter.Save();
    }

    private async Task OpenMatrixAsync(string port)
    {
        if (matrix is not null) { matrix.ShowPort(port); matrix.Activate(); return; }
        if (environment is null) return;
        var form = matrix = new MatrixForm(converter.MatrixWindow, port, (key, field, value) =>
        {
            if (field is not ("matrix" or "audio")) return;
            if (converter.Channels.Find(c => c.Key == key)?.Set(field, value) is { } refused) { converter.Say(refused); matrix?.Resend(); }
            Push();
        });
        form.FormClosed += (_, _) => { matrix = null; if (!closing) converter.Save(); };
        audioAt = Environment.TickCount64;
        var devices = converter.FindAudioAsync();
        form.Show(this);
        try { await form.LoadAsync(environment); }
        catch (Exception ex) { if (!form.IsDisposed) form.Close(); converter.Say("Audio matrix: " + ex.Message); }
        await devices;
    }

    private async Task OpenShareAsync()
    {
        if (share is not null || environment is null) return;
        var form = share = new ShareForm(converter.Share, converter.ShareWindow, converter.Say);
        form.FormClosed += (_, _) => { share = null; if (!closing) converter.Save(); };
        form.Show(this);
        try { await form.LoadAsync(environment); }
        catch (Exception ex) { if (!form.IsDisposed) form.Close(); converter.Say("LANshare: " + ex.Message); }
    }

    private bool Visibly => Visible && WindowState != FormWindowState.Minimized;

    // The levels go their own way, 20 times a second; only while somebody can see them.
    private void PushLevels()
    {
        if (!Visibly) sentLevels = "";
        if (!Visibly && meters is null) return;
        static double[] Decibels(float[] peaks, int count) => [.. peaks.Take(count).Select(peak => Math.Round(Math.Max(-90, 20 * Math.Log10(Math.Max(peak, 1e-5f))), 1))];
        var ports = converter.Channels.ToDictionary(c => c.Key, c => Decibels(c.Levels, c.ReadLevels()));
        var levels = JsonSerializer.Serialize(new { type = "levels", ports });
        meters?.ShowLevels(levels);
        matrix?.ShowLevels(JsonSerializer.Serialize(new
        {
            type = "levels", ports,
            devices = converter.Channels.ToDictionary(c => c.Key, c => c.ReadDevices().Select(d => new { state = d.State, channels = d.Channels, delayMs = d.DelayMs, levels = Decibels(d.Levels, d.Channels) }))
        }));
        if (!ready || !Visibly || levels == sentLevels) return;
        sentLevels = levels;
        Page?.PostWebMessageAsJson(levels);
    }

    private void OnTimer()
    {
        if (Environment.TickCount64 - lastSecond >= 1000) { lastSecond = Environment.TickCount64; _ = converter.TickAsync(); }
        if (matrix is not null && Environment.TickCount64 - audioAt > 4000) { audioAt = Environment.TickCount64; _ = converter.FindAudioAsync(); }
        Push();
    }

    private void Push()
    {
        var state = JsonSerializer.Serialize(Snapshot(), JsonOptions);
        meters?.ShowState(state);
        matrix?.ShowState(state);
        share?.ShowState(state);
        if (!ready || Page is null) return;
        if (state != sentState) { sentState = state; Page.PostWebMessageAsJson(state); }
        if (sentLog != converter.LogVersion)
        {
            sentLog = converter.LogVersion;
            Page.PostWebMessageAsJson(JsonSerializer.Serialize(new { type = "log", entries = converter.Log }, JsonOptions));
        }
        var visible = Visibly;
        foreach (var channel in converter.Channels)
        {
            channel.PreviewWanted = visible;
            if (channel.NewPicture() is { } picture)
                Page.PostWebMessageAsJson(JsonSerializer.Serialize(new { type = "picture", key = channel.Key, data = Convert.ToBase64String(picture) }, JsonOptions));
        }
    }

    private object Snapshot() => new
    {
        type = "state",
        name = AppInfo.Name,
        version = AppInfo.Version,
        scanned = converter.Scanned,
        refreshing = converter.Refreshing,
        busy = converter.Busy,
        problem = converter.Problem,
        message = converter.Message,
        messageId = converter.MessageId,
        searching = converter.Searching,
        searched = converter.Searched,
        sources = converter.Sources,
        sourceErrors = converter.SourceErrors,
        formats = ChannelSettings.OutputFormats,
        meters = meters is not null,
        metersOnTop = converter.Meters.OnTop,
        matrixOpen = matrix is not null,
        audioDevices = converter.AudioDevices,
        update = updater.Version,
        shareOpen = share is not null,
        share = new
        {
            phase = converter.Share.Phase, problem = converter.Share.Problem, gpu = converter.Share.Gpu, addresses = converter.Share.Addresses,
            firewall = converter.Share.Firewall, access = converter.Share.Access, viewers = converter.Share.Viewers
        },
        system = new { cpu = converter.Load.Cpu, ram = converter.Load.Ram, free = converter.Load.FreeRam, high = converter.HighLoad },
        ports = converter.Channels.Select(c => new
        {
            key = c.Key, number = c.Device.Index + 1, name = c.Device.Name, model = c.Device.Model, group = c.Device.Group,
            subDevice = c.Device.SubDevice, subDevices = c.Device.SubDevices, duplex = c.Device.Duplex,
            inputs = c.Device.Inputs, outputs = c.Device.Outputs, capture = c.Device.Capture, playback = c.Device.Playback,
            inUse = c.InUse, passedOn = c.Settings.PassedOn, missing = c.Missing, active = c.Active, phase = c.Phase, status = c.Status, fault = c.Fault, format = c.Format,
            incoming = c.Incoming, sendingAs = c.SendingAs, receivers = c.Receivers, picture = c.Picture, figures = c.Figures,
            cpu = Math.Round(c.CpuPercent, 1), ramMb = c.RamBytes / 1048576, settings = c.Settings
        })
    };

    private async void OnMessage(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        try
        {
            using var document = JsonDocument.Parse(e.WebMessageAsJson);
            var message = document.RootElement;
            string Text(string name) => message.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString()! : "";
            var channel = converter.Channels.Find(c => c.Key == Text("key"));
            string? refused = null;
            switch (Text("cmd"))
            {
                case "ready": ready = true; sentState = sentLevels = ""; sentLog = -1; break;
                case "meters": if (meters is null) await OpenMetersAsync(); else meters.Close(); break;
                case "matrix": if (matrix is null || channel is not null) await OpenMatrixAsync(channel?.Key ?? ""); else matrix.Close(); break;
                case "share": if (share is null) await OpenShareAsync(); else share.Close(); break;
                case "update": updater.Show(); break;
                case "clearLog": converter.ClearLog(); break;
                case "copy": if (Text("text") is { Length: > 0 } text) { Clipboard.SetText(text); converter.Say("Log copied"); } break;
                case "set": refused = channel?.Set(Text("field"), message.GetProperty("value")); break;
                case "connect": refused = channel?.Connect(Text("kind"), Text("source")); break;
                case "start": if (channel is not null && !closing) await channel.StartAsync(); break;
                case "stop": if (channel is not null) await channel.StopAsync(); break;
                case "startAll": await converter.StartAllAsync(); break;
                case "stopAll": await converter.StopAllAsync(); break;
                case "find": await converter.FindSourcesAsync(); break;
                case "open": Open(Text("what")); break;
            }
            if (refused is not null) { converter.Say(refused); sentState = ""; }
            Push();
        }
        catch (Exception ex) { converter.Say(ex.Message); }
    }

    internal static void OpenNdi() => Open("ndi");

    private static void Open(string what)
    {
        // Fixed targets only: the page never hands over an address.
        var target = what switch { "ndi" => "https://ndi.video/", "omt" => Path.Combine(AppContext.BaseDirectory, "OMT-LICENSE.txt"), _ => null };
        if (target is not null) Process.Start(new ProcessStartInfo(target) { UseShellExecute = true });
    }

    private async void OnClosing(object? sender, FormClosingEventArgs e)
    {
        if (closeReady) return;
        // Windows shuts down or a setup replaces the program: never hold that up. The engines end by themselves when this process is gone.
        if (e.CloseReason is CloseReason.WindowsShutDown or CloseReason.TaskManagerClosing) { converter.Save(); return; }
        e.Cancel = true;
        if (closing) return;
        var ports = converter.Channels.Any(c => c.Active);
        // An update was agreed to in its own window, its setup is waiting: no second question.
        if (!updating && (ports || converter.Share.Running) &&
            MessageBox.Show(this, ports && converter.Share.Running ? "Stop all ports and LANshare and exit?" : ports ? "Stop all ports and exit?" : "Stop LANshare and exit?", AppInfo.Name, MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
        closing = true;
        if (!await converter.CloseAsync())
        {
            closing = updating = false;
            MessageBox.Show(this, "Some ports could not be stopped. Check their status before closing.", AppInfo.Name); return;
        }
        updater.Stop(); timer.Stop(); levelTimer.Stop(); closeReady = true; Close();
    }
}
