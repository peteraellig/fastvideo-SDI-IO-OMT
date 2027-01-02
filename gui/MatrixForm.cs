using System.Text.Json;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

namespace SdiConverter;

/// <summary>The window with the audio matrix (ui\matrix.html). It shows what the main window hands over and sends changes back to it.</summary>
public sealed class MatrixForm : Form
{
    private readonly WebView2 web = new() { Dock = DockStyle.Fill, DefaultBackgroundColor = Color.FromArgb(11, 37, 71) };
    private readonly MeterWindow settings;
    private readonly Action<string, string, JsonElement> set;
    private string sentState = "", sentLevels = "", port;
    private bool ready;

    public CoreWebView2? Page => web.CoreWebView2;
    public bool PageReady => ready;

    /// <param name="port">Key of the port to show first, or empty.</param>
    public MatrixForm(MeterWindow settings, string port, Action<string, string, JsonElement> set)
    {
        this.settings = settings;
        this.port = port;
        this.set = set;
        Text = "Audio matrix · " + AppInfo.Name;
        BackColor = Color.FromArgb(11, 37, 71);
        ShowInTaskbar = false; // also keeps it from being taken for the main window when the program is started a second time
        MinimizeBox = false;
        StartPosition = FormStartPosition.Manual;
        try { Icon = new Icon(Path.Combine(AppContext.BaseDirectory, "Branding", "sdi_converter.ico")); } catch (Exception ex) when (ex is IOException or ArgumentException) { }
        Controls.Add(web);
        Load += (_, _) => Place();
        ResizeEnd += (_, _) => Remember();
        FormClosing += (_, _) => Remember();
    }

    private void Place()
    {
        var scale = DeviceDpi / 96f;
        MinimumSize = new Size((int)(820 * scale), (int)(420 * scale));
        var saved = new Rectangle(settings.Left, settings.Top, settings.Width, settings.Height);
        if (saved.Width > 0 && Screen.AllScreens.Any(s => Rectangle.Intersect(s.WorkingArea, saved) is { Width: > 100, Height: > 60 })) { Bounds = saved; return; }
        var area = Screen.FromControl(Owner ?? this).WorkingArea;
        Size = new Size(Math.Min((int)(1040 * scale), area.Width), Math.Min((int)(800 * scale), area.Height));
        Location = new Point(area.Left + (area.Width - Width) / 2, area.Top + (area.Height - Height) / 2);
    }

    private void Remember()
    {
        if (WindowState == FormWindowState.Normal) (settings.Left, settings.Top, settings.Width, settings.Height) = (Left, Top, Width, Height);
    }

    public async Task LoadAsync(CoreWebView2Environment environment)
    {
        await web.EnsureCoreWebView2Async(environment);
        MainForm.Prepare(web.CoreWebView2, () => ready = false);
        web.CoreWebView2.WebMessageReceived += (_, e) =>
        {
            using var document = JsonDocument.Parse(e.WebMessageAsJson);
            var message = document.RootElement;
            switch (message.GetProperty("cmd").GetString())
            {
                case "ready": ready = true; sentState = sentLevels = ""; ShowPort(port); break;
                case "set": set(message.GetProperty("key").GetString() ?? "", message.GetProperty("field").GetString() ?? "", message.GetProperty("value")); break;
            }
        };
        web.CoreWebView2.Navigate(MainForm.Host + "matrix.html");
    }

    public void ShowPort(string key)
    {
        port = key;
        if (ready) Page!.PostWebMessageAsJson(JsonSerializer.Serialize(new { type = "port", key }));
    }

    /// <summary>A change was refused: the page has to show what is really set.</summary>
    public void Resend() => sentState = "";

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
