using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

namespace SdiConverter;

/// <summary>
/// The LANshare window: on top its switch (ui\share.html), below LANshare's own page with addresses, firewall and settings, which it serves
/// on http://localhost only. While LANshare is off there is only the upper part.
/// </summary>
public sealed class ShareForm : Form
{
    private const int StripHeight = 74;
    private static readonly Color Blue = Color.FromArgb(11, 37, 71);
    private readonly WebView2 strip = new() { Dock = DockStyle.Fill, DefaultBackgroundColor = Blue }, setup = new() { Dock = DockStyle.Fill, DefaultBackgroundColor = Blue, Visible = false };
    private readonly Panel upper = new() { Dock = DockStyle.Fill };
    private readonly LanShare share;
    private readonly ShareWindow settings;
    private readonly Action<string> say;
    private string sent = "";
    private bool ready, setupReady;
    private int shownRun;

    public CoreWebView2? Page => strip.CoreWebView2;
    public CoreWebView2? Setup => setup.CoreWebView2;
    public bool PageReady => ready;
    public bool SetupShown => setup.Visible;

    public ShareForm(LanShare share, ShareWindow settings, Action<string> say)
    {
        this.share = share; this.settings = settings; this.say = say;
        Text = "LANshare · " + AppInfo.Name;
        BackColor = Blue;
        ShowInTaskbar = false; // as with the meters: never taken for the main window when the program is started a second time
        MinimizeBox = MaximizeBox = false;
        StartPosition = FormStartPosition.Manual;
        upper.Controls.Add(strip);
        Controls.Add(setup); // docking goes from the last to the first: the part that fills comes first
        Controls.Add(upper);
        Load += (_, _) => Place();
        FormClosing += (_, _) => (settings.Left, settings.Top) = (Left, Top);
    }

    private void Place()
    {
        var scale = DeviceDpi / 96f;
        var saved = new Point(settings.Left, settings.Top);
        var known = saved != Point.Empty && Screen.AllScreens.Any(s => s.WorkingArea.Contains(new Rectangle(saved, new Size(200, 60))));
        var area = Screen.FromPoint(known ? saved : Cursor.Position).WorkingArea;
        MinimumSize = new Size((int)(560 * scale), (int)(320 * scale));
        var size = SizeFromClientSize(new Size((int)(840 * scale), (int)((StripHeight + 800) * scale)));
        Size = new Size(Math.Min(size.Width, area.Width), Math.Min(size.Height, area.Height));
        Location = known ? new Point(Math.Min(saved.X, area.Right - Width), Math.Min(saved.Y, area.Bottom - Height))
            : new Point(area.Left + (area.Width - Width) / 2, area.Top + (area.Height - Height) / 2);
    }

    public async Task LoadAsync(CoreWebView2Environment environment)
    {
        await strip.EnsureCoreWebView2Async(environment);
        MainForm.Prepare(strip.CoreWebView2, () => ready = false);
        strip.CoreWebView2.WebMessageReceived += async (_, e) =>
        {
            try
            {
                using var document = JsonDocument.Parse(e.WebMessageAsJson);
                switch (document.RootElement.GetProperty("cmd").GetString())
                {
                    case "ready": ready = true; sent = ""; break;
                    case "on": share.Start(); break;
                    case "off": await share.StopAsync(); break;
                }
            }
            catch (Exception ex) { say("LANshare: " + ex.Message); }
        };
        strip.CoreWebView2.Navigate(MainForm.Host + "share.html");
        // Control.Visible must be true once for the WebView2 to be created; it stays behind the upper part until LANshare runs.
        await setup.EnsureCoreWebView2Async(environment);
        MainForm.Limit(setup.CoreWebView2, () => { }, uri => uri is { Scheme: "http", Host: "localhost" });
        setup.CoreWebView2.NewWindowRequested += (_, e) =>
        {
            if (Uri.TryCreate(e.Uri, UriKind.Absolute, out var uri) && uri is { Scheme: "https", Host: "ndi.video" }) MainForm.OpenNdi();
        };
        setupReady = true;
    }

    public void ShowState(string state)
    {
        if (setupReady && !IsDisposed)
        {
            var on = share.Phase == "on";
            if (on && shownRun != share.Run)
            {
                shownRun = share.Run;
                setup.CoreWebView2.Navigate($"http://localhost:{share.Port}/setup");
            }
            if (setup.Visible != on)
            {
                SuspendLayout();
                upper.Dock = on ? DockStyle.Top : DockStyle.Fill;
                upper.Height = (int)(StripHeight * DeviceDpi / 96f);
                setup.Visible = on;
                ResumeLayout();
            }
        }
        if (!ready || state == sent) return;
        sent = state;
        Page!.PostWebMessageAsJson(state);
    }
}
