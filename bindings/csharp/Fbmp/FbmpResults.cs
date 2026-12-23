// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Buffers;
using System.Collections;
using System.Runtime.CompilerServices;

namespace Fbmp;

/// <summary>Counters of one input.</summary>
/// <param name="Matched">Records that passed the session's filter.</param>
/// <param name="Tagged">Records kept only because a match tag passed (not in <paramref name="Matched"/>).</param>
public sealed record FbmpInputStats(
    FbmpStatus Status, ulong Bytes, ulong Seen, ulong Matched, ulong Malformed, ulong BytesSkipped, ulong Tagged = 0);

/// <summary>
/// The records of a parse, in input order, plus per-input counters. Record text points into
/// native memory and is valid only until the results are disposed.
/// </summary>
public sealed unsafe class FbmpResults : IDisposable, IEnumerable<FbmpRecord>
{
    private readonly FbmpResultsHandle _handle;
    private readonly FbmpSession _session;
    private MemoryHandle _pin;

    internal FbmpResults(FbmpResultsHandle handle, FbmpSession session, MemoryHandle pin)
    {
        _handle = handle;
        _session = session;
        _pin = pin;
    }

    /// <summary>The overall status. Results are returned on errors too.</summary>
    public FbmpStatus Status => (FbmpStatus)FbmpNative.fbmp_results_status(Raw);

    public int Count => checked((int)FbmpNative.fbmp_results_count(Raw));

    /// <summary>Number of columnar batches holding these results.</summary>
    public int BatchCount => checked((int)FbmpNative.fbmp_results_batch_count(Raw));

    /// <summary>Zero-copy columnar view of batch <paramref name="batchIndex"/>. Valid until these results are disposed.</summary>
    public FbmpBatchView GetBatch(int batchIndex)
    {
        if ((uint)batchIndex >= (uint)BatchCount)
        {
            throw new ArgumentOutOfRangeException(nameof(batchIndex));
        }
        FbmpBatchViewNative native;
        int status = FbmpNative.fbmp_results_batch(Raw, (nuint)batchIndex, &native);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, "fbmp_results_batch failed");
        }
        ulong* probes = FbmpNative.fbmp_results_batch_probes(Raw, (nuint)batchIndex, out nuint words);
        return new FbmpBatchView(native, FbmpNative.fbmp_results_batch_tags(Raw, (nuint)batchIndex), probes, (int)words);
    }

    public FbmpRecord this[int index]
    {
        get
        {
            if ((uint)index >= (uint)Count)
            {
                throw new ArgumentOutOfRangeException(nameof(index));
            }
            FbmpRecordNative native;
            int status = FbmpNative.fbmp_results_get(Raw, (nuint)index, &native);
            if (status != 0)
            {
                throw new FbmpException((FbmpStatus)status, "fbmp_results_get failed");
            }
            return new FbmpRecord(this, index, native);
        }
    }

    /// <summary>Counters for every input, in input order.</summary>
    public IReadOnlyList<FbmpInputStats> Inputs
    {
        get
        {
            nint r = Raw;
            int n = checked((int)FbmpNative.fbmp_results_input_count(r));
            var list = new FbmpInputStats[n];
            for (int i = 0; i < n; i++)
            {
                nuint u = (nuint)i;
                list[i] = new FbmpInputStats(
                    (FbmpStatus)FbmpNative.fbmp_results_input_status(r, u),
                    FbmpNative.fbmp_results_input_bytes(r, u),
                    FbmpNative.fbmp_results_input_seen(r, u),
                    FbmpNative.fbmp_results_input_matched(r, u),
                    FbmpNative.fbmp_results_input_malformed(r, u),
                    FbmpNative.fbmp_results_input_bytes_skipped(r, u),
                    FbmpNative.fbmp_results_input_tagged(r, u));
            }
            return list;
        }
    }

    internal nint Raw
    {
        get
        {
            ObjectDisposedException.ThrowIf(_handle.IsClosed, this);
            return _handle.DangerousGetHandle();
        }
    }

    public IEnumerator<FbmpRecord> GetEnumerator()
    {
        int n = Count;
        for (int i = 0; i < n; i++)
        {
            yield return this[i];
        }
    }

    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    public void Dispose()
    {
        _handle.Dispose();
        _pin.Dispose();
        _pin = default;
        GC.KeepAlive(_session);
    }
}

/// <summary>One key/value attribute of a record. Valid while its results live.</summary>
public readonly ref struct FbmpKeyValue
{
    internal FbmpKeyValue(ReadOnlySpan<byte> key, ReadOnlySpan<byte> value)
    {
        Key = key;
        Value = value;
    }

    public ReadOnlySpan<byte> Key { get; }
    public ReadOnlySpan<byte> Value { get; }

    public string KeyString => System.Text.Encoding.UTF8.GetString(Key);
    public string ValueString => System.Text.Encoding.UTF8.GetString(Value);
}

/// <summary>A view of one record. Its text is valid while its results live.</summary>
public readonly unsafe struct FbmpRecord
{
    private readonly FbmpResults _results;
    private readonly int _index;
    private readonly FbmpRecordNative _native;

    internal FbmpRecord(FbmpResults results, int index, FbmpRecordNative native)
    {
        _results = results;
        _index = index;
        _native = native;
    }

    /// <summary>Nanoseconds since 1970 (UTC). Meaningful only when <see cref="HasTime"/>.</summary>
    public long TimestampNs => _native.TimestampNs;

    /// <summary>Which filters the record passed: bit 0 the session's filter, bit k its tag k - 1. 1 without tags.</summary>
    public ulong TagMask => FbmpNative.fbmp_results_tag_mask(_results.Raw, (nuint)_index);

    /// <summary>fbmp::TimeFlags. Bit 0: the record has a time.</summary>
    public ushort TimeFlags => _native.TimeFlags;

    public bool HasTime => (_native.TimeFlags & 1) != 0;

    /// <summary>fbmp::RecordFlags: malformed or truncated.</summary>
    public byte Flags => _native.Flags;

    public ulong ByteOffset => _native.ByteOffset;
    public ulong LineNumber => _native.LineNumber;
    public uint InputIndex => _native.InputIndex;
    public int AttributeCount => (int)_native.AttributeCount;

    /// <summary>The record as written.</summary>
    public ReadOnlySpan<byte> Raw
    {
        get
        {
            _ = _results.Raw; // Throws when the results were disposed.
            return _native.Raw.Span;
        }
    }

    public string RawString => System.Text.Encoding.UTF8.GetString(Raw);

    public FbmpKeyValue GetAttribute(int attribute)
    {
        if ((uint)attribute >= _native.AttributeCount)
        {
            throw new ArgumentOutOfRangeException(nameof(attribute));
        }
        FbmpStrNative key, value;
        int status = FbmpNative.fbmp_results_attribute(_results.Raw, (nuint)_index, (nuint)attribute, &key, &value);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, "fbmp_results_attribute failed");
        }
        return new FbmpKeyValue(key.Span, value.Span);
    }

    /// <summary>The first value of attribute <paramref name="key"/>, or "" if the parser did not write it.</summary>
    public string GetString(string key)
    {
        ArgumentNullException.ThrowIfNull(key);
        Span<byte> want = stackalloc byte[System.Text.Encoding.UTF8.GetMaxByteCount(key.Length)];
        want = want[..System.Text.Encoding.UTF8.GetBytes(key, want)];
        for (int a = 0; a < AttributeCount; a++)
        {
            FbmpKeyValue attr = GetAttribute(a);
            if (attr.Key.SequenceEqual(want))
            {
                return attr.ValueString;
            }
        }
        return "";
    }
}

/// <summary>
/// Zero-copy columnar view of one native record batch. Valid only while its owning <see cref="FbmpResults"/>
/// is alive and not disposed.
/// </summary>
/// <summary>
/// The raw columns of one batch, for hosts that read batches of several libraries through one view of their own.
/// Raw holds <c>count</c> spans and Attributes <c>attributeTotal</c> key/value span pairs; a span is two uint32,
/// offset then length, and bit 31 of the offset set means the offset is in Heap, else in Base.
/// Valid as long as the batch it came from.
/// </summary>
public readonly unsafe struct FbmpBatchColumns
{
    public nuint Count { get; init; }
    public uint InputIndex { get; init; }
    public long* TimestampsNs { get; init; }
    public ushort* TimeFlags { get; init; }
    public byte* RecordFlags { get; init; }
    public uint* Raw { get; init; }
    public ulong* ByteOffsets { get; init; }
    public ulong* LineNumbers { get; init; }
    public uint* AttrBegin { get; init; }
    public uint* AttrCount { get; init; }
    public uint* Attributes { get; init; }
    public nuint AttributeTotal { get; init; }
    public byte* Base { get; init; }
    public byte* Heap { get; init; }
    /// <summary>One mask per record, or null without match tags.</summary>
    public ulong* Tags { get; init; }
    /// <summary>Explain sessions: ProbeWords words per record, else null.</summary>
    public ulong* Probes { get; init; }
    public int ProbeWords { get; init; }
}

public readonly unsafe struct FbmpBatchView
{
    /// <summary>The raw columns, for hosts with a view of their own.</summary>
    public FbmpBatchColumns Columns => new()
    {
        Count = _native.Count,
        InputIndex = _native.InputIndex,
        TimestampsNs = _native.TimestampsNs,
        TimeFlags = _native.TimeFlags,
        RecordFlags = _native.RecordFlags,
        Raw = (uint*)_native.Raw,
        ByteOffsets = _native.ByteOffsets,
        LineNumbers = _native.LineNumbers,
        AttrBegin = _native.AttrBegin,
        AttrCount = _native.AttrCount,
        Attributes = (uint*)_native.Attributes,
        AttributeTotal = _native.AttributeTotal,
        Base = _native.Base,
        Heap = _native.Heap,
        Tags = _tags,
        Probes = _probes,
        ProbeWords = _probeWords,
    };

    private const uint OwnedBit = 0x8000_0000u;

    private readonly FbmpBatchViewNative _native;
    private readonly ulong* _tags;
    private readonly ulong* _probes;
    private readonly int _probeWords;

    internal FbmpBatchView(FbmpBatchViewNative native, ulong* tags = null, ulong* probes = null, int probeWords = 0)
    {
        _native = native;
        _tags = tags;
        _probes = probes;
        _probeWords = probes == null ? 0 : probeWords;
    }

    /// <summary>Explain sessions only: the probe words per record (0 for any other session).</summary>
    public int ProbeWords => _probeWords;

    /// <summary>Explain sessions only: did record <paramref name="i"/> pass probe <paramref name="k"/>? False otherwise.</summary>
    public bool ProbePassed(int i, int k)
    {
        if (_probes == null || k < 0 || k / 64 >= _probeWords || (uint)i >= (uint)Count)
        {
            return false;
        }
        return ((_probes[(long)i * _probeWords + k / 64] >> (k % 64)) & 1) != 0;
    }

    public int Count => checked((int)_native.Count);

    /// <summary>True when the session has match tags, so <see cref="TagMask"/> reads a column.</summary>
    public bool HasTags => _tags != null;

    /// <summary>
    /// Which filters record <paramref name="i"/> passed: bit 0 the session's filter, bit k its tag k - 1.
    /// Without tags every record passed the filter: 1.
    /// </summary>
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ulong TagMask(int i) => _tags == null ? 1UL : _tags[i];
    public uint InputIndex => _native.InputIndex;
    public int AttributeTotal => checked((int)_native.AttributeTotal);

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public long TimestampNs(int i) => _native.TimestampsNs[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ushort TimeFlags(int i) => _native.TimeFlags[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public bool HasTime(int i) => (_native.TimeFlags[i] & 1) != 0;

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public byte Flags(int i) => _native.RecordFlags[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ulong ByteOffset(int i) => _native.ByteOffsets[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ulong LineNumber(int i) => _native.LineNumbers[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ReadOnlySpan<byte> Raw(int i) => ResolveSpan(_native.Raw[i]);

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public int AttrBegin(int i) => (int)_native.AttrBegin[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public int AttrCount(int i) => (int)_native.AttrCount[i];

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ReadOnlySpan<byte> AttrKey(int attrIdx) => ResolveSpan(_native.Attributes[attrIdx].Key);

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    public ReadOnlySpan<byte> AttrValue(int attrIdx) => ResolveSpan(_native.Attributes[attrIdx].Value);

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    private ReadOnlySpan<byte> ResolveSpan(FbmpSpanNative span)
    {
        if (span.Length == 0)
        {
            return default;
        }
        byte* buf = (span.Offset & OwnedBit) != 0 ? _native.Heap : _native.Base;
        if (buf is null)
        {
            return default;
        }
        return new ReadOnlySpan<byte>(buf + (span.Offset & ~OwnedBit), checked((int)span.Length));
    }
}
