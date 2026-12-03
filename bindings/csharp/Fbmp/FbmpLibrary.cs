// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Reflection;
using System.Runtime.InteropServices;

namespace Fbmp;

/// <summary>
/// Finds libfbmp: the file in FBMP_LIBRARY, then <c>runtimes/&lt;rid&gt;/native/</c> next to the program, then .NET's own
/// search (the program's folder, system paths). A host sets FBMP_LIBRARY before the first call to pick another file.
/// </summary>
public static class FbmpLibrary
{
    /// <summary>The library name used by the P/Invoke declarations.</summary>
    public const string Name = "fbmp";

    /// <summary>The environment variable that names the library file to load.</summary>
    public const string EnvironmentVariable = "FBMP_LIBRARY";

    private static int _registered;

    /// <summary>The runtime identifier of the <c>runtimes/&lt;rid&gt;/native/</c> folder, such as osx-arm64.</summary>
    public static string RuntimeIdentifier { get; } = GetRuntimeIdentifier();

    /// <summary>The library's file name on this platform, such as libfbmp.dylib.</summary>
    public static string FileName { get; } =
        OperatingSystem.IsWindows() ? "fbmp.dll" : OperatingSystem.IsMacOS() ? "libfbmp.dylib" : "libfbmp.so";

    internal static void Register()
    {
        if (Interlocked.Exchange(ref _registered, 1) == 0)
        {
            NativeLibrary.SetDllImportResolver(typeof(FbmpLibrary).Assembly, Resolve);
        }
    }

    private static nint Resolve(string name, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (name != Name)
        {
            return 0;
        }
        string? custom = Environment.GetEnvironmentVariable(EnvironmentVariable);
        if (!string.IsNullOrEmpty(custom))
        {
            // A file that was asked for by name must load; falling back to another copy would hide the mistake.
            return NativeLibrary.Load(custom);
        }
        string bundled = Path.Combine(AppContext.BaseDirectory, "runtimes", RuntimeIdentifier, "native", FileName);
        return File.Exists(bundled) && NativeLibrary.TryLoad(bundled, out nint handle) ? handle : 0;
    }

    private static string GetRuntimeIdentifier()
    {
        string os = OperatingSystem.IsWindows() ? "win" : OperatingSystem.IsMacOS() ? "osx" : "linux";
        string arch = RuntimeInformation.ProcessArchitecture switch
        {
            Architecture.X64 => "x64",
            Architecture.Arm64 => "arm64",
            Architecture other => other.ToString().ToLowerInvariant(),
        };
        return $"{os}-{arch}";
    }
}
