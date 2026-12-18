# Platformator

Platformator is a C++20 2D game engine with a component model, script behaviors, scene serialization and parallel collision detection. Embed the runtime in a game or launch a scene with the desktop runner.

[Build and test](#build-and-test) · [Examples](examples/) · [Public API](engine/include/platformator/) · [Editor](editor/README.md) · [Benchmarks](engine/benchmarks/README.md)

## Reading the engine

| Start with | Follow the code | Check the behavior |
| --- | --- | --- |
| One simulation step | [Runtime](engine/src/core/runtime.cpp) → [GameManager::runSimulationStep](engine/src/core/gamemanager.cpp) → [deferred changes](engine/src/core/gamemanagermutations.cpp) | [Runtime steps](engine/tests/runtime_step_test.cpp), [callback mutations](engine/tests/callback_mutation_test.cpp) |
| Collision detection | [PhysicsManager::step](engine/src/physics/physicsmanager.cpp) → [grid](engine/src/physics/broadphase/grid.cpp) → [segmented interval list](engine/src/physics/broadphase/segmentedintervallist.cpp) → [narrow phase](engine/src/physics/physicsnarrowphase.cpp) | [Interval and pair tests](engine/tests/regression_tests.cpp), [work counters](engine/tests/runtime_work_test.cpp) |
| Contact response | [Solver](engine/src/physics/physicssolver.cpp) → [substeps](engine/src/physics/physicssolvertypes.h) | [Support and sleep](engine/tests/physics_support_test.cpp), [contact events](engine/tests/contact_events_test.cpp) |
| Scenes and assets | [Scene transitions](engine/src/core/gamemanagerscene.cpp) → [serialization](engine/src/scene/) → [assets](engine/src/assets/) | [Scene transitions](engine/tests/scene_transition_contract_test.cpp), [asset roots](engine/tests/asset_root_contract_test.cpp) |

The [reference paper](paper/) describes the broad-phase algorithm. The [thesis draft](diplomski/) describes an earlier revision.

## Build and test

Use a C++20 compiler, CMake 3.21+ with presets, Ninja, and SDL system development prerequisites. SDL3, Eigen, oneTBB and the other library sources are bundled. Benchmark tools use Python 3.11+.

The default preset builds an optimized Release engine with debug logging and drawing disabled. On Linux it also builds the editor.

```sh
cmake --preset default
cmake --build --preset default --parallel 6
```

On Linux, launch the editor with `build/default/platformator_editor`. For Debug, replace
`default` with `debug` in both commands and the executable path.

Set `PLATFORMATOR_ENABLE_DEBUG_LOGGING` for engine diagnostic logs and
`PLATFORMATOR_ENABLE_DEBUG_DRAW` for runtime overlays and standalone pause and step controls.
Each CMake setting defaults to `AUTO`, which enables the feature in `Debug` and
`RelWithDebInfo` and disables it in other build types. Set either to `ON` or `OFF`
to override its default independently. For example, `cmake --preset debug -DPLATFORMATOR_ENABLE_DEBUG_LOGGING=OFF`
keeps the debug overlays available in a quieter build.

The test and benchmark presets use separate build directories.

```sh
cmake --preset test
cmake --build --preset test --parallel 6
ctest --preset test

cmake --preset benchmark
cmake --build --preset benchmark --parallel 6
ctest --preset benchmark
```

The test profile enables engine/editor tests and their observation counters.
The benchmark profile uses Release without those counters and builds the bundled Box2D sources. It requires CMake 3.22+. The test preset
excludes the heavyweight SDK installation/relocation smoke test; run it explicitly
with `ctest --test-dir build/test -R platformator_package_smoke --output-on-failure`.

## Run a scene

Build the generic scene runner explicitly.

```sh
cmake --build --preset default --target main --parallel 4
build/default/main --scene /path/to/game.scene --asset-root /path/to/assets
```

Headless scenes must use physics-compatible resources; texture/audio asset loading requires the corresponding desktop backend. Tests own their fixture assets under `engine/tests/fixtures/assets`; nonempty asset requests must resolve successfully and do not automatically fall back. Desktop options include `--window-width`, `--window-height`, `--fullscreen`, `--maximized`, `--keep-aspect-ratio`, `--debug-draw` and `--start-paused`.

Each standalone example has a `default` preset. From its directory under `examples/`, run `cmake --preset default` and `cmake --build --preset default`. The executable and its assets go under `build/<example>/` at the repository root. [Build and play Doom](examples/doom/README.md#build--run)

In **Swarm Relay**, collect charge, dash through drones, and power five relays as the swarm grows from 128 to 640 moving colliders. [Build and play Swarm Relay](examples/swarm_relay/README.md)

Game pause (F5 with debug drawing enabled, or the editor's Pause control) freezes game audio along with simulation. Playback positions and fades resume from where they stopped; sounds requested while paused wait for resume. Single-stepping keeps audio suspended. Individually paused sounds retain their state, and editor asset previews remain independent.

Call `platformator::Runtime::current().requestScreenshot("frame.png")` from game code to save the next rendered frame. For captures without a display, set `windowSettings.hidden = true` and use `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy SDL_RENDER_DRIVER=software`. When stepping the runtime yourself, use `simulateAndRenderFrame(timeDelta)` to produce the frame.

## Embed or install

```cmake
add_subdirectory(path/to/Platformator platformator)
target_link_libraries(my_game PRIVATE Platformator::platformator)
```

Install the default build with `cmake --install build/default --prefix /path/to/sdk`. For an engine-only SDK, configure with `cmake --preset default -DPLATFORMATOR_BUILD_EDITOR=OFF` before building and installing. Consumers use `find_package(Platformator CONFIG REQUIRED)` with that prefix in `CMAKE_PREFIX_PATH`, then the same target. Public headers are under `engine/include/platformator`; consumers do not need private source paths or hand-written dependency link lists. The installed SDK and example support prefix relocation.

On Linux, configure and build the `default` preset, then install to add `bin/platformator_editor` plus its SDK runtime libraries, editor resources and license notices. The editor can also be cross-built and installed for Windows x64 with MinGW-w64. The default docking layout is compiled into the editor. See [editor installation instructions](editor/README.md#build-and-launch). A relocated Linux CLI launch is covered, and the Windows runtime layout can be checked from the cross-build. Native Windows launch and a live installed GUI launch remain unverified.

## Runtime lifecycle

```cpp
#include <platformator/runtime.h>

RuntimeOptions options;
options.windowSettings.headless = true;
platformator::Runtime runtime(options);
runtime.simulateFrame(1.0 / 120.0);
```

One Runtime may be active at a time. It owns objects, components and assets. Returned raw pointers are borrowed. Use typed `ObjectReference<T>` for references that must survive lifecycle changes.

After the step callback and `fixedUpdate()`, physics applies queued edits before solving contacts. If resolving a kinematic contact changes a position, physics refreshes affected contacts before solving dynamic bodies. After integration, physics publishes the new geometry for collision callbacks and raycasts. At each point the broad phase processes pending grid changes and the narrow phase checks only queued pairs. A trigger that overlaps before the solve and separates during movement sends Enter then Exit in the same step. A crossing between samples can still go undetected. Transform edits from `update()` and `lateUpdate()` reach physics on the next step. Idle registration publishes newly added colliders while keeping those late edits queued. Cleanup settles changes from collision exit callbacks before destruction.

`Rigidbody::hasSupportContact()` and `getSupportContactCount()` inspect the body's last published contact normals using current attachments, activation and trigger state. A non-static body has support when a solid contact pushes sufficiently against gravity. A floor can become a wall without another Enter event. The count scans all adjacent candidate pairs and the boolean query stops at the first match. Sleeping does not depend on these queries.

A child inherits its parent's translation. A `Rigidbody` integrates its own local velocity, and the contact solver ignores inherited velocity. Collision impulses do not propagate through the hierarchy. For reliable solid collision response, place the rigidbody and collider on the moving root or under stationary ancestors. Sprites and trigger colliders can follow a moving parent.

Scripts can request scene replacement or clearing during callbacks. The runtime commits these requests after callbacks finish. During `loadScene()`, the runtime prepares the object graph, resolves behavior references and validates active colliders against the new physics grid before retiring the previous scene. If preparation fails, the previous scene and its save path remain in place.

Behaviors added at runtime resolve their references immediately before their first `start()`. Behaviors enter ordinary dispatch after successful startup. An exception from `start()` propagates to the caller and leaves the committed scene in place. If the caller continues stepping, startup resumes at the behavior that threw. Earlier successful starts do not repeat.

All asset references use case-preserving `assets/...` paths beneath the configured asset root. Scene-relative, animation-relative and absolute asset paths are unsupported. `onDestroy` can read attached components but cannot perform structural edits. Interactive running uses fixed 1/120 steps. Explicit stepping executes one caller-specified tick.

## Asset values

Include `<platformator/assets.h>` to declare `Texture`, `AudioClip`, `AnimationClip` and `Template` fields. List them in `SERIALIZABLE_SCRIPT` alongside object references. The scene stores an asset path or `null`, and the loader resolves the path before the behavior starts.

```cpp
auto icon = runtime.loadTexture("assets/textures/icon.png");
sprite->setTexture(icon);
audio->play(runtime.loadAudio("assets/audio/jump.wav"));
animator->play(runtime.loadAnimationClip("assets/animations/idle.animset"));
auto* instance = runtime.loadTemplate("assets/templates/item.pttemplate").instantiate();
```

The runtime loaders return copyable values. Keep a copy while you need the loaded resource. Components retain their own copies. The last copy releases the cached resource, and runtime shutdown invalidates any remaining copies. Check a value with `if (icon)` before use. Read its properties directly with methods such as `icon.getWidth()` and `clip.getFrames()`.

A path constructor such as `Texture icon("assets/textures/icon.png")` defers loading until `icon.resolve(runtime)` or script resolution. The call returns `true` when the asset is bound and `false` for an empty or expired value or a deferred template. A required asset that fails to load raises an exception.

Use `AnimationClip::fromDocument(json)` and `clip.toDocument()` to read and write full animation files.

## Editor and benchmarks

The optional [native editor](editor/README.md) edits the same scene files as the runner. Linux is the primary development platform. See the editor guide for platform limitations and controls.

For workload definitions, plotting and comparisons, see the [benchmark guide](engine/benchmarks/README.md). List commands without running a capture with `python3 engine/benchmarks --help`.
