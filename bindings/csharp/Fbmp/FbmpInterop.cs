// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Mirror of fbmp's C API (include/fbmp/fbmp_c.h, include/fbmp/types_c.h).
// Field order and types match the C structs exactly; tests compare them
// against scripts/abi_probe.c. C enums are int.
using System.Runtime.InteropServices;

namespace Fbmp;

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmpStrNative
{
    public byte* Data;
    public nuint Size;

    public readonly ReadOnlySpan<byte> Span => Data is null ? default : new ReadOnlySpan<byte>(Data, checked((int)Size));
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmpRecordNative
{
    public long TimestampNs;
    public ushort TimeFlags;
    public byte Flags;
    public FbmpStrNative Raw;
    public ulong ByteOffset;
    public ulong LineNumber;
    public uint InputIndex;
    public uint AttributeCount;
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmpOptionsNative
{
    public int CopyStrings;
    public int LineNumbers;
    public int Multiline;
    public int KeepMalformed;
    public int AssumeSorted;
    public int DefaultYear;
    public ulong MaxRecords;
    public int Encoding;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmpContextOptionsNative
{
    public int Threads;
    public ulong MemoryBudget;
    public int MaxCpuPercent;
    public int MemoryBudgetPercent;
    public ulong MaxMemoryBudget;
    public byte* LicensePath;
    public byte* LicenseText;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmpLicenseInfoNative
{
    public uint Size;
    public int State;
    public int Usable;
    public int InGrace;
    public int ExpiringSoon;
    public int Status;
    public int MaxMajor;
    public long ExpiresAt;
    public long GraceEndsAt;
    public fixed byte Customer[128];
    public fixed byte LicenseId[64];
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmpInputDescNative
{
    public int Kind;
    public byte* Path;
    public ulong* Offsets;
    public ulong* Lengths;
    public nuint RangeCount;
    public ulong Offset;
    public ulong Length;
    public int Codec;
    public ulong UncompressedSize;
    public uint Crc32;
    public ulong SourceId;
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmpSpanNative
{
    public uint Offset;
    public uint Length;
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmpAttrSpanNative
{
    public FbmpSpanNative Key;
    public FbmpSpanNative Value;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmpBatchViewNative
{
    public nuint Count;
    public uint InputIndex;
    public long* TimestampsNs;
    public ushort* TimeFlags;
    public byte* RecordFlags;
    public FbmpSpanNative* Raw;
    public ulong* ByteOffsets;
    public ulong* LineNumbers;
    public uint* AttrBegin;
    public uint* AttrCount;
    public FbmpAttrSpanNative* Attributes;
    public nuint AttributeTotal;
    public byte* Base;
    public byte* Heap;
}

internal static unsafe partial class FbmpNative
{
    private const string Lib = FbmpLibrary.Name;

    static FbmpNative() => FbmpLibrary.Register();

    [LibraryImport(Lib)] internal static partial void fbmp_options_init(FbmpOptionsNative* options);
    [LibraryImport(Lib)] internal static partial byte* fbmp_version();
    [LibraryImport(Lib)] internal static partial byte* fbmp_status_name(int status);

    [LibraryImport(Lib)] internal static partial void fbmp_context_options_init(FbmpContextOptionsNative* options);
    [LibraryImport(Lib)] internal static partial nint fbmp_context_create_with(FbmpContextOptionsNative* options);
    [LibraryImport(Lib)] internal static partial int fbmp_context_threads(nint ctx);
    [LibraryImport(Lib)] internal static partial ulong fbmp_context_memory_budget(nint ctx);
    [LibraryImport(Lib)] internal static partial int fbmp_context_max_cpu_percent(nint ctx);
    [LibraryImport(Lib)] internal static partial int fbmp_context_license_info(nint ctx, FbmpLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial int fbmp_verify_license(byte* token, FbmpLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial void fbmp_context_destroy(nint ctx);

    [LibraryImport(Lib)] internal static partial nint fbmp_filter_all();
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_none();
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_time_range(long fromNs, long toNs);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_text(int textOp, byte* value, nuint valueSize, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_attribute(byte* key, int textOp, byte* value, nuint valueSize, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_regex(byte* key, byte* pattern, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_and(nint a, nint b);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_or(nint a, nint b);
    [LibraryImport(Lib)] internal static partial nint fbmp_filter_not(nint a);
    [LibraryImport(Lib)] internal static partial void fbmp_filter_destroy(nint f);

    [LibraryImport(Lib)]
    internal static partial int fbmp_session_create(
        nint ctx, byte* parserName, byte** config, nuint configPairs, nint filter, FbmpOptionsNative* options, out nint session);
    [LibraryImport(Lib)]
    internal static partial int fbmp_session_create_tagged(
        nint ctx, byte* parserName, byte** config, nuint configPairs, nint filter, nint* tags, nuint tagCount,
        FbmpOptionsNative* options, out nint session);
    [LibraryImport(Lib)] internal static partial nuint fbmp_session_tag_count(nint s);
    [LibraryImport(Lib)]
    internal static partial int fbmp_session_create_explain(
        nint ctx, byte* parserName, byte** config, nuint configPairs, nint filter, nint* tags, nuint tagCount,
        nint* probes, nuint probeCount, ulong recordLimit, FbmpOptionsNative* options, out nint session);
    [LibraryImport(Lib)] internal static partial nuint fbmp_session_probe_count(nint s);
    [LibraryImport(Lib)] internal static partial int fbmp_session_is_explain(nint s);
    [LibraryImport(Lib)] internal static partial void fbmp_session_destroy(nint s);

    [LibraryImport(Lib)] internal static partial int fbmp_unregister_parser(byte* name);
    [LibraryImport(Lib)] internal static partial int fbmp_parser_exists(byte* name);

    [LibraryImport(Lib)] internal static partial int fbmp_plugin_load(byte* path, out nint plugin);
    [LibraryImport(Lib)] internal static partial int fbmp_plugin_load_dir(byte* dir, out nint plugin);
    [LibraryImport(Lib)] internal static partial nuint fbmp_plugin_parser_count(nint p);
    [LibraryImport(Lib)] internal static partial byte* fbmp_plugin_parser_name(nint p, nuint index);
    [LibraryImport(Lib)] internal static partial void fbmp_plugin_unload(nint p);

    [LibraryImport(Lib)] internal static partial nint fbmp_session_parse_file(nint s, byte* path, ulong sourceId);
    [LibraryImport(Lib)] internal static partial nint fbmp_session_parse_files(nint s, byte** paths, nuint count);
    [LibraryImport(Lib)] internal static partial nint fbmp_session_parse_memory(nint s, byte* name, void* data, nuint size, ulong sourceId);
    [LibraryImport(Lib)]
    internal static partial nint fbmp_session_parse_ranges(
        nint s, byte* archivePath, ulong* offsets, ulong* lengths, nuint count, ulong sourceId);
    [LibraryImport(Lib)]
    internal static partial nint fbmp_session_parse_compressed(
        nint s, byte* archivePath, ulong offset, ulong length, int codec, ulong uncompressedSize, uint crc32, ulong sourceId);
    [LibraryImport(Lib)]
    internal static partial nint fbmp_session_parse_inputs(nint s, FbmpInputDescNative* inputs, nuint count);

    [LibraryImport(Lib)] internal static partial nint fbmp_stream_open(nint s, byte* name, ulong sourceId);
    [LibraryImport(Lib)] internal static partial int fbmp_stream_feed(nint st, void* data, nuint size, ulong offset, int last);
    [LibraryImport(Lib)] internal static partial nint fbmp_stream_finish(nint st);
    [LibraryImport(Lib)] internal static partial void fbmp_stream_abort(nint st);

    [LibraryImport(Lib)] internal static partial int fbmp_results_status(nint r);
    [LibraryImport(Lib)] internal static partial nuint fbmp_results_count(nint r);
    [LibraryImport(Lib)] internal static partial int fbmp_results_get(nint r, nuint index, FbmpRecordNative* record);
    [LibraryImport(Lib)]
    internal static partial int fbmp_results_attribute(nint r, nuint index, nuint attribute, FbmpStrNative* key, FbmpStrNative* value);
    [LibraryImport(Lib)] internal static partial nuint fbmp_results_batch_count(nint r);
    [LibraryImport(Lib)] internal static partial int fbmp_results_batch(nint r, nuint batchIndex, FbmpBatchViewNative* outView);
    [LibraryImport(Lib)] internal static partial ulong* fbmp_results_batch_tags(nint r, nuint batchIndex);
    [LibraryImport(Lib)] internal static partial ulong* fbmp_results_batch_probes(nint r, nuint batchIndex, out nuint words);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_tag_mask(nint r, nuint index);
    [LibraryImport(Lib)] internal static partial nuint fbmp_results_input_count(nint r);
    [LibraryImport(Lib)] internal static partial int fbmp_results_input_status(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_matched(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_bytes(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_seen(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_malformed(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_bytes_skipped(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial ulong fbmp_results_input_tagged(nint r, nuint input);
    [LibraryImport(Lib)] internal static partial void fbmp_results_destroy(nint r);

    internal static string Version() => Utf8Arena.Read(fbmp_version());

    internal static string StatusName(int status) => Utf8Arena.Read(fbmp_status_name(status));
}
