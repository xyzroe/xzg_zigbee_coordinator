# Contributing

- Open an issue before larger changes.
- Use Conventional Commit messages (`feat:`, `fix:`, `docs:`, `refactor:`, `test:`, `chore:`).
- The component must not depend on the application: no includes from the host project, integration only through `include/`.
- Never rename, transfer or make private this repository and never move the `ddb` branch or its library files: deployed gateways download the device library from `raw.githubusercontent.com/xyzroe/xzg_zigbee_coordinator/ddb`.
- Radio detection / flashing code belongs to [xzg_radio_component](https://github.com/xyzroe/xzg_radio_component), not here.
- Run the host tests before sending a change: `R=$PWD/../xzg_radio_component sh host_test/run.sh` (needs a checkout of xzg_radio_component). Add a test for new logic that does not need hardware. Library/CI changes: `host_test/run_dbci.sh` and `run_libclient.sh` (need a homed-service-zigbee clone).
- Build the example: `cd examples/minimal && idf.py set-target esp32s3 && idf.py build`.
- Behaviour follows homed-service-zigbee (names of properties, actions, exposes); keep it that way unless noted.
- Contributions are licensed under the component license (GPL-3.0).
