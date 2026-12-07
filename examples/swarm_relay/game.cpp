#include "game.h"

#include <platformator/audio.h>
#include <platformator/circlecollider.h>
#include <platformator/rigidbody.h>
#include <platformator/runtime.h>
#include <platformator/scriptcomponent.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <random>
#include <unordered_map>
#include <utility>

#include "presentation.h"

namespace swarm {
namespace {
constexpr uint64_t PilotGroup = 1 << 0;
constexpr uint64_t DroneGroup = 1 << 1;
constexpr uint64_t SparkGroup = 1 << 2;
constexpr float DashDuration = 0.23f;
constexpr float DashCooldown = 0.95f;
constexpr float DockRadius = 1.55f;
constexpr float Turn = 2.0f * std::numbers::pi_v<float>;
constexpr SDL_Color IdleRelay{92, 130, 167, 255};
constexpr SDL_Color LiveRelay{44, 154, 131, 255};
const Vec Start{39.0f, 24.0f};
const std::array<Vec, RelayCount> RelaySites{
    {{55.0f, 14.0f}, {65.0f, 36.0f}, {20.0f, 37.0f}, {13.0f, 11.0f}, {39.0f, 24.0f}}};

enum class Sound { Dash, Spark, Hit, Relay, Lost };
constexpr std::array SoundPaths{"assets/dash.wav", "assets/spark.wav", "assets/hit.wav",
                                "assets/relay.wav", "assets/lost.wav"};

struct Drone {
    GameObject* object = nullptr;
    Rigidbody* body = nullptr;
    bool seeker = false;
    float direction = 1.0f;
    float speed = 0.0f;
    float phase = 0.0f;
    float respawn = 0.0f;
    Vec heading = Vec::UnitX();
};

struct Spark {
    GameObject* object = nullptr;
    float respawn = 0.0f;
};

struct Particle {
    Sprite* sprite = nullptr;
    Vec velocity = Vec::Zero();
    float life = 0.0f;
    float duration = 0.0f;
};

CircleCollider* trigger(GameObject* object, float radius, uint64_t group, uint64_t mask) {
    object->addComponent<CircleCollider>(radius);
    auto* collider = object->getComponent<CircleCollider>();
    collider->setIsTrigger(true);
    collider->setCollisionGroup(group);
    collider->setCollisionMask(mask);
    return collider;
}

float tickDown(float timer, float dt) {
    return std::max(0.0f, timer - dt);
}

class Game final : public Behavior {
   public:
    Game(platformator::Runtime& runtime, bool startImmediately);

    GameObject* pilotObject() const {
        return pilot->getGameObject();
    }

    void fixedUpdate(double timeDelta) override;
    void lateUpdate(double timeDelta) override;
    void onCollisionEnter(const Collision*, Collider* other, double) override;

    std::string getTypeName() const override {
        return "SwarmRelay";
    }

    void serialize(nlohmann::json&) const override {}

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}

   private:
    void reset(Mode next);
    void setMode(Mode next);
    void haltMotion();
    void play(Sound sound);

    bool isDown(SDL_Scancode key) const {
        return getRuntime().isKeyDown(key);
    }

    float random(float lower, float upper);
    Vec openPosition(float clearance);
    void movePilot(float dt, bool dashPressed);
    void spawnDrone(Drone& drone);
    void moveDrones(float dt);
    void recycleSparks(float dt);
    void chargeUp(int amount, int points);
    void dock();
    void burst(const Vec& position, SDL_Color color, int count, float speed);
    void updateParticles(float dt);

    Presentation view;
    Sprite* pilot = nullptr;
    Rigidbody* pilotBody = nullptr;
    Audio* audio = nullptr;
    std::array<Asset::Reference<AudioWrapper>, SoundPaths.size()> sounds;
    std::array<Drone, WaveSizes.back()> drones{};
    std::array<Spark, 84> sparks{};
    std::array<Sprite*, RelayCount> relays{};
    Sprite* targetRing = nullptr;
    std::array<Particle, 160> particles{};
    // Pool addresses stay stable, so the pilot can route an engine contact directly to its slot.
    std::unordered_map<const Collider*, Drone*> droneContacts;
    std::unordered_map<const Collider*, Spark*> sparkContacts;
    std::mt19937 rng{0xb11d5u};

    Hud hud;
    Mode mode = Mode::Title;
    Vec facing = Vec::UnitX();
    Vec dashDirection = Vec::UnitX();
    float elapsed = 0.0f;
    float dashLeft = 0.0f;
    float cooldown = 0.0f;
    float protectedFor = 0.0f;
    float sparkSoundDelay = 0.0f;
    float trailDelay = 0.0f;
    std::size_t nextParticle = 0;
    int dashChain = 0;
    int best = 0;
    bool wasDash = false;
    bool wasPause = false;
    bool wasRestart = false;
    bool wasEnter = false;
    bool wasEscape = false;
};

Game::Game(platformator::Runtime& runtime, bool startImmediately) : view(runtime) {
    pilot = view.sprite(Tile::Ship, Start, {1.45f, 1.45f}, 12);
    pilotObject()
        ->setName("Courier")
        ->addComponent<Rigidbody>(KINEMATIC, false)
        ->addComponent<Audio>();
    pilotBody = pilotObject()->getComponent<Rigidbody>();
    audio = pilotObject()->getComponent<Audio>();
    audio->setGain(0.38f);
    trigger(pilotObject(), 0.43f, PilotGroup, DroneGroup | SparkGroup);
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        sounds[i] = Asset::retain(runtime.loadAudio(SoundPaths[i]));
    }

    droneContacts.reserve(drones.size());
    for (std::size_t i = 0; i < drones.size(); ++i) {
        Drone& drone = drones[i];
        drone.seeker = i % 4 == 0;
        drone.direction = (i / 2) % 2 == 0 ? 1.0f : -1.0f;
        const Tile tile = drone.seeker ? Tile::Seeker : Tile::Drifter;
        const float radius = drone.seeker ? 0.39f : 0.35f;
        drone.object =
            view.sprite(tile, Vec::Zero(), {1.14f, 1.14f}, 7, {255, 255, 255, 255}, nullptr, false)
                ->getGameObject();
        drone.object->setTag(drone.seeker ? "Seeker" : "Drifter")
            ->addComponent<Rigidbody>(KINEMATIC, false);
        drone.body = drone.object->getComponent<Rigidbody>();
        droneContacts.emplace(trigger(drone.object, radius, DroneGroup, PilotGroup), &drone);
    }

    sparkContacts.reserve(sparks.size());
    for (Spark& spark : sparks) {
        spark.object = view.sprite(Tile::Charge, Vec::Zero(), {0.71f, 0.71f}, 5,
                                   {255, 255, 255, 255}, nullptr, false)
                           ->getGameObject();
        spark.object->setTag("Spark");
        sparkContacts.emplace(trigger(spark.object, 0.36f, SparkGroup, PilotGroup), &spark);
    }

    for (int i = 0; i < RelayCount; ++i) {
        view.sprite(Tile::Ring, RelaySites[i], {5.0f, 5.0f}, -6, {41, 75, 98, 255});
        relays[i] = view.sprite(Tile::Relay, RelaySites[i], {3.28f, 3.28f}, 1, IdleRelay);
        relays[i]->getGameObject()->setName("Relay " + std::to_string(i + 1));
    }
    targetRing = view.sprite(Tile::Ring, RelaySites.front(), {3.85f, 3.85f}, 2);
    for (Particle& particle : particles) {
        particle.sprite =
            view.sprite(Tile::Particle, Vec::Zero(), {0.32f, 0.32f}, 9, Mint, nullptr, false);
    }

    reset(startImmediately ? Mode::Playing : Mode::Title);
}

void Game::reset(Mode next) {
    hud = {};
    elapsed = dashLeft = cooldown = protectedFor = sparkSoundDelay = trailDelay = 0.0f;
    dashChain = 0;
    facing = dashDirection = Vec::UnitX();
    pilotBody->setVelocity(Vec::Zero());
    pilotObject()->setPosition(Start)->setRotation(0.0f);
    pilot->setColor(255, 255, 255);

    for (std::size_t i = 0; i < drones.size(); ++i) {
        Drone& drone = drones[i];
        drone.body->setVelocity(Vec::Zero());
        drone.object->setActive(false);
        drone.respawn = 0;
        if (i < static_cast<std::size_t>(WaveSizes.front())) {
            spawnDrone(drone);
        }
    }
    for (std::size_t i = 0; i < sparks.size(); ++i) {
        Spark& spark = sparks[i];
        Vec position = openPosition(2.0f);
        if (i < 6) {
            position = Start + Vec(2.25f + 1.6f * i, -0.7f * i);
        }
        spark.respawn = 0;
        spark.object->setPosition(position)->setActive(true);
    }
    for (Sprite* relay : relays) {
        relay->setColor(IdleRelay);
    }
    targetRing->getGameObject()->setPosition(RelaySites.front())->setActive(true);
    targetRing->setColor(IdleRelay);
    for (Particle& particle : particles) {
        particle.life = 0;
        particle.sprite->getGameObject()->setActive(false);
    }
    nextParticle = 0;

    view.follow(Start);
    view.showHud(hud);
    setMode(next);
}

void Game::setMode(Mode next) {
    mode = next;
    if (next != Mode::Playing) {
        haltMotion();
    }
    if (next == Mode::Won || next == Mode::Lost) {
        best = std::max(best, hud.score);
    }
    view.showMode(mode, hud.score, best, hud.relays);
}

void Game::haltMotion() {
    pilotBody->setVelocity(Vec::Zero());
    for (Drone& drone : drones) {
        drone.body->setVelocity(Vec::Zero());
    }
}

float Game::random(float lower, float upper) {
    return std::uniform_real_distribution<float>(lower, upper)(rng);
}

Vec Game::openPosition(float clearance) {
    const Vec origin = pilotObject()->getPosition();
    Vec position;
    do {
        position = {random(1.2f, ArenaWidth - 1.2f), random(1.2f, ArenaHeight - 1.2f)};
    } while ((position - origin).squaredNorm() < clearance * clearance);
    return position;
}

void Game::spawnDrone(Drone& drone) {
    drone.speed = random(3.6f, 6.6f) + 0.26f * hud.relays;
    drone.phase = random(0.0f, Turn);
    drone.heading = {drone.direction, 0.0f};
    drone.object->setPosition(openPosition(8.0f))
        ->setRotation(drone.direction > 0 ? 0.0f : std::numbers::pi_v<float>)
        ->setActive(true);
    ++hud.drones;
}

void Game::moveDrones(float dt) {
    const auto limit = static_cast<std::size_t>(WaveSizes[hud.relays]);
    const Vec playerPosition = pilotObject()->getPosition();
    for (std::size_t i = 0; i < limit; ++i) {
        Drone& drone = drones[i];
        if (!drone.object->getActive()) {
            drone.respawn = tickDown(drone.respawn, dt);
            if (drone.respawn > 0) {
                continue;
            }
            spawnDrone(drone);
        }

        Vec position = drone.object->getPosition();
        if (position.x() < -0.7f || position.x() > ArenaWidth + 0.7f) {
            position.x() = position.x() < 0 ? ArenaWidth + 0.65f : -0.65f;
            drone.object->setPosition(position);
        }

        const Vec toPilot = playerPosition - position;
        drone.phase += dt * 1.55f;
        const float drift = std::sin(drone.phase);
        Vec velocity{drone.direction * drone.speed, drift * 1.65f};
        const float distanceSquared = toPilot.squaredNorm();
        if (drone.seeker && distanceSquared > 0.01f && distanceSquared < 92.0f) {
            const Vec chase = toPilot / std::sqrt(distanceSquared) * (drone.speed * 1.10f);
            velocity = drone.body->getVelocity() * (1.0f - 5.0f * dt) + chase * (5.0f * dt);
        }

        const float nextY =
            std::clamp(position.y() + velocity.y() * dt, 0.85f, ArenaHeight - 0.85f);
        velocity.y() = (nextY - position.y()) / dt;
        drone.body->setVelocity(velocity);

        if (drone.seeker && velocity.squaredNorm() > 0.01f) {
            const Vec direction = velocity.normalized();
            if (drone.heading.dot(direction) < 0.995f) {
                drone.heading = direction;
                drone.object->setRotation(std::atan2(direction.y(), direction.x()));
            }
        }
    }
}

void Game::recycleSparks(float dt) {
    for (Spark& spark : sparks) {
        if (spark.object->getActive()) {
            continue;
        }
        spark.respawn = tickDown(spark.respawn, dt);
        if (spark.respawn == 0.0f) {
            spark.object->setPosition(openPosition(4.5f))->setActive(true);
        }
    }
}

void Game::movePilot(float dt, bool dashPressed) {
    const auto held = [&](SDL_Scancode a, SDL_Scancode b) { return isDown(a) || isDown(b); };
    Vec movement{static_cast<float>(held(SDL_SCANCODE_D, SDL_SCANCODE_RIGHT) -
                                    held(SDL_SCANCODE_A, SDL_SCANCODE_LEFT)),
                 static_cast<float>(held(SDL_SCANCODE_S, SDL_SCANCODE_DOWN) -
                                    held(SDL_SCANCODE_W, SDL_SCANCODE_UP))};
    if (!movement.isZero(0)) {
        movement.normalize();
        facing = movement;
    }

    if (dashPressed && cooldown == 0.0f) {
        dashDirection = facing;
        dashLeft = DashDuration;
        cooldown = DashCooldown;
        dashChain = 0;
        play(Sound::Dash);
    }

    Vec velocity = movement * 10.8f;
    Vec direction = facing;
    if (dashLeft > 0) {
        direction = dashDirection;
        velocity = dashDirection * 34.0f;
        if (trailDelay == 0.0f) {
            burst(pilotObject()->getPosition() - 0.45f * direction, Mint, 3, 3.5f);
            trailDelay = 0.023f;
        }
    }

    const Vec position = pilotObject()->getPosition();
    const Vec target = position + velocity * dt;
    const Vec bounded{std::clamp(target.x(), 0.85f, ArenaWidth - 0.85f),
                      std::clamp(target.y(), 0.85f, ArenaHeight - 0.85f)};
    pilotBody->setVelocity((bounded - position) / dt);
    pilotObject()->setRotation(std::atan2(direction.y(), direction.x()));
    pilot->setAlpha(protectedFor > 0 && std::fmod(protectedFor, 0.16f) < 0.07f ? 100 : 255);
}

void Game::fixedUpdate(double timeDelta) {
    const auto pressed = [](bool down, bool& previous) {
        return !std::exchange(previous, down) && down;
    };
    const bool dashPressed = pressed(isDown(SDL_SCANCODE_SPACE), wasDash);
    const bool pausePressed = pressed(isDown(SDL_SCANCODE_P), wasPause);
    const bool restartPressed = pressed(isDown(SDL_SCANCODE_R), wasRestart);
    const bool enterPressed =
        pressed(isDown(SDL_SCANCODE_RETURN) || isDown(SDL_SCANCODE_KP_ENTER), wasEnter);
    const bool escapePressed = pressed(isDown(SDL_SCANCODE_ESCAPE), wasEscape);

    if (escapePressed) {
        SDL_Event event{};
        event.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&event);
        return;
    }
    if (restartPressed ||
        (enterPressed && (mode == Mode::Title || mode == Mode::Won || mode == Mode::Lost))) {
        reset(Mode::Playing);
    }
    if (pausePressed && (mode == Mode::Playing || mode == Mode::Paused)) {
        setMode(mode == Mode::Playing ? Mode::Paused : Mode::Playing);
    }
    if (mode != Mode::Playing) {
        return;
    }

    const float dt = static_cast<float>(timeDelta);
    elapsed += dt;
    dashLeft = tickDown(dashLeft, dt);
    cooldown = tickDown(cooldown, dt);
    protectedFor = tickDown(protectedFor, dt);
    sparkSoundDelay = tickDown(sparkSoundDelay, dt);
    trailDelay = tickDown(trailDelay, dt);
    movePilot(dt, dashPressed);
    moveDrones(dt);
    recycleSparks(dt);
    updateParticles(dt);
}

void Game::play(Sound sound) {
    audio->playAndForget(sounds[static_cast<std::size_t>(sound)].get());
}

void Game::chargeUp(int amount, int points) {
    hud.charge = std::min(ChargeNeeded, hud.charge + amount);
    hud.score += points;
    if (sparkSoundDelay == 0.0f) {
        play(Sound::Spark);
        sparkSoundDelay = 0.07f;
    }
}

void Game::onCollisionEnter(const Collision*, Collider* other, double) {
    if (mode != Mode::Playing || !other->getGameObject()->getActive()) {
        return;
    }

    if (auto found = sparkContacts.find(other); found != sparkContacts.end()) {
        Spark& spark = *found->second;
        spark.object->setActive(false);
        spark.respawn = random(1.0f, 2.7f);
        burst(spark.object->getPosition(), Gold, 7, 4.0f);
        chargeUp(1, 10);
        return;
    }

    const auto found = droneContacts.find(other);
    if (found == droneContacts.end() || (dashLeft == 0.0f && protectedFor > 0.0f)) {
        return;
    }

    Drone& drone = *found->second;
    drone.body->setVelocity(Vec::Zero());
    drone.object->setActive(false);
    drone.respawn = random(0.9f, 2.2f);
    --hud.drones;
    if (dashLeft > 0) {
        burst(drone.object->getPosition(), Mint, 10, 7.0f);
        chargeUp(2, 25 + 10 * dashChain++);
        return;
    }

    --hud.hull;
    hud.charge = std::max(0, hud.charge - 4);
    protectedFor = 1.05f;
    burst(pilotObject()->getPosition(), Coral, 18, 8.0f);
    if (hud.hull == 0) {
        play(Sound::Lost);
        setMode(Mode::Lost);
    } else {
        play(Sound::Hit);
    }
}

void Game::dock() {
    const Vec site = RelaySites[hud.relays];
    relays[hud.relays]->setColor(LiveRelay);
    ++hud.relays;
    hud.hull = std::min(MaxHull, hud.hull + 1);
    hud.charge = 0;
    hud.score += 200 + 75 * hud.relays;
    protectedFor = std::max(protectedFor, 0.75f);
    burst(site, Mint, 32, 11.0f);
    play(Sound::Relay);

    if (hud.relays == RelayCount) {
        hud.score += std::max(0, 1000 - static_cast<int>(elapsed * 8));
        targetRing->getGameObject()->setActive(false);
        setMode(Mode::Won);
        return;
    }

    targetRing->getGameObject()->setPosition(RelaySites[hud.relays]);
    // Stagger new arrivals while keeping the wave active across the entire arena.
    for (int i = WaveSizes[hud.relays - 1]; i < WaveSizes[hud.relays]; ++i) {
        drones[i].respawn = random(0.06f, 1.3f);
    }
}

void Game::lateUpdate(double) {
    const Vec position = pilotObject()->getPosition();
    if (mode == Mode::Playing && hud.charge == ChargeNeeded &&
        (RelaySites[hud.relays] - position).squaredNorm() <= DockRadius * DockRadius) {
        dock();
    }

    const bool hasTarget = hud.relays < RelayCount;
    const bool ready = hud.charge == ChargeNeeded;
    if (hasTarget && mode == Mode::Playing) {
        const float wave = 0.5f + 0.5f * std::sin(elapsed * (ready ? 9.0f : 4.0f));
        const float scale = 1.0f + 0.13f * wave;
        targetRing->getGameObject()->setScale({scale, scale});
        targetRing->setColor(ready ? Mint : IdleRelay);
        targetRing->setAlpha(static_cast<Uint8>(130 + 120 * wave));
        relays[hud.relays]->setColor(ready ? Mint : IdleRelay);
    }

    view.follow(position);
    view.showTarget(hasTarget ? RelaySites[hud.relays] : position, ready, mode == Mode::Playing);
    hud.dashReady = 1.0f - cooldown / DashCooldown;
    view.showHud(hud);
}

void Game::burst(const Vec& position, SDL_Color color, int count, float speed) {
    for (int i = 0; i < count; ++i) {
        Particle& particle = particles[nextParticle];
        nextParticle = (nextParticle + 1) % particles.size();
        const float angle = random(0.0f, Turn);
        particle.velocity = Vec(std::cos(angle), std::sin(angle)) * random(0.3f * speed, speed);
        particle.duration = particle.life = random(0.18f, 0.44f);
        const float size = random(0.14f, 0.38f);
        particle.sprite->setColor(color);
        particle.sprite->setWidth(size);
        particle.sprite->setHeight(size);
        particle.sprite->getGameObject()->setPosition(position)->setActive(true);
    }
}

void Game::updateParticles(float dt) {
    for (Particle& particle : particles) {
        if (particle.life == 0.0f) {
            continue;
        }
        GameObject* object = particle.sprite->getGameObject();
        particle.life = tickDown(particle.life, dt);
        if (particle.life == 0.0f) {
            object->setActive(false);
        } else {
            object->setPosition(object->getPosition() + particle.velocity * dt);
            particle.sprite->setAlpha(
                static_cast<Uint8>(255.0f * particle.life / particle.duration));
        }
    }
}
}  // namespace

void buildGame(platformator::Runtime& runtime, bool startImmediately) {
    auto game = std::make_unique<Game>(runtime, startImmediately);
    auto* script =
        game->pilotObject()->addComponent<ScriptComponent>()->getComponent<ScriptComponent>();
    script->addBehavior(game.get());
    game.release();
}
}  // namespace swarm
