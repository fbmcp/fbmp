// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmp;

/// <summary>Context settings. Zero means the fbmp default.</summary>
public sealed record FbmpContextOptions
{
    /// <summary>0 means the number of performance cores.</summary>
    public int Threads { get; init; }

    /// <summary>0 means MemoryBudgetPercent of RAM, at most MaxMemoryBudget.</summary>
    public ulong MemoryBudget { get; init; }

    /// <summary>1-100; 0 means 100.</summary>
    public int MaxCpuPercent { get; init; }

    /// <summary>When MemoryBudget is 0: share of RAM, 1-100; 0 means 75.</summary>
    public int MemoryBudgetPercent { get; init; }

    /// <summary>When MemoryBudget is 0: upper bound of the budget; 0 means 16 GB.</summary>
    public ulong MaxMemoryBudget { get; init; }
}

/// <summary>An fbmp context: its threads and memory budget. Sessions are made from it.</summary>
public sealed unsafe class FbmpContext : IDisposable
{
    internal FbmpContextHandle Handle { get; }

    public FbmpContext(FbmpContextOptions? options = null, string? licensePath = null, string? licenseText = null)
    {
        using var arena = new Utf8Arena();
        FbmpContextOptionsNative native;
        FbmpNative.fbmp_context_options_init(&native);
        if (options is not null)
        {
            native.Threads = options.Threads;
            native.MemoryBudget = options.MemoryBudget;
            native.MaxCpuPercent = options.MaxCpuPercent;
            native.MemoryBudgetPercent = options.MemoryBudgetPercent;
            native.MaxMemoryBudget = options.MaxMemoryBudget;
        }
        native.LicensePath = arena.Str(licensePath);
        native.LicenseText = arena.Str(licenseText);
        nint ctx = FbmpNative.fbmp_context_create_with(&native);
        if (ctx == 0)
        {
            throw new FbmpException(FbmpStatus.OutOfMemory, "fbmp_context_create_with failed");
        }
        Handle = HandleExtensions.Wrap<FbmpContextHandle>(ctx);
    }

    /// <summary>The version of the loaded fbmp library.</summary>
    public static string Version => FbmpNative.Version();

    /// <summary>License status details for this context.</summary>
    public FbmpLicenseInfo GetLicenseInfo()
    {
        bool added = false;
        try
        {
            Handle.DangerousAddRef(ref added);
            FbmpLicenseInfoNative native = default;
            native.Size = (uint)sizeof(FbmpLicenseInfoNative);
            int status = FbmpNative.fbmp_context_license_info(Handle.DangerousGetHandle(), &native);
            if (status != 0)
            {
                throw new FbmpException((FbmpStatus)status, "fbmp_context_license_info failed");
            }
            return ToManaged(&native);
        }
        finally
        {
            if (added) Handle.DangerousRelease();
        }
    }

    /// <summary>Verifies an fbmp FBM1 license token offline using fbmp's built-in keys.</summary>
    public static FbmpLicenseInfo VerifyLicense(string? token)
    {
        using var arena = new Utf8Arena();
        FbmpLicenseInfoNative native = default;
        native.Size = (uint)sizeof(FbmpLicenseInfoNative);
        int status = FbmpNative.fbmp_verify_license(arena.Str(token), &native);
        if (status != 0)
        {
            throw new FbmpException((FbmpStatus)status, "fbmp_verify_license failed");
        }
        return ToManaged(&native);
    }

    private static FbmpLicenseInfo ToManaged(FbmpLicenseInfoNative* n) => new(
        (FbmpLicenseState)n->State,
        n->Usable != 0,
        n->InGrace != 0,
        n->ExpiringSoon != 0,
        n->Status,
        n->MaxMajor,
        n->ExpiresAt,
        n->GraceEndsAt,
        Utf8Arena.Read(n->Customer),
        Utf8Arena.Read(n->LicenseId));

    /// <summary>The resolved thread count, after defaults and clamping.</summary>
    public int Threads => FbmpNative.fbmp_context_threads(Handle.DangerousGetHandle());

    /// <summary>The resolved memory budget in bytes.</summary>
    public ulong MemoryBudget => FbmpNative.fbmp_context_memory_budget(Handle.DangerousGetHandle());

    /// <summary>The resolved CPU limit.</summary>
    public int MaxCpuPercent => FbmpNative.fbmp_context_max_cpu_percent(Handle.DangerousGetHandle());

    public void Dispose() => Handle.Dispose();
}
