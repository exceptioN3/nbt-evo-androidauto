Required Notice: Copyright (c) 2026 josemalm32 (https://github.com/josemalm32)

NBT EVO Android Auto is a port of AAPlugin (from bmw-cic-mmi/aa) to the BMW NBT EVO
(HU_NBT2, TI OMAP5432 + Jacinto, QNX Neutrino 6.5.0 SP1) head unit, using the
HMI plugin ABI and conventions documented by nbt-evo-toolkit (MIT License).

This port is licensed under the PolyForm Noncommercial License 1.0.0 (LICENSE.md):
free to use, study, modify, and share for any noncommercial purpose.

Third-party & upstream components
---------------------------------
* AAPlugin (bmw-cic-mmi/aa), Copyright (c) 2026 josemalm32, PolyForm Noncommercial 1.0.0.
  Android Auto protocol core, QNX io-usb AOA host, audio/mic channel logic, i18n table.
* nbt-evo-toolkit, MIT License.
  NBT EVO platform documentation, QNX 6.5.0 ARMv7 ABI specification, reconstructed
  bmw::PluginApp / Parcel / DataTable / Map SDK headers, and LMPC-safe SSH deployment method.
* mbed TLS 3.6.7 (https://github.com/Mbed-TLS/mbedtls), Apache License 2.0.
  Used from bmw-cic-mmi/aa/third_party/mbedtls (or MBEDTLS_DIR). At build time,
  patches/mbedtls-3.6.7-x509-utc-offset.patch is applied to a build-directory copy.

Bundled sample certificate:
* certs/hu.crt and certs/hu.key are copied from bmw-cic-mmi/aa/certs (AAHU.CRT /
  AAHU.KEY), Copyright (c) 2026 josemalm32 / upstream. They are third-party
  Android Auto head-unit certificates provided for testing; replace them with
  your own if you have one.

Not included and not covered by this license:
* BMW firmware, PSdZData, or OEM shared libraries (libAppFramework.A.so,
  libCoreFramework.A.so, libscreen.so.1, libilmClient.gpp.so.1, libdce.so.1).
* QNX SDP 6.5.0 toolchain (BlackBerry QNX).

Only use on a vehicle you own, or one whose owner has explicitly authorized you to modify.
