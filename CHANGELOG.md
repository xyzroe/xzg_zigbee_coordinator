# Changelog

All notable changes to this component are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

- Library tooling and CI moved into the component: `tools/` (dbgen, dbci, check_handlers, libserver, logrecv) and `.github/workflows/zigbee-db.yml`; `run_dbci.sh` / `run_libclient.sh` no longer need the host repository.

## [0.1.0] - 2026-12-13

- First standalone release of the component (extracted from XZG_esp-idf into its own repository, renamed xzg_zigbee_coordinator; C symbols and Kconfig keep the `xzg_zigbee` / `XZG_ZIGBEE` prefix).
- Z-Stack and EZSP drivers, UART and TCP transports, device DB, interview, groups, diagnostics.
- ZCL handlers (common, Tuya, LUMI), device library client, MQTT, Home Assistant and HOMEd discovery, REST API.
- Host tests and a minimal example project.
