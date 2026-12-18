# Changelog

## 1.0.8

### Русский

- **Аудиотракт:** Оба входа используют единый механизм запуска и остановки ASIO. Запуск драйвера больше не задерживает освобождение пакетов WASAPI.
- **Журнал:** Сведения о маршруте и версии драйвера сохраняются при заполнении журнала. Вместо повторяющихся сообщений Bypass записываются только переключения. Плановая запись на диск выполняется раз в пять минут.
- **Диагностика:** Добавлен режим «Непрерывная запись» с шагом 100 мс. Данные можно экспортировать после перезапуска приложения, даже если оно завершилось аварийно. При разрывах WASAPI сохраняются замеры за 5 секунд до и после события.
- **Интерфейс:** «Свернуть» оставляет окно на панели задач, «Закрыть» скрывает его в трее без остановки звука. Меню значка учитывает тему и масштаб Windows.
- **Установщик:** Перед обновлением и удалением установщик ждёт освобождения файлов обработчика VST3. Обновление сохраняет видимость значка без дублирования. При удалении приложения очищаются записи значка этой установки.

### English

- **Audio:** Both inputs now share the same ASIO startup and shutdown logic. Starting the driver no longer delays the release of WASAPI packets.
- **Log:** Routing and driver version details remain available when the log fills up. Only Bypass changes are logged instead of repeated progress messages. Scheduled writes occur every five minutes.
- **Diagnostics:** Added Continuous logging with 100 ms sampling. Saved data can be exported after restarting the app, even after a crash. WASAPI discontinuities now include five seconds of context before and after each event.
- **Interface:** Minimize keeps the window on the taskbar. Close hides it in the system tray without interrupting playback. The tray menu follows the Windows theme and display scale.
- **Installer:** The installer waits for the VST3 processor to release its files before updating or uninstalling. Updates preserve tray icon visibility without creating duplicates. Uninstalling removes the tray entries for that installation.

## 1.0.6

- **ASIO:** Added output telemetry recording callback delays, processing overruns, driver notifications, and structured system error codes.
- **Fault context:** On dropouts or errors, the log automatically captures 5 seconds of 100 ms telemetry before and after the event along with the observed cause and overall CPU load.
- **History:** Diagnostic retention increased to up to 10 hours of continuous playback (~4 MB per file), with fault blocks stored separately so routine telemetry cannot overwrite them.
- **Reliability:** Moved log writing to a background thread with a larger buffer and infrequent rewrites during long sessions to avoid interfering with playback; exported diagnostics remain free of paths, device names, and personal data.
- **Documentation:** Updated the built-in user guide (RU/EN), diagnostic log reference, and offline operation and privacy notes.

## 1.0.5

- For the WASAPI input, accept any compatible exclusive-mode player and ignore shared-mode streams.
- Leave ASIO driver selection empty when multiple drivers are available and no route is saved.
- Prevent slow WaveRT status polls from starving capture, and recover when the selected Windows endpoint returns.
- Add WaveRT buffer and discontinuity details to diagnostics, with driver counters separate from FIFO counters.
- Update the offline guide and package verification instructions.

## 1.0.4 — not released publicly

Version 1.0.4 was not published separately. Its changes were included in 1.0.5.

## 1.0.3

- Fixed a 1.0.2 regression: an ASIO driver's rejection of a specific sample rate is no longer shown as a missing clock. The bridge still retries when the clock is temporarily unavailable.

## 1.0.2

- Explain VAC startup FIFO shortages and distinguish probed ASIO rates from device limits.
- Rebind the selected Hi-Fi Cable endpoint when the source confirms its format again; retry ASIO rate negotiation when the driver has no clock.
- Show the negotiated PCM and ASIO formats, retain the previous log, and export selected diagnostics.
- Preserve third-party notices and add an optional application launch on the installer's final page.

## 1.0.1 — not released publicly

Version 1.0.1 was not published separately. Its changes were included in 1.0.2.

## 1.0.0

First public release of DSP ASIO Bridge for Windows 11 x64.

- Capture audio from VB-Audio Hi-Fi Cable or Virtual Audio Cable and send it to an ASIO device.
- Chain your own VST3 plug-ins, open their editors and view the chain's frequency response.
- Choose a portable ZIP or a per-user installer. The interface and offline guide are available in English and Russian.
