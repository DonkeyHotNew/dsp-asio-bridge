# Changelog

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
