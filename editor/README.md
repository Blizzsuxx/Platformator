# Platformator Editor

Optional native C++20 / SDL3 / Dear ImGui scene editor for Platformator. It edits the same `.scene`, `.pttemplate`, and `.animset` JSON files used by the runtime; runtime-only games do not link editor or ImGui code.

## Build and launch

Linux is the primary supported platform (with an experimental MinGW-w64 Windows x64 cross-build).

```sh
cmake --preset default
cmake --build --preset default --parallel 4 --target platformator_editor
build/default/platformator_editor --project-root /path/to/project --asset-root /path/to/assets
```

If `--project-root` is omitted, the editor restores the last workspace; if `--asset-root` is omitted, it uses `<project-root>/assets`. Run `platformator_editor --help` for all CLI flags (e.g. `--scene`, `--no-restore`, `--ui-scale`).

Install on Linux (includes runtime libraries and resources):

```sh
cmake --install build/default --prefix /path/to/platformator-editor
```

Windows x64 cross-build from Linux (runtime launch unverified):

```sh
cmake -S . -B build/windows -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release -DPLATFORMATOR_BUILD_EDITOR=ON
cmake --build build/windows --parallel 4
cmake --install build/windows --prefix build/windows-editor
```

## Key features

- **Panels:** Hierarchy, Scene viewport, Inspector, Project & Assets browser, Console, and Animation Assets editor.
- **Authoring:** Undo/Redo, multi-object editing, drag-and-drop asset/template placement, scene and `.animset` tabs, and `SERIALIZABLE_SCRIPT` field discovery from C++ headers.
- **Build & Run:** Discovers CMake presets/targets, builds explicitly, and launches the game in a child process (with embedded Game view, pause/step/stop).
- **Asset paths:** Uses the engine's `assets/...` convention beneath the active asset root; editor layout and preferences are stored outside scene files.

## Tests

Editor tests run as part of the [test preset](../README.md#build-and-test) on Linux.
