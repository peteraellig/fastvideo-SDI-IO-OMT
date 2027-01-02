using System.IO.MemoryMappedFiles;

namespace SdiConverter;

/// <summary>
/// Shared memory in which an engine leaves its small live pictures and the audio levels (layout: src/preview.h). Not a pipe on purpose: a window that is
/// slow or busy can never hold up an engine.
/// </summary>
public sealed class PreviewMemory : IDisposable
{
    private const int Size = 128 * 1024, HeaderSize = 96, DeviceSize = 80, Devices = Size - 9 * DeviceSize;
    private const uint Magic = 0x32565053;

    private readonly MemoryMappedFile file;
    private readonly MemoryMappedViewAccessor view;
    private int seen;
    private bool wanted;

    public string Name { get; } = $@"Local\SDIConverter2-Preview-{Guid.NewGuid():N}";

    public PreviewMemory()
    {
        file = MemoryMappedFile.CreateNew(Name, Size);
        view = file.CreateViewAccessor();
        view.Write(0, Magic);
    }

    /// <summary>false while nobody looks: the engine then makes no pictures.</summary>
    public bool Wanted
    {
        get => wanted;
        set { if (wanted != value) { wanted = value; view.Write(4, value ? 1 : 0); } }
    }

    /// <summary>The newest picture as JPEG, or null when there is none since the last call.</summary>
    public byte[]? ReadNew()
    {
        var before = view.ReadInt32(8);
        if (before == seen || (before & 1) != 0) return null;
        Thread.MemoryBarrier();
        var length = view.ReadInt32(12);
        if (length is <= 0 or > Devices - HeaderSize) return null;
        var data = new byte[length];
        view.ReadArray(HeaderSize, data, 0, length);
        Thread.MemoryBarrier();
        if (view.ReadInt32(8) != before) return null; // overwritten meanwhile; the next call gets the newer one
        seen = before;
        return data;
    }

    /// <summary>Reads the peak levels (1 = full scale) into `levels`. Returns how many channels arrive, and a counter that stands still when no sound comes.</summary>
    public (int Channels, int Blocks) ReadLevels(float[] levels)
    {
        view.ReadArray(24, levels, 0, 16);
        return (Math.Clamp(view.ReadInt32(20), 0, 16), view.ReadInt32(16));
    }

    /// <summary>The audio devices of the matrix: 0 to 7 the sources in their order, 8 the target.</summary>
    public DeviceReport ReadDevice(int index)
    {
        var at = Devices + index * DeviceSize;
        var levels = new float[16];
        view.ReadArray(at + 16, levels, 0, 16);
        return new(view.ReadInt32(at), Math.Clamp(view.ReadInt32(at + 4), 0, 16), view.ReadInt32(at + 8), view.ReadInt32(at + 12), levels);
    }

    public void Dispose() { view.Dispose(); file.Dispose(); }
}
