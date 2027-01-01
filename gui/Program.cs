using System.Runtime.InteropServices;

namespace SdiConverter;

internal static class Program
{
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] private static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr window);

    [STAThread]
    private static void Main()
    {
        ApplicationConfiguration.Initialize();
        // Two windows would overwrite each other's settings and fight for the ports: a second start shows the open one.
        using var single = new Mutex(true, @"Local\SDIConverter2.SingleInstance", out var first);
        if (!first)
        {
            using var own = System.Diagnostics.Process.GetCurrentProcess();
            foreach (var other in System.Diagnostics.Process.GetProcessesByName(own.ProcessName))
                using (other)
                    if (other.Id != own.Id && other.SessionId == own.SessionId && other.MainWindowHandle != IntPtr.Zero)
                    {
                        if (IsIconic(other.MainWindowHandle)) ShowWindow(other.MainWindowHandle, 9);
                        SetForegroundWindow(other.MainWindowHandle);
                    }
            return;
        }
        Application.Run(new MainForm(new Converter(ChannelConfiguration.Load())));
    }
}
