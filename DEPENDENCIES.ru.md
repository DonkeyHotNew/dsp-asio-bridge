[English](DEPENDENCIES.md) | **Русский**

# Компоненты и лицензии

Собственный код DSP ASIO Bridge распространяется по GPL-3.0-only. Отдельное разрешение по §7 регулирует совместную поставку WinUI с Windows App SDK. [GPLv3](LICENSE) · [Дополнительное разрешение](LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt)

| Компонент | Версия и условия |
| --- | --- |
| Windows App SDK и WinUI | 2.7.0. Подключены WinUI, DWrite и Runtime с транзитивными Base, Foundation и InteractiveExperiences. Поставляются файлы self-contained runtime, Microsoft license и notices. Приложение получает согласие с условиями Microsoft перед инициализацией WinUI. [NuGet](https://www.nuget.org/packages/Microsoft.WindowsAppSDK.WinUI/2.7.0) · [Условия](dsp_asio_bridge/licenses/Microsoft.WindowsAppSDK-license.txt) |
| WebView2 SDK и C++/WinRT | WebView2 1.0.3719.77, BSD-3-Clause. C++/WinRT 3.0.260818.1, MIT. [WebView2](dsp_asio_bridge/licenses/Microsoft.Web.WebView2-LICENSE.txt) · [C++/WinRT](dsp_asio_bridge/licenses/Microsoft.Windows.CppWinRT-LICENSE.txt) |
| Steinberg ASIO SDK | 2.3.4, выбран вариант GPLv3. Хост использует три заголовка. Соответствующие заголовки и исходные тексты лицензии включены в комплект. [Архив Steinberg](https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip) · [Условия](dsp_asio_bridge/licenses/Steinberg-ASIO-SDK.txt) |
| Steinberg VST 3 SDK | `v3.8.1_build_84`, MIT. Нужны SDK и закреплённые модули `base`, `cmake`, `pluginterfaces`, `public.sdk`. VSTGUI и примеры отключены. Полный MIT-текст включён в собственные редактор и прокси. [SDK](https://github.com/steinbergmedia/vst3sdk/blob/v3.8.1_build_84/CMakeLists.txt) · [MIT](src/vst3-editor/LICENSE-Steinberg-VST3-MIT.txt) |
| EqualizerAPO-XT | v2.97.0, ревизия `a0d0832681345e85cabdac6b3949a16dbeb38917`. Из официального пакета x64 SSE2 входят два компонента XT и девять библиотек. Основной код GPL-2.0-or-later, ASIO wrapper GPLv3. Поставляются оригинальные уведомления и исходники. [Выпуск XT](https://github.com/115dkk/EqualizerAPO-XT/releases/tag/v2.97.0) · [Уведомления](dsp_asio_bridge/licenses/EqualizerAPO-XT-ThirdPartyNotices.txt) |
| Аудиобиблиотеки XT | FFTW 3.3.11 GPL-2.0-or-later, libsndfile 1.2.2 LGPL-2.1-or-later, LAME 3.100 LGPL, mpg123 1.33.4 LGPL, FLAC 1.5.0, Ogg 1.3.6, Opus 1.5.2 и Vorbis 1.3.7 BSD-3-Clause. В комплекте есть закреплённые источники, применимые тексты лицензий, рецепты и патчи vcpkg. [Ревизия vcpkg](https://github.com/microsoft/vcpkg/tree/d87340acc46bdeda386037b38aca30136e667e47) |
| Другие исходники XT | Xaymar vst2sdk v0.4.0 BSD-3-Clause, muparserx 4.0.13-eapo1 BSD-2-Clause, Highway 1.4.0 Apache-2.0, TCLAP 1.2.5 MIT и VST3 pluginterfaces `v3.8.0_build_66` MIT. [Обозначения и лицензии](dsp_asio_bridge/licenses/) · [Входы сборки XT](https://github.com/115dkk/EqualizerAPO-XT/blob/a0d0832681345e85cabdac6b3949a16dbeb38917/.github/simd-variants.psd1) |
| Windows SDK и Inno Setup | Windows SDK 10.0.28000.0 для сборки x64, NuGet SDK BuildTools 10.0.26100.4654 для инструментов сборки UI. Системные AVRT, KS, ETW и COM предоставляет Windows. Inno Setup 6 используется для компиляции per-user установщика. [Windows SDK](https://developer.microsoft.com/en-us/windows/downloads/windows-sdk/) · [Лицензия Inno Setup](https://jrsoftware.org/files/is/license.txt) |
| Внешние драйверы | Поддерживаемые варианты захвата — VB-Audio Hi-Fi Cable и Virtual Audio Cable. Установите выбранный кабель отдельно. Для вывода установите x64 ASIO-драйвер от производителя аудиоустройства. [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/) · [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm) |

Точные URL, контрольные суммы SHA-256 внешних архивов и проверяемых лицензий находятся в скрипте упаковки. Для двух бинарных пакетов и отдельного архива соответствующих исходников используются одни входы. [Упаковка и контрольные суммы входов](tools/packaging/Stage-Portable.ps1)

ASIO и VST — товарные знаки Steinberg Media Technologies GmbH.
