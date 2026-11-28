// Author: Ioannis Brant-Ioannidis

// Demo: a "semicolon key=value" log parser written in C#, used by fbmp.
//
//   2024-05-01T12:00:00Z;level=warn;msg=disk full
//
// The first field is an ISO 8601 timestamp; the others are key=value pairs.
// Attributes: one per pair, keyed as written. Setting "separator" (one
// character, default ";").

using System;
using System.Collections.Generic;
using System.Text;
using Fbmp;
using Fbmp.Interop;

sealed class SemicolonKvParser : LineParser
{
    private readonly byte _sep;
    public SemicolonKvParser(IReadOnlyDictionary<string, string> settings)
    {
        string sep = settings.TryGetValue("separator", out var s) ? s : ";";
        if (sep.Length != 1) throw new ArgumentException("separator must be one character");
        _sep = (byte)sep[0];
    }

    public override Parsed ParseRecord(ReadOnlySpan<byte> line, int defaultYear, ref RecordSink sink)
    {
        if (line.IsEmpty) return Parsed.Skip;
        int cut = line.IndexOf(_sep);
        ReadOnlySpan<byte> ts = cut < 0 ? line : line[..cut];
        if (sink.WantsTime)
        {
            if (!ParseIsoTime(ts, defaultYear, out long ns, out ushort flags)) return Parsed.Malformed;
            sink.SetTime(ns, flags);
        }
        if (!sink.WantsAttributes) return Parsed.Ok;
        while (cut >= 0)
        {
            line = line[(cut + 1)..];
            cut = line.IndexOf(_sep);
            ReadOnlySpan<byte> pair = cut < 0 ? line : line[..cut];
            int eq = pair.IndexOf((byte)'=');
            if (eq < 0) return Parsed.Malformed;
            sink.AddAttribute(pair[..eq], pair[(eq + 1)..]); // Zero copy.
        }
        return Parsed.Ok;
    }
}

static unsafe class Program
{
    static int Main(string[] args)
    {
        ParserRegistration.Register("semicolon_kv", s => new SemicolonKvParser(s));

        // Many lines, so fbmp cuts the input into slices for its threads.
        var text = new StringBuilder();
        for (int i = 0; i < 1_000_000; ++i)
            text.Append($"2024-05-01T12:{i / 3600 % 60:D2}:{i % 60:D2}Z;level={(i % 50 == 0 ? "warn" : "info")};msg=event {i}\n");
        text.Append("not a time;a=b\n");
        byte[] data = Encoding.UTF8.GetBytes(text.ToString());

        void* ctx = Native.fbmp_context_create(4);
        void* session = null;
        void* filter;
        fixed (byte* key = "level\0"u8, value = "warn"u8)
            filter = Native.fbmp_filter_attribute(key, 1 /* equals */, value, 4, 0);
        int st;
        fixed (byte* name = "semicolon_kv\0"u8)
            st = Native.fbmp_session_create(ctx, name, null, 0, filter, null, &session);
        if (st != Native.Ok) { Console.Error.WriteLine($"session: {st}"); return 1; }

        void* results = null;
        double best = double.MaxValue;
        for (int run = 0; run < 5; ++run)
        {
            if (results != null) Native.fbmp_results_destroy(results);
            var clock = System.Diagnostics.Stopwatch.StartNew();
            fixed (byte* d = data, n = "demo\0"u8)
                results = Native.fbmp_session_parse_memory(session, n, d, (nuint)data.Length, 0);
            best = Math.Min(best, clock.Elapsed.TotalSeconds);
        }
        // The filter's literal "warn" lets fbmp's SIMD prefilter skip most
        // lines, so C# parses only the lines that can match.
        Console.WriteLine($"filtered:  {data.Length / 1e6:F0} MB in {best * 1e3:F1} ms ({data.Length / best / 1e9:F2} GB/s, 4 threads)");
        {
            // Every line parsed in C#, no filter.
            void* all = null;
            fixed (byte* name = "semicolon_kv\0"u8)
                Native.fbmp_session_create(ctx, name, null, 0, null, null, &all);
            double full = double.MaxValue;
            nuint seen = 0;
            for (int run = 0; run < 5; ++run)
            {
                var clock = System.Diagnostics.Stopwatch.StartNew();
                void* r;
                fixed (byte* d = data, n = "demo\0"u8)
                    r = Native.fbmp_session_parse_memory(all, n, d, (nuint)data.Length, 0);
                full = Math.Min(full, clock.Elapsed.TotalSeconds);
                seen = Native.fbmp_results_count(r);
                Native.fbmp_results_destroy(r);
            }
            Native.fbmp_session_destroy(all);
            Console.WriteLine($"full parse: {seen} records in {full * 1e3:F1} ms ({data.Length / full / 1e9:F2} GB/s, {full * 1e9 / seen:F1} ns/record, 4 threads)");
        }
        nuint count = Native.fbmp_results_count(results);
        Console.WriteLine($"status {Native.fbmp_results_status(results)}, {count} records with level=warn");
        for (nuint i = 0; i < Math.Min(count, (nuint)3); ++i)
        {
            FbmpRecord rec;
            Native.fbmp_results_get(results, i, &rec);
            var line = new StringBuilder($"  line {rec.LineNumber}, time {rec.TimestampNs}:");
            for (nuint a = 0; a < rec.AttributeCount; ++a)
            {
                FbmpStr k, v;
                Native.fbmp_results_attribute(results, i, a, &k, &v);
                line.Append($" {Encoding.UTF8.GetString(k.Span)}={Encoding.UTF8.GetString(v.Span)}");
            }
            Console.WriteLine(line);
        }
        bool ok = count == 20000;

        Native.fbmp_results_destroy(results);
        Native.fbmp_session_destroy(session);
        Native.fbmp_filter_destroy(filter);

        // A bad setting: the C# constructor throws, the session is refused.
        byte** cfg = stackalloc byte*[2];
        fixed (byte* k = "separator\0"u8, v = ";;\0"u8, name = "semicolon_kv\0"u8)
        {
            cfg[0] = k; cfg[1] = v;
            void* bad = null;
            st = Native.fbmp_session_create(ctx, name, cfg, 1, null, null, &bad);
            Console.WriteLine($"bad separator -> status {st} (1 = invalid argument)");
            ok &= st == 1;
        }
        Native.fbmp_context_destroy(ctx);
        Console.WriteLine(ok ? "OK" : "FAILED");
        return ok ? 0 : 1;
    }
}
