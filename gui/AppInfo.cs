namespace SdiConverter;

/// <summary>The visible name of the program lives here only. The exe is fastvideo-io-sdi-omt.exe; the settings folder keeps the earlier name "SDI Converter 2", so an update finds everything again.</summary>
internal static class AppInfo
{
    public const string Name = "FastVideo IO-SDI-OMT";
    public static string Version => typeof(AppInfo).Assembly.GetName().Version?.ToString() ?? "";
}
