# Corresponding source and license notices

The relative archive paths below are for the extracted release or Corresponding Source package. [Release downloads](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases)

## DSP ASIO Bridge

The bridge source archive comes from the revision shown in About. It contains the source of the launcher, WinUI application, ASIO host, VST3 editor and VST3 proxy, as well as resources and scripts to build and package the release. [Bridge source](sources/DSP-ASIO-Bridge-source.zip) · [GPL-3.0-only](licenses/DSP-ASIO-Bridge-GPL-3.0.txt) · [Additional permission](licenses/LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt)

The bridge ASIO host and the EqualizerAPO-XT ASIO wrapper use Steinberg ASIO SDK 2.3.4 under the GPLv3 option. The SDK source archive contains the headers used by the bridge and both original license files. [ASIO headers](sources/ASIO-SDK-2.3.4-headers.zip) · [Original SDK download](https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip)

The editor and proxy use Steinberg VST 3 SDK `v3.8.1_build_84`. The source archive contains the SDK root and the pinned base, cmake, pluginterfaces and public.sdk modules. The MIT text is embedded in both binaries. [VST 3 SDK source](sources/VST3-SDK-v3.8.1_build_84-source.zip) · [MIT license](licenses/LICENSE-Steinberg-VST3-MIT.txt)

## Microsoft components

The self-contained Windows App SDK 2.7.0 files include WinUI, DWrite and Runtime. The bridge displays the Microsoft license and records consent before initializing WinUI. WebView2 SDK 1.0.3719.77 and C++/WinRT 3.0.260818.1 carry their own notices. [Windows App SDK terms](licenses/Microsoft.WindowsAppSDK-license.txt) · [WebView2 SDK license](licenses/Microsoft.Web.WebView2-LICENSE.txt) · [C++/WinRT license](licenses/Microsoft.Windows.CppWinRT-LICENSE.txt) · [All notices](licenses/)

## EqualizerAPO-XT

The ASIO DLL, host EXE and the audio DLLs listed below come from the official EqualizerAPO-XT 2.97.0 x64 SSE2 package. The main XT code is GPL-2.0-or-later and the ASIO wrapper is GPLv3. The archive includes the pinned upstream build scripts and their configuration. The XT host uses the Xaymar vst2sdk header under BSD-3-Clause. [XT source](sources/EqualizerAPO-XT-2.97.0-source.zip) · [XT release](https://github.com/115dkk/EqualizerAPO-XT/releases/tag/v2.97.0) · [XT notices](licenses/EqualizerAPO-XT-ThirdPartyNotices.txt) · [Xaymar BSD-3-Clause](licenses/EqualizerAPO-XT-Xaymar-vst2sdk-BSD-3-Clause.txt)

| Files | License and corresponding source |
| --- | --- |
| `fftw3.dll` | FFTW 3.3.11, GPL-2.0-or-later. [Source](sources/fftw-3.3.11.tar.gz) |
| `sndfile.dll` | libsndfile 1.2.2, LGPL-2.1-or-later. [Source](sources/libsndfile-1.2.2.tar.gz) |
| `libmp3lame.dll` | LAME 3.100, LGPL. [Source](sources/lame-3.100.tar.gz) |
| `mpg123.dll` | mpg123 1.33.4, LGPL. [Source](sources/mpg123-1.33.4.tar.bz2) |
| `FLAC.dll` | FLAC 1.5.0, BSD-3-Clause. [Source](sources/flac-1.5.0.tar.gz) |
| `ogg.dll` | Ogg 1.3.6, BSD-3-Clause. [Source](sources/ogg-1.3.6.tar.gz) |
| `opus.dll` | Opus 1.5.2, BSD-3-Clause. [Source](sources/opus-1.5.2.tar.gz) |
| `vorbis.dll`, `vorbisenc.dll` | Vorbis 1.3.7, BSD-3-Clause. [Source](sources/vorbis-1.3.7.tar.gz) |

The recipes and patches match the SSE2 vcpkg revision. The remaining source dependencies include the muparserx parser, Highway, TCLAP and the VST3 interfaces used by XT. ASIO and VST are trademarks of Steinberg Media Technologies GmbH. [vcpkg recipes and patches](sources/vcpkg-ports-d87340acc4.zip) · [Full vcpkg revision](https://github.com/microsoft/vcpkg/tree/d87340acc46bdeda386037b38aca30136e667e47) · [muparserx parser](sources/xt-muparserx-source.zip) · [Highway](sources/xt-highway-1.4.0.zip) · [TCLAP](sources/xt-tclap-1.2.5.zip) · [XT VST3 interfaces](sources/xt-vst3-pluginterfaces.zip)

## External audio drivers

Install VB-Audio Hi-Fi Cable or Virtual Audio Cable (VAC) separately for audio input. Your DAC or audio interface manufacturer supplies the x64 ASIO driver for output. [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/) · [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm)
