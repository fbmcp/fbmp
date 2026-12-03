// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmp;

/// <summary>
/// One input fed piece by piece, in order, on one thread at a time. Records are final only
/// after the last piece. Disposing a stream that was not finished aborts it.
/// </summary>
[System.Diagnostics.CodeAnalysis.SuppressMessage("Naming", "CA1711", Justification = "Mirrors fbmp_stream; it is not a System.IO.Stream.")]
public sealed unsafe class FbmpStream : IDisposable
{
    private readonly FbmpSession _session;
    private readonly FbmpStreamHandle _handle;

    internal FbmpStream(FbmpSession session, FbmpStreamHandle handle)
    {
        _session = session;
        _handle = handle;
    }

    /// <summary>
    /// Feeds <paramref name="data"/>, which starts at <paramref name="offset"/> in the input.
    /// A gap or overlap fails the stream. <paramref name="last"/> marks the final piece.
    /// </summary>
    public FbmpAction Feed(ReadOnlySpan<byte> data, ulong offset, bool last = false)
    {
        ObjectDisposedException.ThrowIf(_handle.IsClosed, this);
        fixed (byte* p = data)
        {
            // fbmp rejects a null pointer with a non-zero size, and an empty span may have one.
            return (FbmpAction)FbmpNative.fbmp_stream_feed(
                _handle.DangerousGetHandle(), data.IsEmpty ? null : p, (nuint)data.Length, offset, last ? 1 : 0);
        }
    }

    /// <summary>Ends the input and returns the results. The stream is closed afterwards.</summary>
    public FbmpResults Finish()
    {
        ObjectDisposedException.ThrowIf(_handle.IsClosed, this);
        nint raw = _handle.Detach();
        _handle.Dispose();
        return _session.Wrap(FbmpNative.fbmp_stream_finish(raw), "stream_finish");
    }

    /// <summary>Drops everything parsed so far and closes the stream.</summary>
    public void Abort() => _handle.Dispose();

    public void Dispose() => _handle.Dispose();
}
