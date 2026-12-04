# Licensing

fbmp parses only with a valid license.
The token is checked once, when the `Context` is made, and the cached result is checked again (in constant time) by `Session::Create`, `Parse`, `ParseBytes` and `OpenStream`.
The code is in `src/license/`; tokens are issued by the `fbmcp-l` tool, which fbme shares.

## The token

```
FBM1.<base64url(payload JSON)>.<base64url(Ed25519 signature)>
```

The signature covers `FBM1.<payload>`. The payload holds `v` (1), `kid` (which public key), `jti` (license id), `product` (must be `fbmp`), `customer`, `iat`, `nbf`, `exp` (0: perpetual), `warn_days`, `grace_days` and `max_major`.
Ed25519 and SHA-512 are implemented in `src/license/ed25519_verify.cc`, with no external crypto library.

## Where fbmp looks

The first of these that is set wins (`ResolveAndVerify`, `src/license/license.cc:656`):

1. `ContextOptions::license_text` (C: `fbmp_context_options.license_text`): the token itself.
2. `ContextOptions::license_path`: a file holding the token.
3. The environment variable `FBMP_LICENSE`: the token.
4. The environment variable `FBMP_LICENSE_FILE`: a file.
5. A file named `fbmp.lic`, in this order: the current folder; the folder of the fbmp library; the folder of the executable (macOS); `/etc/fbm/fbmp.lic` (POSIX); `%ProgramData%\fbm\fbmp.lic` (Windows).

A license file larger than 16 KB is ignored.

## Checks, in order

`VerifyToken` (`license.cc:536`) gives one `LicenseState`:

| State | When |
|---|---|
| `kMissing` | No token found, or an empty one. |
| `kInvalidFormat` | Not `FBM1.x.y`, bad base64url, bad JSON, or a missing field. |
| `kUnknownKey` | No compiled-in public key has this `kid`. |
| `kInvalidSignature` | The signature does not verify. |
| `kRevoked` | The `jti` is on the compiled-in revocation list. |
| `kWrongProduct` | `product` is not `fbmp` (an fbme token is refused). |
| `kUnsupportedVersion` | fbmp's major version is above `max_major`. |
| `kClockSkew` | The clock is more than one day before the build time or before `iat`. |
| `kNotYetValid` | Before `nbf`. |
| `kExpired` | After `exp` plus `grace_days`. |
| `kGracePeriod` | After `exp`, within `grace_days`. Still usable. |
| `kExpiringSoon` | Within `warn_days` of `exp`. Still usable. |
| `kValid` | Usable. |

Unusable states make every parse call fail with status `LicenseMissing`, `LicenseInvalid` or `LicenseExpired`. A license that expires while the process runs stops working at the end of its grace period.

## Reading the state

```cpp
fbmp::LicenseInfo info = ctx.license_info();   // state, usable, expires_at, customer, license_id, ...
fbmp::LicenseInfo other = fbmp::VerifyLicense(token);  // check a token without a Context
```

C: `fbmp_context_license_info(ctx, &info)` and `fbmp_verify_license(token, &info)`, where `info.size = sizeof(info)` is set by the caller.

## Keys and builds

- Public keys are compiled in from `src/license/pubkeys.generated.h`, which `fbmcp-l export-pubkeys` writes. Every build, test builds included, trusts only these real keys. No build trusts fbmcp-l's test keys.
- The tests need a real license. `tests/CMakeLists.txt` takes `FBMP_LICENSE` at configure time (CI: the `FBMP_LICENSE` GitHub secret), else `../fbmcp-l/fbmp/issued/fbmcp-ci.lic`, and passes it as `FBMP_LICENSE`. The fbme bridge test does the same for `FBME_LICENSE` (`examples/CMakeLists.txt`).
- `tests/license_test.cc` reads the test key from `testdata/license/vectors.json` (`testPublicKeyHex`) and gives it to the verifier itself. `testdata/license/expired.lic` is a real license that expired in January 2026.
- `FBMP_BUILD_EPOCH` (the configure time by default) is the floor for the clock-skew check.
