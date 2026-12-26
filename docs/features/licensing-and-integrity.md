# Licensing, Attestation, and Package Integrity

`fbmp` enforces offline Ed25519 license verification on `Context`, `Session`, `Parse`, and `OpenStream` operations (`src/license/license.cc`, `src/license/ed25519_verify.cc`), exposes runtime integrity attestation (`fbmp_attest`), and includes scripts for signing and verifying release manifests (`scripts/sign-manifest.mjs`, `scripts/verify-manifest.mjs`).

## Offline License Token Format (`FBM1`)

Tokens use the format `FBM1.<base64url(payload_json)>.<base64url(ed25519_sig_64)>`.

The JSON payload contains:

- `v` (must be `1`), `kid` (key ID), `jti` (license ID), `product` (must be `"fbmp"`), `customer`
- `iat` (issued-at UTC epoch seconds, `> 0`), `nbf` (not-before UTC epoch seconds, `>= 0`), `exp` (expiration UTC epoch seconds; `0` = perpetual)
- `warn_days` (default `30`), `grace_days` (default `14`), `max_major` (must be `>= 4` for `fbmp` v4.x)

Signatures are verified over `"FBM1." + payload_b64` against the compiled-in Ed25519 production public keys (`src/license/pubkeys.generated.h`), which are XOR-masked at compile time using `FBMP_BUILD_EPOCH`.

## License Discovery Order (`ResolveAndVerify`)

When a `Context` is created, `fbmp` searches for a license in this exact order (stopping at the first source specified):

1. `ContextOptions::license_text` (`fbmp_context_options::license_text`)
2. `ContextOptions::license_path` (`fbmp_context_options::license_path`)
3. `FBMP_LICENSE` environment variable (raw token text)
4. `FBMP_LICENSE_FILE` environment variable (file path, up to `16,384` bytes)
5. Default candidate file paths (`fbmp.lic`, up to `16,384` bytes):
   - `./fbmp.lic` (current working directory)
   - Directory containing the loaded `libfbmp` module (`GetModuleFileNameW` on Windows, `dladdr` on POSIX)
   - Directory containing the host executable (`_NSGetExecutablePath`, macOS only)
   - `%ProgramData%\fbm\fbmp.lic` (Windows) or `/etc/fbm/fbmp.lic` (POSIX)

## License States and Clock-Skew Protection

`VerifyLicense(token)` / `fbmp_verify_license(token, &out)` and `Context::license_info()` / `fbmp_context_license_info(ctx, &out)` return one of 13 `LicenseState` values:

| State | Usable | Mapped `StatusCode` | Meaning |
|---|---|---|---|
| `kValid` | Yes | `kOk` | Valid and outside warning window (or perpetual `exp == 0`). |
| `kExpiringSoon` | Yes | `kOk` | Within `warn_days` before `exp` (`expiring_soon = true`). |
| `kGracePeriod` | Yes | `kOk` | Between `exp` and `exp + grace_days * 86400` (`in_grace = true`). |
| `kMissing` | No | `kLicenseMissing` | No license found or empty token. |
| `kInvalidFormat` | No | `kLicenseInvalid` | Malformed token, Base64URL, JSON, or required fields. |
| `kUnknownKey` | No | `kLicenseInvalid` | `kid` not in compiled-in production keys. |
| `kInvalidSignature` | No | `kLicenseInvalid` | Ed25519 verification failed. |
| `kWrongProduct` | No | `kLicenseInvalid` | `product != "fbmp"`. |
| `kUnsupportedVersion` | No | `kLicenseInvalid` | `kVersionMajor > max_major`. |
| `kRevoked` | No | `kLicenseInvalid` | `jti` matches compiled-in revocation list (`kRevokedJtis`). |
| `kClockSkew` | No | `kLicenseInvalid` | System clock is more than 86,400 seconds (24 hours) behind `FBMP_BUILD_EPOCH` or `iat`. |
| `kNotYetValid` | No | `kLicenseInvalid` | Current time `< nbf`. |
| `kExpired` | No | `kLicenseExpired` | Current time `>= exp + grace_days * 86400`. |

At runtime, `CheckCachedLicense` performs an O(1) check on `Session::Create`, `Parse`, and `OpenStream`: if the license was initially usable and `exp > 0`, it only checks whether `CurrentUnixSeconds() >= grace_end`.

## Runtime Attestation (`fbmp_attest`)

`int fbmp_attest(const uint8_t nonce[32], uint8_t out_mac[64])` (backed by `fbmp::license::Attest`):

1. Decodes masked Ed25519 self-test vectors and runs both a positive verification check and a bit-flipped negative verification check. Returns failure (`0`) if either check does not behave as expected.
2. Unmasks the first compiled-in production public key (`keys[0].key`).
3. Computes `SHA-512("FBMATTEST1|fbmp|" || version || "|" || nonce[32] || keys[0].key[32])` into `out_mac[64]`.

## Release Package Integrity Manifests (`FBMINT1`)

`scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs` sign and verify installed release directories using Node.js `node:crypto` Ed25519 and SHA-512:

- `sign-manifest.mjs --dir <dir> --product fbmp --version <ver>`: Walks all files in `<dir>` (rejecting `.pdb` and `.dSYM/` debug artifacts), records each file's SHA-512 (base64url) and byte size, signs `FBMINT1.<base64url(payload)>` with `INTEGRITY_SIGNING_KEY` (PEM, 64-char hex, base64url, or base64 Ed25519 private key) and `INTEGRITY_KEY_ID` (default `ci-2026-01`), and writes `integrity.json`.
- `verify-manifest.mjs --dir <dir> --product fbmp`: Verifies the `FBMINT1` signature against the public key derived from `INTEGRITY_SIGNING_KEY`, validates every listed file's size and SHA-512 digest, and runs a negative tamper check on the signature.
