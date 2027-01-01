# iOS build performance

## Baseline (before installed dependency cache)

[Build #465](https://github.com/shton13275-2/GasolineEngine/actions/runs/53076475912), commit `a1b4dca3b830f5a67f899ccfbc03200db40ae950`, iOS job `164355923836`, Xcode 16.4. The SDL source-cache lookup missed. The iOS app CMake configure took 391.9 seconds and generation took 0.1 seconds; the log contained 276 lines with "Looking for", including both checks and their results. The job succeeded.

The old cache stored only SDL3 sources: the SDL build and feature probes still ran for every clean build. The replacement uses the installed static SDL package with exact toolchain identity and checksum validation. Cold runs configure and compile the dependency with Ninja; warm runs skip both. The app is always configured and compiled separately with Xcode. The package uses SDL 3.2.10 and the same iPhoneOS arm64/iOS 15.0 target; dependency tests and examples are not linked by the engine.

## CI measurement procedure

1. Run Build on `ios/initial-support` with the new cache key absent. Confirm the "Build and install iOS SDL3 (cache miss)" step actually executes, the cache is saved, and the app, embedded Metal sources, IPA verification and Windows tests succeed.
2. Re-run the iOS job at the same commit. Confirm an exact cache hit and skipped dependency build; if the toolchain fingerprint differs or cache is absent, it is not a warm measurement.
3. Compare job elapsed time, cache restore, dependency build (cold only), app configure and app build using actual job timestamps and CMake log durations, not the total workflow time. Keep the toolchain versions and run/attempt identifiers alongside results.

No physical iPhone test is implied by CI. 

Initial implementation [#466](https://github.com/shton13275-2/GasolineEngine/actions/runs/53077852495) built and installed SDL successfully but failed architecture verification because Apple's `lipo` expects the input path before `-verify_arch arm64`. Both archive and app verification commands were corrected; this failed attempt is not counted as a successful cold benchmark.

## Verified results (2027-01-01)

[Build #467](https://github.com/shton13275-2/GasolineEngine/actions/runs/53078059868), tested commit `65c7f76084ef1c98ed61128b39f5bf1259566990`. Both iOS jobs succeeded. The exact same SDL3 cache key was used.

| Measurement | Old #465 | #467 attempt 1 (cold) | #467 attempt 2 (warm) |
|---|---:|---:|---:|
| iOS job elapsed (API start/end) | 452 s | 97 s | 59 s |
| SDL3 standalone configure | included in app | 26.9 s | skipped |
| SDL3 standalone build | included in app | 17.778 s | skipped |
| SDL3 dependency step total | included in app | 51 s | skipped |
| App CMake configure (CMake log) | 391.9 s | 14.5 s | 14.8 s |
| App build step | 26 s | 7 s | 12 s |
| SDL3 cache restore | miss | miss | hit (2 s step) |

- Cold iOS job `164360992982`: SDK/toolchain fingerprint, dependency install/checksums/arm64, embedded Metal compilation, unsigned app build, IPA ZIP/assets/identifier/architecture/static-linkage checks and upload passed. Cache saved.
- Warm iOS job `164361947030`: exact cache hit, dependency build skipped, checksum/architecture validation and all subsequent app/IPA checks passed. Installed SDL3 cache size 1,693,313 bytes compressed. Warm total was 86.9% shorter than the old job and 39.2% shorter than cold, measured on these runs only.
- Windows job `164360992791`: MSVC Release, engine-only build, Smoke Test, CTest 14/14 (0.15 s) and artifact upload passed.
- iOS IPA artifact IDs: cold `18376253244`, warm `18376434521` (793,666 bytes each); Windows artifact `18376437775`.
- Physical iPhone startup and rendering were not tested. Future toolchain/runner changes, cache eviction or a changed build script can produce a cold run; future timings may differ.
