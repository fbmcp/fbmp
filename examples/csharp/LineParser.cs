// Author: Ioannis Brant-Ioannidis

// The C# counterpart of fbmp/plugin_sdk.h: derive from LineParser, write
// ParseRecord() for one line, and register the class with
// ParserRegistration.Register<T>(name). fbmp then calls the parser from its
// own worker threads, through the C plugin ABI.
//
// Rules (the same as for every fbmp parser):
//   - A parser is immutable once created: ParseRecord runs on many threads
//     at once. Read settings in the constructor.
//   - Spans given to ParseRecord point into fbmp's input buffer. Passing
//     them back to the sink copies nothing. Text you build yourself goes
//     through AddAttributeCopy().
//   - Keys from UTF-8 literals ("level"u8) are static data, so they are
//     valid fixed keys (copied once per batch).

using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Fbmp.Interop;

namespace Fbmp;

public enum Parsed { Ok, Malformed, Skip }

public readonly unsafe ref struct RecordSink
{
    private readonly FbmpSinkApi* _api;
    private readonly void* _sink;
    public RecordSink(FbmpSinkApi* api, void* sink, bool wantsTime, bool wantsAttributes)
    {
        _api = api; _sink = sink; WantsTime = wantsTime; WantsAttributes = wantsAttributes;
    }
    public bool WantsTime { get; }
    public bool WantsAttributes { get; }

    private static byte* P(ReadOnlySpan<byte> s) => (byte*)Unsafe.AsPointer(ref MemoryMarshal.GetReference(s));

    internal void Begin(ReadOnlySpan<byte> raw, ulong line) => _api->Begin(_sink, P(raw), (nuint)raw.Length, line);
    internal void Commit() => _api->Commit(_sink);
    internal void CommitMalformed() => _api->CommitMalformed(_sink);
    internal void Discard() => _api->Discard(_sink);
    internal bool Stopped => _api->Stopped(_sink) != 0;

    public void SetTime(long ns, ushort flags) => _api->SetTime(_sink, ns, flags);
    // Key and value inside the line: nothing is copied.
    public void AddAttribute(ReadOnlySpan<byte> key, ReadOnlySpan<byte> value) =>
        _api->AddAttribute(_sink, P(key), (nuint)key.Length, P(value), (nuint)value.Length);
    // A static key (a "..."u8 literal) and a value inside the line.
    public void AddAttributeFixedKey(ReadOnlySpan<byte> key, ReadOnlySpan<byte> value) =>
        _api->AddAttributeFixedKey(_sink, P(key), (nuint)key.Length, P(value), (nuint)value.Length, 0);
    // A static key and a value the parser made: fbmp copies the value.
    public void AddAttributeCopy(ReadOnlySpan<byte> key, ReadOnlySpan<byte> value)
    {
        fixed (byte* v = value)
            _api->AddAttributeFixedKey(_sink, P(key), (nuint)key.Length, v, (nuint)value.Length, 1);
    }
}

public abstract class LineParser
{
    // fbmp::ParserCaps; read once when the parser is made.
    public virtual bool RawFieldText => true;

    // One line, without "\r\n". Return Malformed for a line you cannot read.
    public abstract Parsed ParseRecord(ReadOnlySpan<byte> line, int defaultYear, ref RecordSink sink);

    // fbmp::ParseTime, run by fbmp.
    public static unsafe bool ParseIsoTime(ReadOnlySpan<byte> text, int defaultYear, out long ns, out ushort flags)
    {
        long n = 0; ushort f = 0; nuint used = 0;
        FbmpHostApi* host = ParserRegistration.Host;
        int ok;
        fixed (byte* p = text)
            ok = host->ParseTime(p, (nuint)text.Length, Native.TimeIso8601, defaultYear, &n, &f, &used);
        ns = n; flags = f;
        return ok != 0 && used == (nuint)text.Length;
    }

    internal unsafe void ParseBlock(FbmpBlock* block, FbmpSinkApi* api, void* sinkPtr)
    {
        FbmpParseSpec* spec = block->Spec;
        var sink = new RecordSink(api, sinkPtr,
            (spec->Fields & Native.WantTimestamp) != 0,
            (spec->Fields & Native.WantAttributes) != 0);
        var rest = new ReadOnlySpan<byte>(block->Begin, checked((int)(block->End - block->Begin)));
        ulong lineNo = block->FirstLine;
        while (!rest.IsEmpty)
        {
            int nl = rest.IndexOf((byte)'\n'); // Vectorized by .NET.
            ReadOnlySpan<byte> line = nl < 0 ? rest : rest[..nl];
            rest = nl < 0 ? default : rest[(nl + 1)..];
            if (!line.IsEmpty && line[^1] == (byte)'\r') line = line[..^1];
            sink.Begin(line, lineNo++);
            switch (ParseRecord(line, spec->DefaultYear, ref sink))
            {
                case Parsed.Ok: sink.Commit(); break;
                case Parsed.Malformed: sink.CommitMalformed(); break;
                default: sink.Discard(); break;
            }
            if (sink.Stopped) break;
        }
    }
}

public static unsafe class ParserRegistration
{
    internal static FbmpHostApi* Host;

    // Makes a parser of type T from its settings.
    private sealed class Factory(Func<IReadOnlyDictionary<string, string>, LineParser> make)
    {
        public readonly Func<IReadOnlyDictionary<string, string>, LineParser> Make = make;
    }

    // Registers T under `name` in fbmp's global registry. `make` gets the
    // session's parser settings and may throw for bad ones.
    public static void Register(string name, Func<IReadOnlyDictionary<string, string>, LineParser> make)
    {
        Native.EnsureLoaded();
        Host = Native.fbmp_plugin_host();
        if (Host->AbiVersion != Native.AbiVersion)
            throw new InvalidOperationException($"fbmp plugin ABI {Host->AbiVersion}, expected {Native.AbiVersion}");
        FbmpParserVtable vt = default;
        vt.StructSize = (uint)sizeof(FbmpParserVtable);
        vt.Create = &Create;
        vt.ParseBlock = &ParseBlock;
        vt.Destroy = &Destroy;
        vt.Caps = &Caps;
        vt.Release = &Release;
        GCHandle user = GCHandle.Alloc(new Factory(make));
        byte[] n = Encoding.UTF8.GetBytes(name + "\0");
        int st;
        fixed (byte* p = n) st = Native.fbmp_register_parser(p, &vt, (void*)GCHandle.ToIntPtr(user));
        if (st != Native.Ok)
        {
            user.Free(); // Registration failed: we still own `user`.
            throw new InvalidOperationException($"fbmp_register_parser(\"{name}\") failed: {st}");
        }
    }

    private static T Target<T>(void* handle) where T : class =>
        (T)GCHandle.FromIntPtr((IntPtr)handle).Target!;

    // Callbacks from fbmp. No exception may leave them.

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int Create(void* user, FbmpStr* config, nuint pairs, void** self)
    {
        try
        {
            var settings = new Dictionary<string, string>();
            for (nuint i = 0; i < pairs; ++i)
                settings[Encoding.UTF8.GetString(config[2 * i].Span)] =
                    Encoding.UTF8.GetString(config[2 * i + 1].Span);
            LineParser parser = Target<Factory>(user).Make(settings);
            *self = (void*)GCHandle.ToIntPtr(GCHandle.Alloc(parser));
            return Native.Ok;
        }
        catch { return 1; } // FBMP_INVALID_ARGUMENT
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void ParseBlock(void* self, FbmpBlock* block, FbmpSinkApi* api, void* sink)
    {
        try { Target<LineParser>(self).ParseBlock(block, api, sink); }
        catch { /* The block ends early; fbmp keeps what was committed. */ }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Caps(void* self, FbmpParserCaps* caps)
    {
        try { caps->RawFieldText = Target<LineParser>(self).RawFieldText ? 1 : 0; }
        catch { }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Destroy(void* self) => GCHandle.FromIntPtr((IntPtr)self).Free();

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void Release(void* user) => GCHandle.FromIntPtr((IntPtr)user).Free();
}
