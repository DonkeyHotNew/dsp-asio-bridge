[English](README.md) | **Русский**

# DSP ASIO Bridge

[![Последний выпуск](https://img.shields.io/github/v/release/DonkeyHotNew/dsp-asio-bridge?style=flat-square&label=%D0%92%D1%8B%D0%BF%D1%83%D1%81%D0%BA&color=2563eb)](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/latest)
[![Windows 11 x64](https://img.shields.io/badge/Windows-11%20x64-0078D6?style=flat-square)](#запуск-108)
[![ASIO SDK 2.3.4](https://img.shields.io/badge/ASIO%20SDK-2.3.4-c65a11?style=flat-square)](DEPENDENCIES.ru.md)
[![Плагины VST3 x64](https://img.shields.io/badge/%D0%9F%D0%BB%D0%B0%D0%B3%D0%B8%D0%BD%D1%8B-VST3%20x64-7c3aed?style=flat-square)](#цепочка-плагинов-и-ачх)
[![Лицензия GPL-3.0-only](https://img.shields.io/badge/%D0%9B%D0%B8%D1%86%D0%B5%D0%BD%D0%B7%D0%B8%D1%8F-GPL--3.0--only-238636?style=flat-square)](#лицензии-и-исходники)
[![Загрузки всех файлов выпусков](https://img.shields.io/github/downloads/DonkeyHotNew/dsp-asio-bridge/total?style=flat-square&label=%D0%97%D0%B0%D0%B3%D1%80%D1%83%D0%B7%D0%BA%D0%B8&color=0d9488)](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases)

DSP ASIO Bridge передаёт звук из виртуального кабеля на ASIO-выход в Windows. В мосте можно собрать цепочку собственных VST3-плагинов и посмотреть её АЧХ. Интерфейс и офлайн-руководство доступны на русском и английском.

<p align="center">
  <a href="docs/images/ru/devices-dark.png">
    <img src="docs/images/ru/devices-dark.png" width="764" alt="Вкладка «Устройства» с активным потоком VAC → ASIO, 48 кГц / 24 бита, и кнопкой «Калибровка VAC»">
  </a>
</p>

## Запуск 1.0.8

- **Windows 11 x64.** Сборка 22000 или новее.
- **Microsoft Visual C++ Redistributable v14 (x64).** Обязательный компонент. Выберите `vc_redist.x64.exe` на официальной [странице Microsoft](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist) или воспользуйтесь [прямой ссылкой на x64](https://aka.ms/vc14/vc_redist.x64.exe).
- **Windows App SDK 2.7.0.** Среда выполнения уже входит в поставку (self-contained). Отдельная установка не требуется.
- **Аудиодрайверы.** Для ввода отдельно установите [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm) или [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/), для вывода — x64 ASIO-драйвер от производителя ЦАП или аудиоинтерфейса.
- **Необязательные VST3-плагины.** Пользовательские x64 `.vst3` устанавливаются отдельно. Подборка готовых плагинов в комплект не входит.

> **Только для VB-Audio Hi-Fi Cable.** Перед запуском DSP ASIO Bridge полностью закройте штатное приложение **VB-Audio ASIO Bridge** или оставьте его в режиме **Pass Through (ASIO OFF)**. В режиме [ASIO Direct (ASIO ON)](https://vb-audio.com/Cable/VBCABLE_ReferenceManual.pdf#page=16) звук идёт в обход DSP ASIO Bridge, а ASIO-драйвер может оказаться занят.
>
> Если в меню VB-Audio ASIO Bridge отмечен пункт **System Tray (Run at Startup)**, рекомендуем снять отметку, чтобы приложение не запускалось вместе с Windows.

Оба пакета доступны на [странице выпусков GitHub](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/tag/v1.0.8).

| Пакет | Как запустить |
| --- | --- |
| Установщик EXE | Устанавливает мост для текущего пользователя без прав администратора. Папка по умолчанию — `%LocalAppData%\Programs\DspAsioBridge`. |
| Портативный ZIP | Распакуйте ZIP целиком и запустите `DspAsioBridge.exe` из корня. Сохраните структуру подпапок. |

Установщик и собственные бинарники моста имеют статус Authenticode `NotSigned`. При первом запуске неподписанного файла, скачанного через браузер, Windows может показать [предупреждение SmartScreen](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation). Сверьте SHA-256 скачанного файла со значением на странице выпусков. Затем проверьте распакованные или установленные файлы по `SHA256SUMS` из комплекта.

При первом запуске прочитайте условия Windows App SDK. На вкладке «Устройства» выберите вход, ASIO-драйвер и стереопару, затем запустите тракт. Офлайн-руководство доступно на вкладке «О программе».

**Автономность и приватность.** DSP ASIO Bridge работает полностью офлайн: в коде приложения нет сетевых вызовов, фоновой телеметрии и автоматической проверки обновлений, а его бинарники не импортируют сетевые библиотеки Windows (`WinSock`, `WinHTTP`, `WinINet`). Внешние ссылки (например, переход на GitHub в окне «О программе») открываются в системном браузере только по явному щелчку пользователя. Диагностический файл `asio-diagnostics.txt` создаётся локально по кнопке и фильтруется по строгому белому списку — в него попадают только числовые метрики и фиксированные статусы без путей, имён устройств, плагинов и личных данных. *(Сетевую активность сторонних VST3-плагинов и ASIO-драйверов, подключаемых пользователем, мост не контролирует.)*

## Буфер FIFO и дрейф тактовых частот

На вкладке **«Буфер FIFO»** задайте глубину и порог запуска для выбранного ASIO-драйвера. При активном потоке здесь видны заполнение буфера, число опустошений и переполнений и оценка дрейфа тактовых частот в ppm для Virtual Audio Cable или VB-Audio Hi-Fi Cable.

Для **VB-Audio Hi-Fi Cable** настройте **Max Latency** в панели управления кабелем согласно [рекомендациям производителя](https://vb-audio.com/Cable/VBCABLE_ReferenceManual.pdf#page=14). Это отдельная настройка кабеля, а не глубина FIFO моста или размер буфера ASIO.

Для Virtual Audio Cable (VAC) остановите тракт и нажмите **«Калибровка VAC»** на вкладке **«Устройства»**. Мост автоматически измерит дрейф и проверит поправки для семейств частот 44,1 и 48 кГц. Он сохранит их для выбранного ASIO-драйвера и применит подходящую поправку при запуске потока VAC или смене его формата.

<p align="center">
  <a href="docs/images/ru/fifo-dark.png">
    <img src="docs/images/ru/fifo-dark.png" width="764" alt="Вкладка «Буфер FIFO» при активном потоке с заполнением, счётчиками опустошений и переполнений и замером дрейфа">
  </a>
</p>

## Цепочка плагинов и АЧХ

На вкладке **«Цепочка плагинов»** добавьте свои VST3-плагины x64 и задайте порядок обработки.

Мост поддерживает нативные графические интерфейсы (GUI) VST3-плагинов. Если плагин предоставляет редактор, нажмите **«Открыть окно»** в его строке, чтобы открыть собственный интерфейс плагина в отдельном окне.

Кнопка **«График АЧХ»** показывает суммарное влияние включённых плагинов. На снимках три плагина работают на частоте 48 кГц.

<p align="center">
  <a href="docs/images/ru/plugins-dark.png">
    <img src="docs/images/ru/plugins-dark.png" width="764" alt="Вкладка «Цепочка плагинов» в тёмной теме с тремя включёнными VST3-плагинами">
  </a>
</p>

<p align="center">
  <a href="docs/images/ru/response-dark.png">
    <img src="docs/images/ru/response-dark.png" width="764" alt="Измеренная АЧХ той же цепочки из трёх плагинов при 48 кГц">
  </a>
</p>

## Сборка из исходников

Установите Visual Studio 2026 или соответствующие Build Tools с MSVC v145 (C++20), MSBuild и поддержкой восстановления пакетов NuGet, а также Windows 11 SDK `10.0.28000.0`. Понадобятся Git, Windows PowerShell 5.1, системный `tar.exe`, CMake 4.2 или новее и Inno Setup 6 (`ISCC.exe`).

Откройте Windows PowerShell, клонируйте тег выпуска и запустите сборку.

```powershell
git clone --branch v1.0.8 --depth 1 https://github.com/DonkeyHotNew/dsp-asio-bridge.git
Set-Location dsp-asio-bridge

$sdk = .\tools\packaging\Stage-Portable.ps1 -PrepareInputs
cmake --preset windows-x64-ui -DBRIDGE_LOCALE_EN=OFF "-DASIO_SDK_ROOT=$($sdk.AsioSdkRoot)" "-DVST3_SDK_ROOT=$($sdk.Vst3SdkRoot)"
cmake --build --preset windows-x64-ui-release

.\tools\packaging\Stage-Portable.ps1 `
    -BuildDirectory .\build\windows-x64-ui\src\winui `
    -Destination .\build\staging\dsp_asio_bridge `
    -OutputDirectory .\build\release
```

`-PrepareInputs` скачивает закреплённые Steinberg ASIO SDK 2.3.4, Steinberg VST 3 SDK `v3.8.1_build_84`, EqualizerAPO-XT 2.97.0 и сторонние архивы исходников, затем сверяет SHA-256 каждого файла. MSBuild восстанавливает закреплённые пакеты NuGet при сборке.

Используйте новый каталог staging и свободные имена файлов. Если упаковщик не находит `ISCC.exe`, укажите `-IsccPath`. ZIP, установщик EXE и архив соответствующих исходников появятся в `build/release`.

## Лицензии и исходники

Код моста распространяется по [GPL-3.0-only](LICENSE), с [дополнительным разрешением](LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt) для Windows App SDK. См. [зависимости](DEPENDENCIES.ru.md), [сторонние уведомления](dsp_asio_bridge/THIRD-PARTY-NOTICES.txt) и [историю изменений](CHANGELOG.md).

В бинарных пакетах есть папка `sources`. Полный архив `DspAsioBridge-1.0.8-corresponding-source.zip` доступен на [странице выпусков GitHub](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/tag/v1.0.8).

## Поддержка проекта

Если проект DSP ASIO Bridge оказался вам полезен и вы хотите поддержать его развитие:

- [Поддержать на Ko-fi](https://ko-fi.com/donkeyhotnew/tip) (Международные карты / PayPal)
- [Поддержать на Boosty](https://boosty.to/donkeyhotnew/donate) (Банковские карты / МИР / СБП)

<!-- markdownlint-configure-file { "MD033": { "allowed_elements": ["p", "a", "img"] }, "MD041": false } -->
