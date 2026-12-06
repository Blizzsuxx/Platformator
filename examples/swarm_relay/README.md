# Swarm Relay

Pilot a courier through a drone storm and bring five relays online. Collect 12 gold sparks, then dock at the marked relay. Dashing protects your ship and turns each drone you cross into two charge. Successive drones in the same dash score more points. Normal collisions cost one hull and up to four charge. Each delivery repairs one hull and brings a bigger swarm into the arena. Finish all five relays to earn a time bonus. The game keeps your best score until you quit.

## Build and play

Run these commands from the Platformator repository root. The main README lists the build prerequisites. [Build prerequisites](../../README.md#build-and-test)

```sh
cmake -S examples/swarm_relay -B build/swarm_relay -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/swarm_relay --parallel 6
build/swarm_relay/swarm_relay
```

| Control | Action |
| --- | --- |
| Enter | Launch or relaunch |
| WASD or arrow keys | Fly |
| Space | Dash in your current direction, or the last direction you moved |
| P | Pause or resume |
| R | Restart |
| Esc | Quit |

The arrow points toward the next relay when it is off-screen. It turns mint when you have a full charge. The HUD shows your hull, charge, relay progress, dash cooldown, score, and live drone count.

## Platformator features in use

- The five waves aim for **128, 224, 336, 480, and 640 simultaneous drones**. Platformator integrates their kinematic rigid bodies at 120 Hz, detects overlaps with circle triggers, and delivers the contacts to the courier behavior. Collision masks admit courier-to-drone and courier-to-spark contacts.
- A scrolling camera reveals a world with **1,600 decorative sprites** plus arena rails, drones, sparks, and effects. The scene exercises Platformator's sprite visibility culling and draw ordering while sharing a single texture atlas.
- Drones, sparks, and particles reuse objects as they recycle. The game builds its scene with the public C++ API and can link either against the repository or an installed SDK via `CMAKE_PREFIX_PATH`.

The build copies the included assets next to the executable. Run a short smoke check with a hidden SDL window and software renderer.

```sh
build/swarm_relay/swarm_relay --smoke-steps 240
```

Regenerate the original atlas and synthesized WAVs with `python3 examples/swarm_relay/generate_assets.py`. Python is optional for building and playing.
