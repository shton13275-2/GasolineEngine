# iOS build performance

## Baseline (before installed dependency cache)

[Build #465](https://github.com/shton13275-2/GasolineEngine/actions/runs/53076475912), commit `a1b4dca3b830f5a67f899ccfbc03200db40ae950`, iOS job `164355923836`, Xcode 16.4. The SDL source-cache lookup missed. The iOS app CMake configure took 391.9 seconds and generation took 0.1 seconds; the log contained 276 lines with "Looking for", including both checks and their results. The job succeeded.

The old cache stored only SDL3 sources: the SDL build and feature probes still ran for every clean build. The replacement uses the installed static SDL package with exact toolchain identity and checksum validation. Cold runs configure and compile the dependency with Ninja; warm runs skip both. The app is always configured and compiled separately with Xcode. The package uses SDL 3.2.10 and the same iPhoneOS arm64/iOS 15.0 target; dependency tests and examples are not linked by the engine.

## CI measurement procedure

1. Run Build on `ios/initial-support` with the new cache key absent. Confirm the "Build and install iOS SDL3 (cache miss)" step actually executes, the cache is saved, and the app, embedded Metal sources, IPA verification and Windows tests succeed.
2. Re-run the iOS job at the same commit. Confirm an exact cache hit and skipped dependency build; if the toolchain fingerprint differs or cache is absent, it is not a warm measurement.
3. Compare job elapsed time, cache restore, dependency build (cold only), app configure and app build using actual job timestamps and CMake log durations, not the total workflow time. Keep the toolchain versions and run/attempt identifiers alongside results.

No physical iPhone test is implied by CI. Initial cold/warm CI timings are not yet measured.

Initial implementation [#466](https://github.com/shton13275-2/GasolineEngine/actions/runs/53077852495) built and installed SDL successfully but failed architecture verification because Apple's `lipo` expects the input path before `-verify_arch arm64`. Both archive and app verification commands were corrected; this failed attempt is not counted as a successful cold benchmark.
