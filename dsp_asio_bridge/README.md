# DSP ASIO Bridge for Windows 11 x64

This ZIP supports English and Russian. DSP ASIO Bridge selects the language automatically from the Windows display language: Russian for Russian, English otherwise. [User guide](docs/guide.en.html) · [Verify the package](docs/signature.en.html)

## Before you start

- Use Windows 11 x64. On a clean installation, install the current [Microsoft Visual C++ v14 Redistributable for x64](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist#latest-supported-version) before launching. Update it if Windows reports a missing `MSVCP140_ATOMIC_WAIT.dll`, `MSVCP140.dll` or `VCRUNTIME140.dll`.
- For audio playback, install the Windows x64 ASIO driver from your audio device manufacturer's support site and one supported virtual cable. Choose [VB-Audio Hi-Fi Cable & ASIO Bridge](https://vb-audio.com/Cable/) or [Virtual Audio Cable (VAC)](https://vac.muzychenko.net/en/download.htm). The guide uses VAC 4.71 Trial.
- **VB-Audio Hi-Fi Cable only.** Quit VB-Audio ASIO Bridge or use **Pass Through (ASIO OFF)**. **ASIO Direct (ASIO ON)** bypasses DSP ASIO Bridge and may block access to the ASIO driver. We recommend clearing **System Tray (Run at Startup)** if checked. See the [Hi-Fi Cable setup steps](docs/guide.en.html#devices).

## Start

1. Extract the entire ZIP to a folder and run **DspAsioBridge.exe** from its root. Keep the `app`, `docs`, `licenses` and `sources` folders in place. The installer's final page selects **Launch DSP ASIO Bridge** by default. Clear the checkbox to finish without launching the app.
2. On first launch, read the original [Microsoft Windows App SDK terms](licenses/Microsoft.WindowsAppSDK-license.txt). Accepting opens the main window and saves your decision in `windows-app-sdk.ini`. Declining or closing the dialog ends that launch.
3. On **Devices**, select the audio input, x64 ASIO driver and stereo output pair, then click **Start**. The DAC output indicator becomes active when output starts. For setup and troubleshooting, see the [user guide](docs/guide.en.html).

The DAC output badge appears on **Devices** and **FIFO buffer**. Its speaker indicates inactive output with a dimmed red-slash icon, silent test output with a bright red-slash icon, or active output with green waves.

## Settings and diagnostics

Open the settings folder from **About**. Settings and logs are stored in `%LOCALAPPDATA%\dsp_asio_bridge` and written as ASCII without a BOM. Device and driver names are displayed as provided by Windows. Settings from the old format are not migrated.

## Sources and licenses

DSP ASIO Bridge is distributed free of charge. See [components and corresponding source](SOURCES.md), [third-party notices](THIRD-PARTY-NOTICES.txt), [source archive](sources/DSP-ASIO-Bridge-source.zip) and [SHA-256 checksums](SHA256SUMS). The original license texts are in [licenses](licenses/).
