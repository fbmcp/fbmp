// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmp;

/// <summary>
/// The parser plugins of this process, shared by every run and every check. fbmp's parser
/// registry is process-wide (docs/features/native-interop.md): if each run loaded and unloaded its own copy,
/// two runs with the same plugin would clash, and one run's unload would remove the parsers of
/// the other. Here each plugin file is loaded once and unloaded when its last user is done.
/// </summary>
public static class FbmpPluginRegistry
{
    private static readonly object Gate = new();
    private static readonly Dictionary<string, Entry> Loaded = new(PathComparer);

    private sealed class Entry(FbmpPlugin plugin)
    {
        public FbmpPlugin Plugin { get; } = plugin;
        public int Users { get; set; }
    }

    private static StringComparer PathComparer =>
        OperatingSystem.IsWindows() || OperatingSystem.IsMacOS() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal;

    /// <summary>
    /// Loads a plugin file, or a folder of <c>fbmp_*</c> plugin files, or shares the copy already
    /// loaded. Dispose the result when done. Throws <see cref="FbmpException"/> if it cannot load.
    /// </summary>
    public static Use Acquire(string path)
    {
        string full = Path.GetFullPath(path);
        lock (Gate)
        {
            if (!Loaded.TryGetValue(full, out Entry? entry))
            {
                FbmpPlugin plugin = Directory.Exists(full) ? FbmpPlugin.LoadDirectory(full) : FbmpPlugin.Load(full);
                entry = new Entry(plugin);
                Loaded[full] = entry;
            }
            entry.Users++;
            return new Use(full, entry.Plugin.ParserNames);
        }
    }

    /// <summary>How many plugin files are loaded now.</summary>
    public static int Count
    {
        get
        {
            lock (Gate) return Loaded.Count;
        }
    }

    private static void Release(string full)
    {
        lock (Gate)
        {
            if (!Loaded.TryGetValue(full, out Entry? entry)) return;
            if (--entry.Users == 0)
            {
                Loaded.Remove(full);
                entry.Plugin.Dispose();
            }
        }
    }

    /// <summary>One user's hold on a loaded plugin.</summary>
    public sealed class Use : IDisposable
    {
        private string? _path;

        internal Use(string path, IReadOnlyList<string> parserNames)
        {
            _path = path;
            ParserNames = parserNames;
        }

        public IReadOnlyList<string> ParserNames { get; }

        public void Dispose()
        {
            string? path = Interlocked.Exchange(ref _path, null);
            if (path is not null) Release(path);
        }
    }
}
