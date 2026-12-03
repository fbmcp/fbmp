// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmp;

/// <summary>
/// Parser plugin files. fbmp's parser registry is process-wide, so a loaded plugin's
/// parsers are visible to every session in the process (docs/features/native-interop.md).
/// </summary>
public sealed unsafe class FbmpPlugin : IDisposable
{
    private readonly FbmpPluginHandle _handle;

    private FbmpPlugin(FbmpPluginHandle handle)
    {
        _handle = handle;
        nint p = handle.DangerousGetHandle();
        int n = checked((int)FbmpNative.fbmp_plugin_parser_count(p));
        var names = new string[n];
        for (int i = 0; i < n; i++)
        {
            names[i] = Utf8Arena.Read(FbmpNative.fbmp_plugin_parser_name(p, (nuint)i));
        }
        ParserNames = names;
    }

    /// <summary>The parser names the plugin added.</summary>
    public IReadOnlyList<string> ParserNames { get; }

    /// <summary>Loads one plugin file and registers its parsers, all or nothing.</summary>
    public static FbmpPlugin Load(string path)
    {
        using var arena = new Utf8Arena();
        int status = FbmpNative.fbmp_plugin_load(arena.Str(path), out nint p);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, $"Cannot load the fbmp plugin '{path}'");
        }
        return new FbmpPlugin(HandleExtensions.Wrap<FbmpPluginHandle>(p));
    }

    /// <summary>Loads every <c>fbmp_*</c> plugin file in a folder, all or nothing.</summary>
    public static FbmpPlugin LoadDirectory(string dir)
    {
        using var arena = new Utf8Arena();
        int status = FbmpNative.fbmp_plugin_load_dir(arena.Str(dir), out nint p);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, $"Cannot load the fbmp plugins in '{dir}'");
        }
        return new FbmpPlugin(HandleExtensions.Wrap<FbmpPluginHandle>(p));
    }

    /// <summary>Removes the plugin's parsers. Sessions already made keep working.</summary>
    public void Dispose() => _handle.Dispose();
}
