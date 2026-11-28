// Author: Ioannis Brant-Ioannidis

// C# declarations of fbmp's C API (fbmp/fbmp_c.h) and of the parser plugin
// ABI (fbmp/plugin.h). Every struct here is blittable and has the same
// layout as its C struct, so it is passed by pointer with no marshalling.

using System;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;

namespace Fbmp.Interop;

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmpStr
{
    public byte* Data;
    public nuint Size;
    public ReadOnlySpan<byte> Span => new(Data, checked((int)Size));
}

[StructLayout(LayoutKind.Sequential)]
public struct FbmpParseSpec
{
    public uint StructSize;
    public uint Fields; // FBMP_WANT_* bits.
    public int Multiline;
    public int DefaultYear;
    public ulong MaxRecordBytes;
}

[StructLayout(LayoutKind.Sequential)]
public struct FbmpParserCaps
{
    public uint StructSize;
    public int Multiline;
    public int Splittable;
    public int RawFieldText;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmpBlock
{
    public uint StructSize;
    public byte* Begin;
    public byte* End;
    public byte* ReadableEnd;
    public ulong FirstLine;
    public FbmpParseSpec* Spec;
    public void* ThreadState;
    public void* InputState;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmpSinkApi
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, ulong, void> Begin;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, void> SetRaw;
    public delegate* unmanaged[Cdecl]<void*, long, ushort, void> SetTime;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, byte*, nuint, void> AddAttribute;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, int, byte*, nuint, int, void> AddAttributeOwned;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, byte*, nuint, int, void> AddAttributeFixedKey;
    public delegate* unmanaged[Cdecl]<void*, FbmpStr*, nuint, void> AddAttributes;
    public delegate* unmanaged[Cdecl]<void*, void> MarkTruncated;
    public delegate* unmanaged[Cdecl]<void*, void> Commit;
    public delegate* unmanaged[Cdecl]<void*, void> CommitMalformed;
    public delegate* unmanaged[Cdecl]<void*, void> Discard;
    public delegate* unmanaged[Cdecl]<void*, int> Stopped;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmpParserVtable
{
    public uint StructSize;
    public delegate* unmanaged[Cdecl]<void*, FbmpStr*, nuint, void**, int> Create;
    public delegate* unmanaged[Cdecl]<void*, FbmpBlock*, FbmpSinkApi*, void*, void> ParseBlock;
    public delegate* unmanaged[Cdecl]<void*, void> Destroy;
    public delegate* unmanaged[Cdecl]<void*, FbmpParserCaps*, void> Caps;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, FbmpParseSpec*, void**, nuint*, int> BeginInput;
    public delegate* unmanaged[Cdecl]<void*, void*> NewThreadState;
    public delegate* unmanaged[Cdecl]<void*, void*, void> DestroyState;
    public delegate* unmanaged[Cdecl]<void*, byte*, nuint, int> IsRecordStart;
    public delegate* unmanaged[Cdecl]<void*, void> Release;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmpHostApi
{
    public uint StructSize;
    public uint AbiVersion;
    public byte* FbmpVersion;
    public void* RegisterParser; // Only used by plugin files.
    public delegate* unmanaged[Cdecl]<byte*, nuint, int, int, long*, ushort*, nuint*, int> ParseTime;
    public delegate* unmanaged[Cdecl]<byte*, nuint, ulong*, nuint*, int> ParseUint64;
}

[StructLayout(LayoutKind.Sequential)]
public struct FbmpRecord
{
    public long TimestampNs;
    public ushort TimeFlags;
    public byte Flags;
    public FbmpStr Raw;
    public ulong ByteOffset;
    public ulong LineNumber;
    public uint InputIndex;
    public uint AttributeCount;
}

public static unsafe class Native
{
    public const string Library = "fbmp";
    public const int Ok = 0;
    public const uint AbiVersion = 1;
    public const uint WantTimestamp = 1, WantAttributes = 2;
    public const int TimeIso8601 = 0;

    // Finds the fbmp library from FBMP_LIBRARY (a full path), else by name.
    static Native()
    {
        NativeLibrary.SetDllImportResolver(typeof(Native).Assembly,
            (name, assembly, path) =>
            {
                string? file = Environment.GetEnvironmentVariable("FBMP_LIBRARY");
                if (name == Library && !string.IsNullOrEmpty(file) && File.Exists(file))
                    return NativeLibrary.Load(file);
                return IntPtr.Zero;
            });
    }

    public static void EnsureLoaded() { }

    [DllImport(Library)] public static extern byte* fbmp_version();
    [DllImport(Library)] public static extern FbmpHostApi* fbmp_plugin_host();
    [DllImport(Library)] public static extern int fbmp_register_parser(byte* name, FbmpParserVtable* vtable, void* user);
    [DllImport(Library)] public static extern int fbmp_unregister_parser(byte* name);
    [DllImport(Library)] public static extern void* fbmp_context_create(int threads);
    [DllImport(Library)] public static extern void fbmp_context_destroy(void* ctx);
    [DllImport(Library)] public static extern int fbmp_session_create(void* ctx, byte* parser, byte** config, nuint pairs, void* filter, void* options, void** session);
    [DllImport(Library)] public static extern void fbmp_session_destroy(void* session);
    [DllImport(Library)] public static extern void* fbmp_session_parse_memory(void* session, byte* name, void* data, nuint size, ulong sourceId);
    [DllImport(Library)] public static extern void* fbmp_filter_attribute(byte* key, int op, byte* value, nuint valueSize, int caseInsensitive);
    [DllImport(Library)] public static extern void fbmp_filter_destroy(void* filter);
    [DllImport(Library)] public static extern int fbmp_results_status(void* results);
    [DllImport(Library)] public static extern nuint fbmp_results_count(void* results);
    [DllImport(Library)] public static extern int fbmp_results_get(void* results, nuint index, FbmpRecord* record);
    [DllImport(Library)] public static extern int fbmp_results_attribute(void* results, nuint index, nuint attribute, FbmpStr* key, FbmpStr* value);
    [DllImport(Library)] public static extern void fbmp_results_destroy(void* results);
}
