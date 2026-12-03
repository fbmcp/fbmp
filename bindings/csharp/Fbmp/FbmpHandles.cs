// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;

namespace Fbmp;

internal sealed class FbmpContextHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_context_destroy(handle);
        return true;
    }
}

internal sealed class FbmpFilterHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_filter_destroy(handle);
        return true;
    }
}

internal sealed class FbmpSessionHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_session_destroy(handle);
        return true;
    }
}

internal sealed class FbmpResultsHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_results_destroy(handle);
        return true;
    }
}

/// <summary>An open stream. Releasing it without <c>Finish</c> aborts it.</summary>
internal sealed class FbmpStreamHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    /// <summary>Hands the native stream to <c>fbmp_stream_finish</c>, which frees it.</summary>
    public nint Detach()
    {
        nint h = handle;
        SetHandleAsInvalid();
        return h;
    }

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_stream_abort(handle);
        return true;
    }
}

internal sealed class FbmpPluginHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmpNative.fbmp_plugin_unload(handle);
        return true;
    }
}

internal static class HandleExtensions
{
    /// <summary>Wraps a raw pointer in a new SafeHandle of type T.</summary>
    public static T Wrap<T>(nint raw) where T : SafeHandle, new()
    {
        var h = new T();
        Marshal.InitHandle(h, raw);
        return h;
    }
}
