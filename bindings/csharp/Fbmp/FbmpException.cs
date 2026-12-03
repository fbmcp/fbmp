// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmp;

/// <summary>An fbmp call failed. <see cref="Status"/> is the fbmp status code.</summary>
public sealed class FbmpException : Exception
{
    public FbmpException(FbmpStatus status, string message)
        : base($"{message}: {FbmpNative.StatusName((int)status)}")
    {
        Status = status;
    }

    public FbmpException()
    {
    }

    public FbmpException(string message) : base(message)
    {
    }

    public FbmpException(string message, Exception innerException) : base(message, innerException)
    {
    }

    public FbmpStatus Status { get; }
}
