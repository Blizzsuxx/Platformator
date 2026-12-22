# Platformator

Platformator is a C++20 2D component-based game engine with script behaviors, JSON scene serialization, and a parallel broad-phase collision detector based on segmented interval lists and uniform spatial cells.

[Build and test](#build-and-test) · [Run examples](#run-examples) · [Editor](editor/README.md) · [Benchmarks](engine/benchmarks/README.md) · [Public API](engine/include/platformator/)

## Repository layout

| Path | Description |
| --- | --- |
| `engine/include/platformator/` | Public C++20 SDK headers |
| `engine/src/` | Core runtime, broad/narrow phase, TGS solver, rendering, audio, scene serialization |
| `editor/` | Optional native C++20 / SDL3 / Dear ImGui scene editor |
| `examples/` | Standalone demo projects (`mario`, `doom`, `crystal_citadel`, `swarm_relay`) |
| `engine/benchmarks/` | Cross-engine, upstream Box2D, and Linux `perf` PMU benchmarks and plotting |
| [Physics roadmap](docs/physics/README.md) | Performance findings, [implementation tasks](docs/physics/implementation.md) and [test instructions](docs/physics/testing.md) |
| `engine/tests/` | Automated CTest suite |
| `vendored/` | Bundled SDL3, Eigen, oneTBB, nlohmann/json, and Dear ImGui |
| `diplomski/` | Thesis document (`diplomski.odt`) |

## Build and test

Requirements: C++20 compiler, CMake 3.22+, Ninja, SDL system dependencies (Python 3.11+ for benchmark scripts).

```sh
# Release engine + editor (Linux)
cmake --preset default
cmake --build --preset default --parallel 6

# Automated tests
cmake --preset test
cmake --build --preset test --parallel 6
ctest --preset test

# Benchmark runners (Release, includes bundled Box2D)
cmake --preset benchmark
cmake --build --preset benchmark --parallel 6
ctest --preset benchmark
```

Launch the editor on Linux with `build/default/platformator_editor`. Debug builds use the `debug` preset. `PLATFORMATOR_ENABLE_DEBUG_LOGGING` and `PLATFORMATOR_ENABLE_DEBUG_DRAW` default to `AUTO` (enabled in `Debug`/`RelWithDebInfo`, disabled in `Release`).

To run the SDK installation/relocation smoke test explicitly:

```sh
ctest --test-dir build/test -R platformator_package_smoke --output-on-failure
```

## Run examples

Each example under `examples/` builds standalone with its own `default` preset:

```sh
(cd examples/mario && cmake --preset default && cmake --build --preset default --parallel 4)
build/mario/mario
```

See [DOOM 2.5D](examples/doom/README.md), [Crystal Citadel](examples/crystal_citadel/README.md), and [Swarm Relay](examples/swarm_relay/README.md) for controls and options.

To launch an arbitrary scene with the generic runner:

```sh
cmake --build --preset default --target main --parallel 4
build/default/main --scene /path/to/game.scene --asset-root /path/to/assets
```

## Embed or install

```cmake
add_subdirectory(path/to/Platformator platformator)
target_link_libraries(my_game PRIVATE Platformator::platformator)
```

Install the SDK (add `-DPLATFORMATOR_BUILD_EDITOR=OFF` for engine-only):

```sh
cmake --install build/default --prefix /path/to/sdk
```

Consumers link with `find_package(Platformator CONFIG REQUIRED)` and `Platformator::platformator`.

## Minimal usage

```cpp
#include <platformator/runtime.h>

platformator::RuntimeOptions options;
options.windowSettings.headless = true;
platformator::Runtime runtime(options);
runtime.simulateFrame(1.0 / 120.0);
```

See [editor/README.md](editor/README.md) for editor usage and [engine/benchmarks/README.md](engine/benchmarks/README.md#reproducing-the-thesis-evaluation-w--6) to reproduce the thesis benchmarks, `perf` PMU counters, and plots.
