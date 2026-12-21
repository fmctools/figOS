# Contributing to figOS

This page covers building, testing, the rules a change must pass, and how to send it.

## Build and run

[docs/getting-started.md](docs/getting-started.md) has the prerequisites for macOS, Linux and Windows. In short:

```bash
bin/figos doctor                       # what's missing, with the command to fix each
bin/figos sim                          # the whole firmware in the simulator
bin/figos-board flash                  # build and flash a board (ESP-IDF 5.5.2)
```

## Test before you send

No test workflows run in this repository (the one workflow drafts the wp2 firmware in FMC), so run the checks on your own computer before you open a pull request:

```bash
make -C tools/host test                # the OS's scenarios against their goldens, the harness's own tests
bin/figos check APP                    # for each app you changed: lint, static RAM, its scenarios, the budgets
bin/figos check APP --profile crowpanel-1.28   # the same at 240 × 240, when the change can affect the CrowPanel
```

`make test` must pass for any change under `components/figos/`, `tools/host/` or `main/`. A change that touches the
board layer or anything the simulator can't show (timing, the panel, the radio, the sensors) also needs a run on a
board; say in the pull request which board and what you checked.

### Goldens

Each scenario's shots are compared with reference images (goldens). Update them only when the change to what is drawn
is intended:

```bash
cd tools/host && make update-goldens    # the OS's goldens
bin/figos golden APP SCENARIO           # an app's goldens, from its last run
```

Look at the new images before committing them, and say in the commit which screens changed and why.

## The rules

- **Apps** follow the rules in [AGENTS.md](AGENTS.md) and [docs/apps.md](docs/apps.md). `bin/figos check` enforces
  most of them: colours only from the theme, text only in type roles, nothing that blocks, every bottom button an
  EdgeButton, static RAM under 8 KB, a scenario that visits every screen.
- **The OS** (`components/figos/`): keep the public API in `components/figos/include/` and everything else private.
  Every public name starts with `fig_` or `FIG_`. A change to the API says so in AGENTS.md in the same commit.
- **Internal RAM** is scarce on the board (about 30 KB free with Wi-Fi up). Put buffers and task stacks in PSRAM.
  `make test` budgets the OS's static RAM.
- **Board facts** go in the board's profile (`tools/figos/profiles/*.json`), with what was checked on the board and
  how. `make test` checks the firmware's constants against the profiles.
- **Documentation** says what is true now, in plain sentences.

## Commits and pull requests

- One change per commit. The subject names the area and says what changed, for example
  `Lamp: the colour ring follows a finger round the edge`.
- Explain in the body why, and what you ran to check it.
- No test workflows run in this repository. The test is the run on your computer (`make test`, `bin/figos check`).
- There are no published releases yet. `tools/board/make-release.py` builds a release folder from your own build.
- Don't add a workflow. Ask in an issue first if a change needs one.

## Licence

figOS is under the Apache License 2.0 (`LICENSE`). By sending a contribution you agree that it is licensed under the
same licence, as section 5 of the licence says. No contributor licence agreement or sign-off line is needed.
Third-party code must have a licence compatible with Apache-2.0, and goes in `NOTICE` with its licence file.

## Security

Report vulnerabilities privately, not in a public issue: see [SECURITY.md](SECURITY.md).
