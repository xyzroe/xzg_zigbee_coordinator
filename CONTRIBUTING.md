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

## Releases and dependencies

The chain is `xzg_radio_component` -> `xzg_zigbee_coordinator` (this repo) -> XZG (which also pins radio directly).
The ESP component manager takes only an exact git ref (tag, branch or commit), no semver range, so "not lower than" is kept by hand
and checked in XZG (`tools/test/deps_consistency_test.py`, weekly `deps-check.yml`; XZG `docs/DEPENDENCIES.md`).

Release checklist:

1. `idf_component.yml`: the `xyzroe/xzg_radio_component` pin is the radio tag this release was built and tested with
   (latest: `gh release view -R xyzroe/xzg_radio_component --json tagName -q .tagName`). No `TEMP` commit pins left.
2. `chore: release X.Y.Z` PR: new CHANGELOG section + `version:` in `idf_component.yml`; merge after green `gh pr checks`.
3. Tag the merge commit: `git fetch origin && git tag vX.Y.Z origin/main && git push origin vX.Y.Z`
   (`release.yml` creates the GitHub release from the CHANGELOG section); check `gh release view vX.Y.Z`.
4. Bump the consumer in the same work item: XZG `main/idf_component.yml` -> `version: vX.Y.Z`, refresh `dependencies.lock`
   (procedure in XZG `docs/DEPENDENCIES.md`), keep XZG's radio pin equal to the radio version required here.

After an `xzg_radio_component` release: bump its pin here first (fix(deps) PR + release), then XZG.
