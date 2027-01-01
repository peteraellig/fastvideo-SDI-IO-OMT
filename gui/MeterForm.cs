using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

namespace SdiConverter;

/// <summary>
/// The floating window with the audio levels of all ports (ui\meters.html). It has no taskbar button and stays when the main window is
/// minimised. It only shows what the main window hands over.
/// </summary>
public sealed class MeterForm : Form
{
    private readonly WebView2 web = new() { Dock = DockStyle.Fill, DefaultBackgroundColor = Color.FromArgb(11, 37, 71) };
    private readonly MeterWindow settings;
    private readonly Action save;
    private string sentState = "", sentLevels = "";
    private bool ready;

    public CoreWebView2? Page => web.CoreWebView2;
    public bool PageReady => ready;

    public MeterForm(MeterWindow settings, int ports, Action save)
    {
        this.settings = settings;
        this.save = save;
        Text = "Audio meters · " + AppInfo.Name;
        BackColor = Color.FromArgb(11, 37, 71);
        FormBorderStyle = FormBorderStyle.SizableToolWindow;
        ShowInTaskbar = false; // also keeps it from being taken for the main window when the program is started a second time
        TopMost = settings.OnTop;
        StartPosition = FormStartPosition.Manual;
        Controls.Add(web);
        Load += (_, _) => Place(ports);
        ResizeEnd += (_, _) => Remember();
        FormClosing += (_, e) => { Remember(); if (e.CloseReason == CloseReason.UserClosing) { settings.Open = false; save(); } };
    }

    private void Place(int ports)
    {
        var scale = DeviceDpi / 96f;
        MinimumSize = new Size((int)(420 * scale), (int)(240 * scale));
        var saved = new Rectangle(settings.Left, settings.Top, settings.Width, settings.Height);
        // A place on a screen that is not connected any more does not count.
        if (saved.Width > 0 && Screen.AllScreens.Any(s => Rectangle.Intersect(s.WorkingArea, saved) is { Width: > 100, Height: > 60 })) { Bounds = saved; return; }
        var area = Screen.FromPoint(Cursor.Position).WorkingArea;
        Size = new Size(Math.Min((int)(1240 * scale), area.Width), Math.Min((int)((ports > 4 ? 560 : 320) * scale), area.Height));
        Location = new Point(area.Right - Width - 20, area.Bottom - Height - 20);
    }

    private void Remember()
    {
        if (WindowState != FormWindowState.Normal) return;
        (settings.Left, settings.Top, settings.Width, settings.Height) = (Left, Top, Width, Height);
    }

    public async Task LoadAsync(CoreWebView2Environment environment)
    {
        await web.EnsureCoreWebView2Async(environment);
        MainForm.Prepare(web.CoreWebView2, () => ready = false);
        web.CoreWebView2.WebMessageReceived += (_, e) =>
        {
            using var document = JsonDocument.Parse(e.WebMessageAsJson);
            switch (document.RootElement.GetProperty("cmd").GetString())
            {
                case "ready": ready = true; sentState = sentLevels = ""; break;
                case "onTop": TopMost = settings.OnTop = document.RootElement.GetProperty("value").GetBoolean(); sentState = ""; save(); break;
            }
        };
        web.CoreWebView2.Navigate(MainForm.Host + "meters.html");
    }

    public void ShowState(string state)
    {
        if (!ready || state == sentState) return;
        sentState = state;
        Page!.PostWebMessageAsJson(state);
    }

    public void ShowLevels(string levels)
    {
        if (!ready || levels == sentLevels) return;
        sentLevels = levels;
        Page!.PostWebMessageAsJson(levels);
    }
}
