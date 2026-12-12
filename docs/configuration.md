# Configuration (defconfig + MODULES)

Board defconfigs under `boards/<board>/defconfig` carry hardware facts
only (RAM, IRQ lines, which drivers the board wires up).  What ships on
top -- samples, business features -- is app config:

```sh
cmake -B build/stm32f407zg-explorer -DBOARD=stm32f407zg-explorer \
    -DMODULES="samples/commands/audio;samples/commands/button"
```

## MODULES and Kconfig fragments

- Each `MODULES` entry is either a directory (its `prj.conf` merges over
  the board defconfig seed) or a `.config` fragment file; later entries
  win.
- Samples live in `samples/<group>/<name>/` (`Kconfig` +
  `CMakeLists.txt` + a self-enabling `prj.conf`) and are picked up
  automatically: the directory name maps to the gating symbol
  `CONFIG_SAMPLE_<NAME>`.
- Fragments re-apply on every regeneration and pin their symbols over
  `menuconfig` edits -- change the fragment, not `.config`.

## Sample groups (`samples/application/` vs `samples/commands/`)

- `samples/application/` samples override the board's weak `main()`
  (`include/eas/app.h`) and self-start at boot.  **At most one** may be
  linked per image (a second fails the link with a duplicate `main`).
  They are dual-mode (own build entry or a `MODULES` entry), always
  selected one at a time, never group-expanded.
- `samples/commands/` samples are command-driven demos, modules only
  (their `CMakeLists.txt` is a bare `eas_library()` registration).
  `-DMODULES=samples/commands` takes the whole group, and a single one
  rides along from an application entry the same way.

## Third-party samples and `build.py`

Third-party-dependent samples (`bleprph`, `fs`) require `-DMANIFEST`
(or `build.py --ext <manifest.yaml or dir>`) when built as standalone
entries -- see `docs/external-content.md`.

`build.py` wraps both build entries:

- `--app <name>` configures `samples/application/<name>` as the build
  entry (build tree `build/<name>`).
- Without `--app`, the platform checkout itself is the entry (build tree
  `build/<board>` with `/` replaced by `_`).
- `--module <dir>...` passes `MODULES` entries; `--module ''` clears
  cached modules from an earlier configure.
