**English** | [Русский](DEPENDENCIES.ru.md)

# Dependencies and licenses

DSP ASIO Bridge is licensed under GPL-3.0-only. An additional permission under GPLv3 §7 covers distribution of the WinUI application with Windows App SDK. [GPLv3](LICENSE) · [Additional permission](LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt)

| Component | Version and terms |
| --- | --- |
| Windows App SDK and WinUI | 2.7.0. The build uses WinUI, DWrite and Runtime, with Base, Foundation and InteractiveExperiences as transitive dependencies. The packages include the self-contained runtime, the Microsoft license and its notices. The app records consent to the Microsoft terms before initializing WinUI. [NuGet](https://www.nuget.org/packages/Microsoft.WindowsAppSDK.WinUI/2.7.0) · [Terms](dsp_asio_bridge/licenses/Microsoft.WindowsAppSDK-license.txt) |
| WebView2 SDK and C++/WinRT | WebView2 1.0.3719.77 (BSD-3-Clause) and C++/WinRT 3.0.260818.1 (MIT). [WebView2 license](dsp_asio_bridge/licenses/Microsoft.Web.WebView2-LICENSE.txt) · [C++/WinRT license](dsp_asio_bridge/licenses/Microsoft.Windows.CppWinRT-LICENSE.txt) |
| Steinberg ASIO SDK | 2.3.4, under the GPLv3 option. The ASIO host uses three SDK headers. The packages include those headers and the original license texts. [Steinberg archive](https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip) · [License terms](dsp_asio_bridge/licenses/Steinberg-ASIO-SDK.txt) |
| Steinberg VST 3 SDK | `v3.8.1_build_84` (MIT). The build uses the SDK and pinned copies of `base`, `cmake`, `pluginterfaces` and `public.sdk`. VSTGUI and the examples are disabled. The bridge's editor and proxy embed the full MIT license text. [SDK](https://github.com/steinbergmedia/vst3sdk/blob/v3.8.1_build_84/CMakeLists.txt) · [MIT license](src/vst3-editor/LICENSE-Steinberg-VST3-MIT.txt) |
| EqualizerAPO-XT | v2.97.0, commit `a0d0832681345e85cabdac6b3949a16dbeb38917`. The packages include two XT components and nine audio libraries from the official x64 SSE2 package. XT's main code is GPL-2.0-or-later and its ASIO wrapper is GPLv3. The original notices and source are included. [XT release](https://github.com/115dkk/EqualizerAPO-XT/releases/tag/v2.97.0) · [Notices](dsp_asio_bridge/licenses/EqualizerAPO-XT-ThirdPartyNotices.txt) |
| XT audio libraries | FFTW 3.3.11 (GPL-2.0-or-later), libsndfile 1.2.2 (LGPL-2.1-or-later), LAME 3.100 and mpg123 1.33.4 (LGPL), plus FLAC 1.5.0, Ogg 1.3.6, Opus 1.5.2 and Vorbis 1.3.7 (BSD-3-Clause). The packages include the pinned sources, applicable licenses, and vcpkg recipes and patches. [vcpkg revision](https://github.com/microsoft/vcpkg/tree/d87340acc46bdeda386037b38aca30136e667e47) |
| Other XT source dependencies | Xaymar vst2sdk v0.4.0 (BSD-3-Clause), muparserx 4.0.13-eapo1 (BSD-2-Clause), Highway 1.4.0 (Apache-2.0), TCLAP 1.2.5 (MIT) and VST3 pluginterfaces `v3.8.0_build_66` (MIT). [License texts](dsp_asio_bridge/licenses/) · [XT build inputs](https://github.com/115dkk/EqualizerAPO-XT/blob/a0d0832681345e85cabdac6b3949a16dbeb38917/.github/simd-variants.psd1) |
| Windows SDK and Inno Setup | The x64 build targets Windows SDK 10.0.28000.0 and uses NuGet SDK BuildTools 10.0.26100.4654 for the UI. Windows provides AVRT, KS, ETW and COM. Inno Setup 6 builds the per-user installer. [Windows SDK](https://developer.microsoft.com/en-us/windows/downloads/windows-sdk/) · [Inno Setup license](https://jrsoftware.org/files/is/license.txt) |
| External audio drivers | For input, install VB-Audio Hi-Fi Cable or Virtual Audio Cable separately. For output, install the x64 ASIO driver supplied by your audio device manufacturer. [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/) · [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm) |

The packaging script pins the download URLs and SHA-256 hashes for external archives and the license files it verifies. Both binary packages and the separate Corresponding Source archive use the same inputs. [Packaging script and checksums](tools/packaging/Stage-Portable.ps1)

ASIO and VST are trademarks of Steinberg Media Technologies GmbH.
