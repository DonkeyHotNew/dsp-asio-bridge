# Changelog

## 1.0.2

- Explain VAC startup FIFO shortages and distinguish probed ASIO rates from device limits.
- Rebind the selected Hi-Fi Cable endpoint when the source confirms its format again; retry ASIO rate negotiation when the driver has no clock.
- Show the negotiated PCM and ASIO formats, retain the previous log, and export selected diagnostics.
- Preserve third-party notices and add an optional application launch on the installer's final page.

## 1.0.0

First public release of DSP ASIO Bridge for Windows 11 x64.

- Capture audio from VB-Audio Hi-Fi Cable or Virtual Audio Cable and send it to an ASIO device.
- Chain your own VST3 plug-ins, open their editors and view the chain's frequency response.
- Choose a portable ZIP or a per-user installer. The interface and offline guide are available in English and Russian.
