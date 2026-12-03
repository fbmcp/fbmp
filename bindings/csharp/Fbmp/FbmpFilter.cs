// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Text;

namespace Fbmp;

/// <summary>
/// A record filter. Combinators copy their arguments, so each filter can be disposed
/// on its own. A session copies its filter too.
/// </summary>
public sealed unsafe class FbmpFilter : IDisposable
{
    internal FbmpFilterHandle Handle { get; }

    private FbmpFilter(nint raw, string what)
    {
        if (raw == 0)
        {
            throw new FbmpException(FbmpStatus.InvalidArgument, $"Cannot build the {what} filter");
        }
        Handle = HandleExtensions.Wrap<FbmpFilterHandle>(raw);
    }

    /// <summary>Keeps every record.</summary>
    public static FbmpFilter All() => new(FbmpNative.fbmp_filter_all(), "all");

    /// <summary>Keeps no record.</summary>
    public static FbmpFilter None() => new(FbmpNative.fbmp_filter_none(), "none");

    /// <summary>Records with a timestamp in [fromNs, toNs).</summary>
    public static FbmpFilter TimeRange(long fromNs, long toNs) =>
        new(FbmpNative.fbmp_filter_time_range(fromNs, toNs), "time range");

    /// <summary>A text test on the raw record.</summary>
    public static FbmpFilter Text(FbmpTextOp op, string value, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(value);
        byte[] v = Encoding.UTF8.GetBytes(value);
        fixed (byte* p = v)
        {
            return new(FbmpNative.fbmp_filter_text((int)op, p, (nuint)v.Length, caseInsensitive ? 1 : 0), "text");
        }
    }

    /// <summary>A text test on the value of attribute <paramref name="key"/> ("" if it is missing).</summary>
    public static FbmpFilter Attribute(string key, FbmpTextOp op, string value, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(key);
        ArgumentNullException.ThrowIfNull(value);
        using var arena = new Utf8Arena();
        byte[] v = Encoding.UTF8.GetBytes(value);
        fixed (byte* p = v)
        {
            return new(
                FbmpNative.fbmp_filter_attribute(arena.Str(key), (int)op, p, (nuint)v.Length, caseInsensitive ? 1 : 0),
                "attribute");
        }
    }

    /// <summary>A regular expression on attribute <paramref name="key"/>, or on the raw record when key is null. Needs PCRE2 in fbmp.</summary>
    public static FbmpFilter Regex(string? key, string pattern, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(pattern);
        using var arena = new Utf8Arena();
        return new(FbmpNative.fbmp_filter_regex(arena.Str(key), arena.Str(pattern), caseInsensitive ? 1 : 0), "regex");
    }

    public static FbmpFilter And(FbmpFilter a, FbmpFilter b) =>
        new(FbmpNative.fbmp_filter_and(Raw(a), Raw(b)), "and");

    public static FbmpFilter Or(FbmpFilter a, FbmpFilter b) =>
        new(FbmpNative.fbmp_filter_or(Raw(a), Raw(b)), "or");

    public static FbmpFilter Not(FbmpFilter a) => new(FbmpNative.fbmp_filter_not(Raw(a)), "not");

    private static nint Raw(FbmpFilter f)
    {
        ArgumentNullException.ThrowIfNull(f);
        ObjectDisposedException.ThrowIf(f.Handle.IsClosed, f);
        return f.Handle.DangerousGetHandle();
    }

    public void Dispose() => Handle.Dispose();
}
