// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Buffers;

namespace Fbmp;

/// <summary>Session options. Every field of <c>fbmp_options</c>; defaults are fbmp's own.</summary>
public sealed record FbmpSessionOptions
{
    public bool CopyStrings { get; init; }
    public bool LineNumbers { get; init; } = true;
    public bool Multiline { get; init; } = true;
    public bool KeepMalformed { get; init; }
    public bool AssumeSorted { get; init; }

    /// <summary>0 means the current year.</summary>
    public int DefaultYear { get; init; }

    /// <summary>0 means no limit.</summary>
    public ulong MaxRecords { get; init; }

    public FbmpEncoding Encoding { get; init; }
}

/// <summary>Describes one input for <see cref="FbmpSession.ParseInputs"/>.</summary>
public sealed record FbmpInputDesc
{
    public FbmpInputKind Kind { get; init; }
    public required string Path { get; init; }
    public IReadOnlyList<(ulong Offset, ulong Length)>? Ranges { get; init; }
    public ulong Offset { get; init; }
    public ulong Length { get; init; }
    public FbmpCodec Codec { get; init; }
    public ulong UncompressedSize { get; init; }
    public uint Crc32 { get; init; }
    public ulong SourceId { get; init; }

    public static FbmpInputDesc File(string path, ulong sourceId = 0) => new()
    {
        Kind = FbmpInputKind.File,
        Path = path,
        SourceId = sourceId,
    };

    public static FbmpInputDesc FromRanges(
        string archivePath, IReadOnlyList<(ulong Offset, ulong Length)> ranges, ulong sourceId = 0) => new()
        {
            Kind = FbmpInputKind.Ranges,
            Path = archivePath,
            Ranges = ranges,
            SourceId = sourceId,
        };

    public static FbmpInputDesc Compressed(
        string archivePath, ulong offset, ulong length, FbmpCodec codec, ulong uncompressedSize, uint crc32, ulong sourceId = 0) => new()
        {
            Kind = FbmpInputKind.Compressed,
            Path = archivePath,
            Offset = offset,
            Length = length,
            Codec = codec,
            UncompressedSize = uncompressedSize,
            Crc32 = crc32,
            SourceId = sourceId,
        };
}

/// <summary>
/// A parser, a compiled filter and options. Build it once and reuse it for any number of
/// inputs and streams, from any number of threads.
/// </summary>
public sealed unsafe class FbmpSession : IDisposable
{
    internal FbmpSessionHandle Handle { get; }

    // Kept so the context outlives the session.
    private readonly FbmpContext _context;

    /// <param name="parser">A parser name: lines, pattern, jsonl, syslog, logfmt, csv, xml, or a plugin's.</param>
    /// <param name="settings">The parser's settings, as key/value pairs (for example "pattern").</param>
    /// <param name="tags">
    /// Match tags: up to 63 more filters, tested on every record next to <paramref name="filter"/>. A record is kept
    /// when the filter or any tag passes; <see cref="FbmpBatchView.TagMask"/> says which passed.
    /// </param>
    public FbmpSession(
        FbmpContext context,
        string parser,
        IReadOnlyDictionary<string, string>? settings = null,
        FbmpFilter? filter = null,
        FbmpSessionOptions? options = null,
        IReadOnlyList<FbmpFilter>? tags = null)
        : this(context, parser, settings, filter, options, tags, probes: null)
    {
    }

    /// <summary>
    /// An explain session, for a workflow sandbox only, never for production parsing. Every record is kept:
    /// <see cref="FbmpBatchView.TagMask"/> says what it passed (0: nothing; there is always a tag column), and each
    /// probe (at most 4096) sets one bit, read with <see cref="FbmpBatchView.ProbePassed"/>. No literal prefilter;
    /// <see cref="FbmpSessionOptions.AssumeSorted"/> is ignored; malformed records are kept with mask 0.
    /// <paramref name="recordLimit"/> (0: none): the session delivers at most that many records in all, of any mask,
    /// over every parse and stream; the batch where it is reached is cut there and the parse stops.
    /// </summary>
    public static FbmpSession CreateExplain(
        FbmpContext context,
        string parser,
        IReadOnlyDictionary<string, string>? settings,
        FbmpFilter? filter,
        FbmpSessionOptions? options,
        IReadOnlyList<FbmpFilter>? tags,
        IReadOnlyList<FbmpFilter> probes,
        ulong recordLimit = 0)
    {
        ArgumentNullException.ThrowIfNull(probes);
        return new FbmpSession(context, parser, settings, filter, options, tags, probes, recordLimit);
    }

    private FbmpSession(
        FbmpContext context,
        string parser,
        IReadOnlyDictionary<string, string>? settings,
        FbmpFilter? filter,
        FbmpSessionOptions? options,
        IReadOnlyList<FbmpFilter>? tags,
        IReadOnlyList<FbmpFilter>? probes,
        ulong recordLimit = 0)
    {
        ArgumentNullException.ThrowIfNull(context);
        ArgumentException.ThrowIfNullOrEmpty(parser);
        _context = context;

        using var arena = new Utf8Arena();
        var pairs = new List<string>();
        foreach (var (key, value) in settings ?? new Dictionary<string, string>())
        {
            pairs.Add(key);
            pairs.Add(value);
        }
        byte** config = arena.StrArray(pairs, out _);

        FbmpOptionsNative native;
        FbmpNative.fbmp_options_init(&native);
        if (options is not null)
        {
            native.CopyStrings = options.CopyStrings ? 1 : 0;
            native.LineNumbers = options.LineNumbers ? 1 : 0;
            native.Multiline = options.Multiline ? 1 : 0;
            native.KeepMalformed = options.KeepMalformed ? 1 : 0;
            native.AssumeSorted = options.AssumeSorted ? 1 : 0;
            native.DefaultYear = options.DefaultYear;
            native.MaxRecords = options.MaxRecords;
            native.Encoding = (int)options.Encoding;
        }

        nint filterRaw = 0;
        if (filter is not null)
        {
            ObjectDisposedException.ThrowIf(filter.Handle.IsClosed, filter);
            filterRaw = filter.Handle.DangerousGetHandle();
        }

        int tagCount = tags?.Count ?? 0;
        nint* tagsRaw = (nint*)arena.Alloc((nuint)(Math.Max(tagCount, 1) * sizeof(nint)));
        for (int k = 0; k < tagCount; k++)
        {
            FbmpFilter tag = tags![k] ?? throw new ArgumentException("A tag is null.", nameof(tags));
            ObjectDisposedException.ThrowIf(tag.Handle.IsClosed, tag);
            tagsRaw[k] = tag.Handle.DangerousGetHandle();
        }

        int probeCount = probes?.Count ?? 0;
        nint* probesRaw = (nint*)arena.Alloc((nuint)(Math.Max(probeCount, 1) * sizeof(nint)));
        for (int k = 0; k < probeCount; k++)
        {
            FbmpFilter probe = probes![k] ?? throw new ArgumentException("A probe is null.", nameof(probes));
            ObjectDisposedException.ThrowIf(probe.Handle.IsClosed, probe);
            probesRaw[k] = probe.Handle.DangerousGetHandle();
        }

        int status = probes is null
            ? FbmpNative.fbmp_session_create_tagged(
                context.Handle.DangerousGetHandle(), arena.Str(parser), config, (nuint)(pairs.Count / 2),
                filterRaw, tagsRaw, (nuint)tagCount, &native, out nint session)
            : FbmpNative.fbmp_session_create_explain(
                context.Handle.DangerousGetHandle(), arena.Str(parser), config, (nuint)(pairs.Count / 2),
                filterRaw, tagsRaw, (nuint)tagCount, probesRaw, (nuint)probeCount, recordLimit, &native, out session);
        GC.KeepAlive(filter);
        GC.KeepAlive(tags);
        GC.KeepAlive(probes);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, $"Cannot create a '{parser}' session");
        }
        Handle = HandleExtensions.Wrap<FbmpSessionHandle>(session);
        TagCount = tagCount;
        ProbeCount = probeCount;
        IsExplain = probes is not null;
    }

    /// <summary>The number of match tags (0 without tags).</summary>
    public int TagCount { get; }

    /// <summary>The number of probes of an explain session (0 for any other).</summary>
    public int ProbeCount { get; }

    /// <summary>True for a session made by <see cref="CreateExplain"/>.</summary>
    public bool IsExplain { get; }

    /// <summary>True if a parser type of that name is registered.</summary>
    public static bool ParserExists(string name)
    {
        using var arena = new Utf8Arena();
        return FbmpNative.fbmp_parser_exists(arena.Str(name)) != 0;
    }

    public FbmpResults ParseFile(string path, ulong sourceId = 0)
    {
        using var arena = new Utf8Arena();
        return Wrap(FbmpNative.fbmp_session_parse_file(Raw, arena.Str(path), sourceId), "parse_file");
    }

    /// <summary>Parses several files; each file's input index is its position in the list.</summary>
    public FbmpResults ParseFiles(IReadOnlyList<string> paths)
    {
        using var arena = new Utf8Arena();
        byte** p = arena.StrArray(paths, out nuint count);
        return Wrap(FbmpNative.fbmp_session_parse_files(Raw, p, count), "parse_files");
    }

    /// <summary>Parses bytes in memory. The memory stays pinned while the results live.</summary>
    public FbmpResults ParseMemory(string name, ReadOnlyMemory<byte> data, ulong sourceId = 0)
    {
        using var arena = new Utf8Arena();
        MemoryHandle pin = data.Pin();
        try
        {
            nint r = FbmpNative.fbmp_session_parse_memory(Raw, arena.Str(name), pin.Pointer, (nuint)data.Length, sourceId);
            return Wrap(r, "parse_memory", pin);
        }
        catch
        {
            pin.Dispose();
            throw;
        }
    }

    /// <summary>Parses byte ranges of a file (for example stored files in an archive), read in place.</summary>
    public FbmpResults ParseRanges(string archivePath, IReadOnlyList<(ulong Offset, ulong Length)> ranges, ulong sourceId = 0)
    {
        ArgumentNullException.ThrowIfNull(ranges);
        using var arena = new Utf8Arena();
        var offsets = new ulong[ranges.Count];
        var lengths = new ulong[ranges.Count];
        for (int i = 0; i < ranges.Count; i++)
        {
            (offsets[i], lengths[i]) = ranges[i];
        }
        fixed (ulong* o = offsets)
        fixed (ulong* l = lengths)
        {
            return Wrap(
                FbmpNative.fbmp_session_parse_ranges(Raw, arena.Str(archivePath), o, l, (nuint)ranges.Count, sourceId),
                "parse_ranges");
        }
    }

    /// <summary>Parses one compressed range of a file. A crc32 of 0 skips the check.</summary>
    public FbmpResults ParseCompressed(
        string archivePath, ulong offset, ulong length, FbmpCodec codec, ulong uncompressedSize, uint crc32, ulong sourceId = 0)
    {
        using var arena = new Utf8Arena();
        return Wrap(
            FbmpNative.fbmp_session_parse_compressed(
                Raw, arena.Str(archivePath), offset, length, (int)codec, uncompressedSize, crc32, sourceId),
            "parse_compressed");
    }

    /// <summary>Parses a batch of heterogeneous inputs (files, byte ranges, compressed ranges) in one native call.</summary>
    public FbmpResults ParseInputs(IReadOnlyList<FbmpInputDesc> inputs)
    {
        ArgumentNullException.ThrowIfNull(inputs);
        int count = inputs.Count;
        if (count == 0)
        {
            return Wrap(FbmpNative.fbmp_session_parse_inputs(Raw, null, 0), "parse_inputs");
        }

        using var arena = new Utf8Arena();
        var nativeInputs = (FbmpInputDescNative*)arena.Alloc((nuint)(count * sizeof(FbmpInputDescNative)));
        for (int i = 0; i < count; i++)
        {
            FbmpInputDesc d = inputs[i] ?? throw new ArgumentException("An input item is null.", nameof(inputs));
            ArgumentNullException.ThrowIfNull(d.Path, nameof(inputs));

            FbmpInputDescNative native = default;
            native.Kind = (int)d.Kind;
            native.Path = arena.Str(d.Path);
            native.SourceId = d.SourceId;

            if (d.Kind == FbmpInputKind.Ranges)
            {
                IReadOnlyList<(ulong Offset, ulong Length)>? ranges = d.Ranges;
                if (ranges is not null && ranges.Count > 0)
                {
                    int rc = ranges.Count;
                    ulong* offsets = (ulong*)arena.Alloc((nuint)(rc * sizeof(ulong)));
                    ulong* lengths = (ulong*)arena.Alloc((nuint)(rc * sizeof(ulong)));
                    for (int j = 0; j < rc; j++)
                    {
                        (offsets[j], lengths[j]) = ranges[j];
                    }
                    native.Offsets = offsets;
                    native.Lengths = lengths;
                    native.RangeCount = (nuint)rc;
                }
            }
            else if (d.Kind == FbmpInputKind.Compressed)
            {
                native.Offset = d.Offset;
                native.Length = d.Length;
                native.Codec = (int)d.Codec;
                native.UncompressedSize = d.UncompressedSize;
                native.Crc32 = d.Crc32;
            }

            nativeInputs[i] = native;
        }

        return Wrap(FbmpNative.fbmp_session_parse_inputs(Raw, nativeInputs, (nuint)count), "parse_inputs");
    }

    /// <summary>Opens a stream: one input fed piece by piece, on one thread at a time.</summary>
    public FbmpStream OpenStream(string name, ulong sourceId = 0)
    {
        using var arena = new Utf8Arena();
        nint st = FbmpNative.fbmp_stream_open(Raw, arena.Str(name), sourceId);
        if (st == 0)
        {
            throw new FbmpException(FbmpStatus.OutOfMemory, "fbmp_stream_open failed");
        }
        return new FbmpStream(this, HandleExtensions.Wrap<FbmpStreamHandle>(st));
    }

    private nint Raw
    {
        get
        {
            ObjectDisposedException.ThrowIf(Handle.IsClosed, this);
            return Handle.DangerousGetHandle();
        }
    }

    internal FbmpResults Wrap(nint results, string what, MemoryHandle pin = default)
    {
        if (results == 0)
        {
            throw new FbmpException(FbmpStatus.InvalidArgument, $"fbmp_session_{what} returned no results");
        }
        return new FbmpResults(HandleExtensions.Wrap<FbmpResultsHandle>(results), this, pin);
    }

    public void Dispose()
    {
        Handle.Dispose();
        GC.KeepAlive(_context);
    }
}
