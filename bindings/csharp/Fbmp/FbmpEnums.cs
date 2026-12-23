// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Same values as the C enums in include/fbmp/types_c.h and fbmp_c.h.
namespace Fbmp;

public enum FbmpStatus
{
    Ok = 0,
    InvalidArgument,
    NotFound,
    OutOfMemory,
    Io,
    Truncated,
    Corrupt,
    ChecksumMismatch,
    Unsupported,
    LimitExceeded,
    Cancelled,
    Aborted,
    DecoderFailed,
    LicenseMissing,
    LicenseInvalid,
    LicenseExpired,
}

/// <summary>What a stream tells its feeder to do next. Same values as <c>fbmp_action</c>.</summary>
public enum FbmpAction
{
    Continue = 0,
    SkipRestOfInput,
    StopGroup,
    StopAll,
}

public enum FbmpEncoding
{
    Auto = 0,
    Utf8,
    Utf16Le,
    Utf16Be,
    Windows1250,
    Windows1251,
    Windows1252,
    Windows1253,
    Windows1254,
    Windows1255,
    Windows1256,
    Windows1257,
    Windows1258,
    Iso8859_1,
    Iso8859_2,
    Iso8859_7,
    Iso8859_15,
}

/// <summary>How a text filter compares. Same values as <c>text_op</c>.</summary>
public enum FbmpTextOp
{
    Contains = 0,
    Equals = 1,
    Prefix = 2,
    Exists = 3,
}

/// <summary>The codec of a compressed byte range.</summary>
public enum FbmpCodec
{
    Stored = 0,
    Deflate = 1,
}

/// <summary>The kind of input in a multi-input parse. Same values as <c>fbmp_input_kind</c>.</summary>
public enum FbmpInputKind
{
    File = 0,
    Ranges = 1,
    Compressed = 2,
}
