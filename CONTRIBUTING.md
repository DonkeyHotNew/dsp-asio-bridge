# Contributing to DSP ASIO Bridge

Thanks for helping improve DSP ASIO Bridge. Please follow the [Code of Conduct](CODE_OF_CONDUCT.md).

## Reporting bugs

Use the [Bug report form](https://github.com/DonkeyHotNew/dsp-asio-bridge/issues/new?template=bug_report.yml). Include the package type, app version, Windows 11 build, input cable, exact x64 ASIO driver name, audio format, and steps to reproduce. Check the offline guide on the About tab before submitting. See the [security policy](SECURITY.md) for reporting vulnerabilities.

## Submitting pull requests

1. Base your changes on `main` and keep each pull request focused on one change.
2. Follow the [build steps in the README](README.md#build-from-source) exactly. Use C++20, MSVC v145, CMake, and MSBuild for the Windows x64 Release build.
3. Test audio-related changes on real hardware with the relevant x64 ASIO drivers. In the pull request, list the input cable, device model, driver name, sample rates, and bit depths tested. State which checks you could run.
4. Use the [pull request template](.github/PULL_REQUEST_TEMPLATE.md) to explain what changed, link any related issue, and record the build and test results.

Contributions must comply with [GPL-3.0-only](LICENSE) and applicable [third-party license terms](DEPENDENCIES.md). Keep binaries, large archives, and secrets out of commits.
