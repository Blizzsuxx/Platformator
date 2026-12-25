#include "core/gamemanager.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <json.hpp>
#include <numbers>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/constants.h"
#include "core/flatmap.h"
#include "core/flatset.h"
#include "core/pathmanager.h"
#include "core/runtimeaccess.h"
#include "core/slotpool.h"
#include "physics/broadphase/aabb.h"
#include "physics/broadphase/grid.h"
#include "physics/broadphase/localsortarray.h"
#include "physics/broadphase/segmentedintervallist.h"
#include "physics/physicsgeometry.h"
#include "physics/physicsmanager.h"
#include "platformator/animationclip.h"
#include "platformator/animator.h"
#include "platformator/audio.h"
#include "platformator/boxcollider.h"
#include "platformator/camera.h"
#include "platformator/circlecollider.h"
#include "platformator/rigidbody.h"
#include "platformator/runtime.h"
#include "platformator/scene.h"
#include "platformator/scriptcomponent.h"
#include "platformator/sprite.h"
#include "platformator/texture.h"
#include "test_support.h"

namespace {
using platformator::Runtime;

constexpr double kTimeStep = FRAME_TIME;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void simulateFrames(Runtime& gameManager, int frameCount) {
    for (int frameIndex = 0; frameIndex < frameCount; ++frameIndex) {
        gameManager.simulateFrame(kTimeStep);
    }
}

void drainPhysicsQueuesAndDeleteMarkedObjects(Runtime& gameManager) {
    gameManager.simulateFrame(kTimeStep);
}

void destroyObjects(Runtime& gameManager, const std::vector<int>& objects) {
    for (int id : objects) {
        if (auto* object = gameManager.getObjectById(id)) {
            gameManager.destroyGameObject(static_cast<GameObject*>(object));
        }
    }

    drainPhysicsQueuesAndDeleteMarkedObjects(gameManager);
}

class SceneScope {
   public:
    explicit SceneScope(Runtime& gameManager) : gameManager(gameManager), objects() {}

    ~SceneScope() {
        destroyObjects(gameManager, objects);
    }

    void add(GameObject* object) {
        objects.push_back(object->getId());
    }

    void forget(GameObject* object) {
        objects.erase(std::remove(objects.begin(), objects.end(), object->getId()), objects.end());
    }

   private:
    Runtime& gameManager;
    std::vector<int> objects;
};

class WorkingDirectoryScope {
   public:
    explicit WorkingDirectoryScope(std::filesystem::path originalWorkingDirectory)
        : originalWorkingDirectory(std::move(originalWorkingDirectory)) {}

    ~WorkingDirectoryScope() {
        std::filesystem::current_path(originalWorkingDirectory);
    }

   private:
    std::filesystem::path originalWorkingDirectory;
};

GameObject* createStaticBox(Runtime& gameManager, const std::string& name, float x, float y,
                            float width, float height) {
    return gameManager.createGameObject()
        ->setName(name)
        ->addComponent<Rigidbody>(STATIC, false)
        ->addComponent<BoxCollider>(width, height)
        ->setPosition(Eigen::Vector2f(x, y));
}

GameObject* createDynamicCircle(Runtime& gameManager, const std::string& name, float x, float y,
                                float radius) {
    GameObject* object = gameManager.createGameObject()
                             ->setName(name)
                             ->addComponent<Rigidbody>()
                             ->addComponent<CircleCollider>(radius)
                             ->setPosition(Eigen::Vector2f(x, y));

    object->getComponent<Rigidbody>()->setMass(10.0f)->setFriction(0.8f)->setRestitution(0.0f);

    return object;
}

GameObject* createDynamicBox(Runtime& gameManager, const std::string& name, float x, float y,
                             float width, float height) {
    GameObject* object = gameManager.createGameObject()
                             ->setName(name)
                             ->addComponent<Rigidbody>()
                             ->addComponent<BoxCollider>(width, height)
                             ->setPosition(Eigen::Vector2f(x, y));

    object->getComponent<Rigidbody>()->setMass(8.0f)->setFriction(0.9f)->setRestitution(0.0f);

    return object;
}

std::vector<GameObject*> createDynamicBoxColumn(Runtime& gameManager, SceneScope& sceneScope,
                                                const std::string& namePrefix, float x,
                                                float bottomY, size_t boxCount, float width = 40.0f,
                                                float height = 40.0f,
                                                float verticalSpacing = 60.0f) {
    std::vector<GameObject*> boxes;
    boxes.reserve(boxCount);

    for (size_t index = 0; index < boxCount; ++index) {
        GameObject* box =
            createDynamicBox(gameManager, namePrefix + " " + std::to_string(index), x,
                             bottomY - static_cast<float>(index) * verticalSpacing, width, height);
        sceneScope.add(box);
        boxes.push_back(box);
    }

    return boxes;
}

std::vector<Eigen::Vector2f> capturePositions(const std::vector<GameObject*>& objects) {
    std::vector<Eigen::Vector2f> positions;
    positions.reserve(objects.size());

    for (GameObject* object : objects) {
        positions.push_back(object->getPosition());
    }

    return positions;
}

void requireAllSleeping(const std::vector<GameObject*>& objects, const std::string& message) {
    for (GameObject* object : objects) {
        Rigidbody* rigidbody = object->getComponent<Rigidbody>();
        require(rigidbody != nullptr, message + " (missing rigidbody).");
        require(rigidbody->getIsSleeping(),
                message + " object=" + object->getName() +
                    " supports=" + std::to_string(rigidbody->getSupportContactCount()) +
                    " velocity=" + std::to_string(rigidbody->getVelocity().norm()) +
                    " angular=" + std::to_string(rigidbody->getAngularVelocity()) +
                    " timer=" + std::to_string(rigidbody->getSleepTimer()));
    }
}

void requirePositionsStable(const std::vector<GameObject*>& objects,
                            const std::vector<Eigen::Vector2f>& positionsBefore, float tolerance,
                            const std::string& message) {
    require(objects.size() == positionsBefore.size(), message + " (position snapshot mismatch).");

    const float toleranceSquared = tolerance * tolerance;
    for (size_t index = 0; index < objects.size(); ++index) {
        require((objects[index]->getPosition() - positionsBefore[index]).squaredNorm() <=
                    toleranceSquared,
                message);
    }
}

GameObject* createKinematicBox(Runtime& gameManager, const std::string& name, float x, float y,
                               float width, float height, bool gravity) {
    return gameManager.createGameObject()
        ->setName(name)
        ->addComponent<Rigidbody>(KINEMATIC, gravity)
        ->addComponent<BoxCollider>(width, height)
        ->setPosition(Eigen::Vector2f(x, y));
}

class CollisionEventCounterBehavior : public Behavior {
   public:
    CollisionEventCounterBehavior() : enterCount(0), exitCount(0) {}

    std::string getTypeName() const override {
        return "CollisionEventCounterBehavior";
    }

    void serialize(nlohmann::json& j) const override {
        j = nlohmann::json{{"type", getTypeName()}};
    }

    void deserialize(const nlohmann::json&) override {}

    void resolveReferences(platformator::ReferenceResolver&) override {}

    void onCollisionEnter(const Collision*, Collider*, double) override {
        enterCount++;
    }

    void onCollisionExit(Collider*, double) override {
        exitCount++;
    }

    size_t enterCount;
    size_t exitCount;
};

std::filesystem::path makeRuntimeAssetPath(const std::string& fileName) {
    return (PathManager::getInstance().getRoot() / "test_runtime" / fileName).lexically_normal();
}

std::string canonicalAssetPathForTest(const std::filesystem::path& assetPath) {
    return (std::filesystem::path("assets") /
            assetPath.lexically_relative(PathManager::getInstance().getRoot()))
        .generic_string();
}

std::filesystem::path createTemporaryBmpAsset(const std::string& fileName, Uint8 red, Uint8 green,
                                              Uint8 blue) {
    std::filesystem::path filePath = makeRuntimeAssetPath(fileName);

    std::error_code directoryError;
    std::filesystem::create_directories(filePath.parent_path(), directoryError);

    std::error_code errorCode;
    std::filesystem::remove(filePath, errorCode);

    SDL_Surface* surface = SDL_CreateSurface(4, 4, SDL_PIXELFORMAT_RGBA32);
    require(surface != nullptr, "Animator regression failed to create a temporary SDL surface.");

    Uint32 color = SDL_MapSurfaceRGBA(surface, red, green, blue, 255);
    bool filled = SDL_FillSurfaceRect(surface, nullptr, color);
    bool saved = SDL_SaveBMP(surface, filePath.string().c_str());
    SDL_DestroySurface(surface);

    require(filled, "Animator regression failed to fill the temporary surface.");
    require(saved, "Animator regression failed to save the temporary BMP asset.");
    return filePath;
}

std::filesystem::path createTemporaryStripBmpAsset(const std::string& fileName) {
    std::filesystem::path filePath = makeRuntimeAssetPath(fileName);

    std::error_code directoryError;
    std::filesystem::create_directories(filePath.parent_path(), directoryError);

    std::error_code errorCode;
    std::filesystem::remove(filePath, errorCode);

    SDL_Surface* surface = SDL_CreateSurface(8, 4, SDL_PIXELFORMAT_RGBA32);
    require(surface != nullptr,
            "Advanced animator regression failed to create a temporary strip surface.");

    const Uint32 red = SDL_MapSurfaceRGBA(surface, 255, 0, 0, 255);
    const Uint32 green = SDL_MapSurfaceRGBA(surface, 0, 255, 0, 255);
    const SDL_Rect leftHalf{0, 0, 4, 4};
    const SDL_Rect rightHalf{4, 0, 4, 4};

    const bool filledLeft = SDL_FillSurfaceRect(surface, &leftHalf, red);
    const bool filledRight = SDL_FillSurfaceRect(surface, &rightHalf, green);
    const bool saved = SDL_SaveBMP(surface, filePath.string().c_str());
    SDL_DestroySurface(surface);

    require(filledLeft && filledRight,
            "Advanced animator regression failed to fill the temporary strip surface.");
    require(saved, "Advanced animator regression failed to save the temporary strip BMP asset.");
    return filePath;
}

void addColliderToLocalAabb(Grid& grid, AABB& aabb, Collider* collider) {
    require(collider != nullptr, "Local AABB regression received a null collider.");
    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
    aabb.add(collider);
    grid.mergePairWitnessDeltas();
}

void syncColliderInLocalAabb(Grid& grid, AABB& aabb, Collider* collider) {
    require(collider != nullptr, "Local AABB regression received a null collider for repair.");
    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
    aabb.repair(collider);
    grid.mergePairWitnessDeltas();
}

void removeColliderFromLocalAabb(Grid& grid, AABB& aabb, Collider* collider) {
    require(collider != nullptr, "Local AABB regression received a null collider for removal.");
    aabb.remove(collider);
    grid.mergePairWitnessDeltas();
}

void testCircleCollisionStability() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor =
        createStaticBox(gameManager, "Regression Floor", 200.0f, 300.0f, 400.0f, 40.0f);
    GameObject* ball = createDynamicCircle(gameManager, "Regression Ball", 200.0f, 140.0f, 20.0f);
    sceneScope.add(floor);
    sceneScope.add(ball);

    simulateFrames(gameManager, 720);

    const float expectedRestY = 300.0f - 20.0f - 20.0f;
    const float actualRestY = ball->getPosition().y();

    require(std::isfinite(actualRestY),
            "Circle stability regression produced a non-finite position.");
    require(std::abs(actualRestY - expectedRestY) <= 6.0f,
            "Circle stability regression drifted too far from the expected resting height.");
}

void testWarmStartFeatureReuse() {
    ClipPointsWithData contacts;

    const ContactFeature featureA = makeContactFeature(EDGE1, NO_EDGE, EDGE2, EDGE3);
    const ContactFeature featureB = makeContactFeature(NO_EDGE, EDGE4, EDGE4, EDGE1);
    const ContactFeature featureC = makeContactFeature(EDGE2, NO_EDGE, EDGE3, EDGE4);

    auto applyManifold = [&](std::initializer_list<ClipVertex> next) {
        const auto warm = contacts.snapshotWarmStart();
        uint32_t count = 0;
        for (const ClipVertex& vertex : next) {
            ClipPointWithData& dst = contacts.points[count++];
            dst.point = vertex;
            dst.separation = 0.0f;
            warm.restore(dst, vertex.feature.key);
        }
        contacts.count = count;
    };

    applyManifold({ClipVertex(Eigen::Vector2f(10.0f, 20.0f), featureA),
                   ClipVertex(Eigen::Vector2f(30.0f, 40.0f), featureB)});
    contacts.points[0].accumulatedNormalImpulse = 1.25f;
    contacts.points[0].accumulatedTangentImpulse = -0.5f;
    contacts.points[1].accumulatedNormalImpulse = 2.5f;
    contacts.points[1].accumulatedTangentImpulse = 0.75f;

    applyManifold({ClipVertex(Eigen::Vector2f(31.0f, 41.0f), featureB),
                   ClipVertex(Eigen::Vector2f(11.0f, 21.0f), featureA)});

    require(contacts.count == 2,
            "Warm-start feature regression expected both contacts to survive remapping.");
    require(contacts.points[0].point.feature.key == featureB.key &&
                std::abs(contacts.points[0].accumulatedNormalImpulse - 2.5f) <= 1e-6f &&
                std::abs(contacts.points[0].accumulatedTangentImpulse - 0.75f) <= 1e-6f,
            "Warm-start feature regression failed to remap the first contact by feature id.");
    require(contacts.points[1].point.feature.key == featureA.key &&
                std::abs(contacts.points[1].accumulatedNormalImpulse - 1.25f) <= 1e-6f &&
                std::abs(contacts.points[1].accumulatedTangentImpulse + 0.5f) <= 1e-6f,
            "Warm-start feature regression failed to remap the second contact by feature id.");

    applyManifold({ClipVertex(Eigen::Vector2f(32.0f, 42.0f), featureB),
                   ClipVertex(Eigen::Vector2f(50.0f, 60.0f), featureC)});

    require(contacts.points[0].point.feature.key == featureB.key &&
                std::abs(contacts.points[0].accumulatedNormalImpulse - 2.5f) <= 1e-6f,
            "Warm-start feature regression failed to preserve the cached impulse for a stable "
            "feature.");
    require(
        contacts.points[1].point.feature.key == featureC.key &&
            std::abs(contacts.points[1].accumulatedNormalImpulse) <= 1e-6f &&
            std::abs(contacts.points[1].accumulatedTangentImpulse) <= 1e-6f,
        "Warm-start feature regression expected a new feature to start without cached impulses.");
}

void testClipSegmentFeaturePropagation() {
    constexpr auto packed = makeContactFeature(EDGE1, EDGE2, EDGE3, EDGE4);
    static_assert(packed.key == 0x04030201u);
    static_assert(ContactFeature(packed.key).inEdge1() == EDGE1 &&
                  ContactFeature(packed.key).outEdge1() == EDGE2 &&
                  ContactFeature(packed.key).inEdge2() == EDGE3 &&
                  ContactFeature(packed.key).outEdge2() == EDGE4);

    ClipVertex input[2] = {ClipVertex(Eigen::Vector2f(-2.0f, 0.0f),
                                      makeContactFeature(NO_EDGE, NO_EDGE, EDGE2, EDGE1)),
                           ClipVertex(Eigen::Vector2f(2.0f, 0.0f),
                                      makeContactFeature(NO_EDGE, NO_EDGE, EDGE1, EDGE4))};
    ClipVertex output[2];

    int outputCount = physics_geometry::clipSegmentToLine(output, input,
                                                          Eigen::Vector2f(1.0f, 0.0f), 0.0f, EDGE3);

    require(outputCount == 2,
            "Clip feature regression expected one retained endpoint and one clipped intersection.");
    require((output[0].point - input[1].point).squaredNorm() <= 1e-6f &&
                output[0].feature.key == input[1].feature.key,
            "Clip feature regression failed to preserve the feature of the retained endpoint.");
    require(
        std::abs(output[1].point.x()) <= 1e-6f && std::abs(output[1].point.y()) <= 1e-6f,
        "Clip feature regression expected the clipped intersection to land on the clipping plane.");
    require(
        output[1].feature.inEdge1() == EDGE3 && output[1].feature.outEdge1() == NO_EDGE &&
            output[1].feature.inEdge2() == input[0].feature.inEdge2() &&
            output[1].feature.outEdge2() == input[0].feature.outEdge2(),
        "Clip feature regression failed to stamp the clipping edge onto the intersection feature.");
}

void testSleepingOnSupport() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor = createStaticBox(gameManager, "Sleep Floor", 320.0f, 340.0f, 420.0f, 40.0f);
    GameObject* box = createDynamicBox(gameManager, "Sleep Box", 320.0f, 180.0f, 40.0f, 40.0f);
    sceneScope.add(floor);
    sceneScope.add(box);

    simulateFrames(gameManager, 720);

    Rigidbody* rigidbody = box->getComponent<Rigidbody>();
    require(rigidbody != nullptr, "Sleeping regression lost the box rigidbody.");
    require(rigidbody->hasSupportContact(), "Sleeping regression ended without a support contact.");
    require(rigidbody->getIsSleeping(), "Supported dynamic body failed to enter sleep state.");
}

void testLastSupportRemovalWakesBody() {
    Runtime& gameManager = Runtime::current();
    SceneScope sceneScope(gameManager);
    auto* floor = createStaticBox(gameManager, "Removed Support", 320, 340, 420, 40);
    auto* box = createDynamicBox(gameManager, "Woken Box", 320, 180, 40, 40);
    sceneScope.add(floor);
    sceneScope.add(box);
    simulateFrames(gameManager, 720);
    auto* body = box->getComponent<Rigidbody>();
    require(body->getIsSleeping() && body->hasSupportContact(),
            "Last-support fixture must first settle and sleep");
    const float initialY = box->getY();
    floor->destroy();
    require(body->getSupportContactCount() == 0 && !body->getIsSleeping(),
            "Removing the last actual contact must wake the body");
    simulateFrames(gameManager, 60);
    require(box->getY() > initialY + 1,
            "Body must fall after support removal without an external impulse");
}

void testSleepingOnSteepSlope() {
    Runtime& runtime = Runtime::current();
    SceneScope sceneScope(runtime);
    constexpr float angle = 0.7f;
    constexpr float separation = 19.98f;
    auto* slope = createStaticBox(runtime, "Steep Slope", 0, 0, 200, 20)->setRotation(angle);
    auto* box = createDynamicBox(runtime, "Slope Box", separation * std::sin(angle),
                                 -separation * std::cos(angle), 20, 20)
                    ->setRotation(angle);
    sceneScope.add(slope);
    sceneScope.add(box);
    slope->getComponent<Rigidbody>()->setFriction(2.0f);
    auto* body = box->getComponent<Rigidbody>()->setFriction(2.0f);

    const auto framesToSleep = static_cast<int>(std::ceil(SLEEP_DELAY / kTimeStep));
    simulateFrames(runtime, framesToSleep - 1);
    require(body->getGravity() && !body->hasSupportContact() && !body->getIsSleeping(),
            "A gravity-enabled body on a steep slope must stay awake through the quiet delay");
    simulateFrames(runtime, framesToSleep);
    const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    require(physics->getActiveContactCount() == 1 && !body->hasSupportContact() &&
                body->getIsSleeping(),
            "Friction can hold a body still long enough to sleep without a grounded contact");

    const auto restingPosition = box->getPosition();
    simulateFrames(runtime, framesToSleep);
    require(box->getPosition() == restingPosition && body->getIsSleeping(),
            "An undisturbed body stays asleep on the steep slope");

    slope->getComponent<BoxCollider>()->setIsTrigger(true);
    runtime.simulateFrame(kTimeStep);
    require(!body->getIsSleeping() && !body->hasSupportContact(),
            "Disabling the steep contact wakes the body even without a grounded contact");
}

void testSleepingStackStaysAsleep() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor =
        createStaticBox(gameManager, "Sleep Stack Floor", 320.0f, 340.0f, 420.0f, 40.0f);
    GameObject* bottomBox =
        createDynamicBox(gameManager, "Sleep Stack Bottom", 320.0f, 180.0f, 40.0f, 40.0f);
    GameObject* middleBox =
        createDynamicBox(gameManager, "Sleep Stack Middle", 320.0f, 120.0f, 40.0f, 40.0f);
    GameObject* topBox =
        createDynamicBox(gameManager, "Sleep Stack Top", 320.0f, 60.0f, 40.0f, 40.0f);
    sceneScope.add(floor);
    sceneScope.add(bottomBox);
    sceneScope.add(middleBox);
    sceneScope.add(topBox);

    simulateFrames(gameManager, 720);

    Rigidbody* bottomBody = bottomBox->getComponent<Rigidbody>();
    Rigidbody* middleBody = middleBox->getComponent<Rigidbody>();
    Rigidbody* topBody = topBox->getComponent<Rigidbody>();
    require(bottomBody != nullptr && middleBody != nullptr && topBody != nullptr,
            "Sleeping stack regression lost one of the rigidbodies.");

    require(bottomBody->getIsSleeping() && middleBody->getIsSleeping() && topBody->getIsSleeping(),
            "Sleeping stack regression expected the settled stack to fall asleep.");

    const float bottomYBefore = bottomBox->getPosition().y();
    const float middleYBefore = middleBox->getPosition().y();
    const float topYBefore = topBox->getPosition().y();

    simulateFrames(gameManager, 240);

    require(bottomBody->getIsSleeping() && middleBody->getIsSleeping() && topBody->getIsSleeping(),
            "Sleeping stack regression expected the settled stack to remain asleep.");
    require(
        std::abs(bottomBox->getPosition().y() - bottomYBefore) <= 1.0f &&
            std::abs(middleBox->getPosition().y() - middleYBefore) <= 1.0f &&
            std::abs(topBox->getPosition().y() - topYBefore) <= 1.0f,
        "Sleeping stack regression expected the resting stack to remain stable after sleeping.");
}

void testSleepingTallStackStaysAsleep() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor =
        createStaticBox(gameManager, "Tall Sleep Stack Floor", 320.0f, 340.0f, 420.0f, 40.0f);
    sceneScope.add(floor);

    std::vector<GameObject*> boxes =
        createDynamicBoxColumn(gameManager, sceneScope, "Tall Sleep Stack Box", 320.0f, 180.0f, 6);

    simulateFrames(gameManager, 960);

    requireAllSleeping(
        boxes,
        "Tall sleeping stack regression expected every box in the settled stack to be asleep.");

    const std::vector<Eigen::Vector2f> positionsBefore = capturePositions(boxes);

    simulateFrames(gameManager, 480);

    requireAllSleeping(boxes,
                       "Tall sleeping stack regression expected the settled stack to stay asleep "
                       "over a long idle period.");
    requirePositionsStable(boxes, positionsBefore, 1.0f,
                           "Tall sleeping stack regression expected the resting stack to stay "
                           "positionally stable over "
                           "a long idle period.");
}

void testSleepingWidePileStaysAsleep() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor =
        createStaticBox(gameManager, "Wide Sleep Pile Floor", 320.0f, 340.0f, 520.0f, 40.0f);
    sceneScope.add(floor);

    std::vector<GameObject*> leftColumn =
        createDynamicBoxColumn(gameManager, sceneScope, "Wide Sleep Pile Left", 300.0f, 180.0f, 3);
    std::vector<GameObject*> rightColumn =
        createDynamicBoxColumn(gameManager, sceneScope, "Wide Sleep Pile Right", 340.0f, 180.0f, 3);

    std::vector<GameObject*> boxes;
    boxes.reserve(leftColumn.size() + rightColumn.size());
    boxes.insert(boxes.end(), leftColumn.begin(), leftColumn.end());
    boxes.insert(boxes.end(), rightColumn.begin(), rightColumn.end());

    simulateFrames(gameManager, 960);

    requireAllSleeping(boxes,
                       "Wide sleeping pile regression expected the settled pile to fall asleep.");

    const std::vector<Eigen::Vector2f> positionsBefore = capturePositions(boxes);

    simulateFrames(gameManager, 360);

    requireAllSleeping(boxes,
                       "Wide sleeping pile regression expected the settled pile to remain asleep.");
    requirePositionsStable(
        boxes, positionsBefore, 1.0f,
        "Wide sleeping pile regression expected the resting pile to remain stable after sleeping.");
}

void testBroadPhasePairTracking() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* boxA = createStaticBox(gameManager, "Pair A", 120.0f, 120.0f, 40.0f, 40.0f);
    GameObject* boxB = createStaticBox(gameManager, "Pair B", 320.0f, 120.0f, 40.0f, 40.0f);
    sceneScope.add(boxA);
    sceneScope.add(boxB);

    boxA->addComponent<ScriptComponent>();
    ScriptComponent* scriptComponent = boxA->getComponent<ScriptComponent>();
    require(scriptComponent != nullptr,
            "Broad-phase regression failed to create a script component for the first collider.");

    auto* collisionCounter = new CollisionEventCounterBehavior();
    scriptComponent->addBehavior(collisionCounter);

    gameManager.simulateFrame(kTimeStep);
    require(collisionCounter->enterCount == 0 && collisionCounter->exitCount == 0,
            "Broad-phase regression unexpectedly reported a collision before overlap.");

    boxB->setPosition(Eigen::Vector2f(135.0f, 120.0f));
    gameManager.simulateFrame(kTimeStep);
    require(collisionCounter->enterCount == 1,
            "Broad-phase regression expected a collision enter callback after overlap.");
    require(
        collisionCounter->exitCount == 0,
        "Broad-phase regression unexpectedly reported a collision exit while overlap persisted.");

    boxB->setPosition(Eigen::Vector2f(360.0f, 120.0f));
    gameManager.simulateFrame(kTimeStep);
    require(collisionCounter->exitCount == 1,
            "Broad-phase regression expected a collision exit callback after separation.");
}

void testGridRejectsOutOfRangeColliderPositions() {
    Runtime& runtime = Runtime::current();
    SceneScope sceneScope(runtime);
    const Eigen::Vector2f validPosition{-50'000.0f, 50'000.0f};
    auto* anchor = createStaticBox(runtime, "Grid range anchor", validPosition.x(),
                                   validPosition.y(), 20.0f, 20.0f);
    auto* moving = createStaticBox(runtime, "Grid range mover", 0.0f, 0.0f, 20.0f, 20.0f);
    sceneScope.add(anchor);
    sceneScope.add(moving);

    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    const std::array<Eigen::Vector2f, 4> invalidPositions{
        Eigen::Vector2f{1e12f, 0.0f}, Eigen::Vector2f{-1e12f, 0.0f}, Eigen::Vector2f{0.0f, 1e12f},
        Eigen::Vector2f{0.0f, -1e12f}};
    for (const auto& position : invalidPositions) {
        bool rejected = false;
        try {
            runtime.simulateFrameWithCustomCallback(kTimeStep,
                                                    [&](double) { moving->setPosition(position); });
        } catch (const std::out_of_range&) {
            rejected = true;
        }

        runtime.simulateFrameWithCustomCallback(
            kTimeStep, [&](double) { moving->setPosition(validPosition); });
        require(rejected, "Finite positions outside the supported collision grid must be rejected");
        require(grid.containsCellPair(anchor->getComponent<BoxCollider>(),
                                      moving->getComponent<BoxCollider>()),
                "The grid must track overlaps after a collider returns to a valid position");
    }
}

void testLocalSortArrayFullChunkPolarity() {
    BoxCollider collider;
    LocalSortArray left;
    std::deque<AABB::ColliderBinding> bindings;
    for (size_t index = 0; index < MAX_CHUNK_SIZE; ++index) {
        bindings.emplace_back(&collider);
    }
    for (size_t index = bindings.size(); index > 0; --index) {
        const size_t endpoint = index - 1;
        left.add({&bindings[endpoint].xBinding.minProxy, static_cast<float>(endpoint / 2),
                  (endpoint % 2) != 0});
    }

    const auto check = [&](LocalSortArray& chunk, size_t start, size_t end) {
        require(chunk.getSize() == end - start, "Unexpected endpoint chunk size");
        for (size_t index = start; index < end; ++index) {
            auto& endpoint = bindings[index].xBinding.minProxy;
            const size_t slot = index - start;
            const auto& stored = chunk.getEndpoint(slot);
            require(stored.proxy == &endpoint && stored.position == static_cast<float>(index / 2) &&
                        stored.maximum == (index % 2 != 0) && endpoint.getChunkIndex() == slot &&
                        endpoint.getChunk() == &chunk && endpoint.getCollider() == &collider,
                    "Endpoint key, polarity and chunk membership must stay in sync");
        }
    };
    check(left, 0, MAX_CHUNK_SIZE);
    require(left.remove(0) == &bindings[0].xBinding.minProxy,
            "Removing the first slot must return its endpoint");
    check(left, 1, MAX_CHUNK_SIZE);
    left.add({&bindings[0].xBinding.minProxy, 0.0f, false});
    check(left, 0, MAX_CHUNK_SIZE);

    LocalSortArray right;
    right.initFromSplit(&left, AxisRole::Secondary);
    check(left, 0, MAX_CHUNK_SIZE / 2);
    check(right, MAX_CHUNK_SIZE / 2, MAX_CHUNK_SIZE);
    constexpr size_t removals = MAX_CHUNK_SIZE - CHUNK_MERGE_THRESHOLD;
    for (size_t i = 0; i < removals; ++i) {
        left.remove(0);
    }
    require(left.tryMergeWith(right, AxisRole::Secondary), "Underfull endpoint chunks must merge");
    check(left, removals, MAX_CHUNK_SIZE);
}

void testLocalSortArraySplitMergeCheckpoints() {
    static_assert(MAX_CHUNK_SIZE % 2 == 0, "Expected even MAX_CHUNK_SIZE");
    // Build MAX_CHUNK_SIZE / 2 distinct colliders (MAX_CHUNK_SIZE endpoints) where several wide
    // intervals start before the split boundary and end after it.
    constexpr size_t colliderCount = MAX_CHUNK_SIZE / 2;
    std::vector<BoxCollider> colliders(colliderCount);
    std::deque<AABB::ColliderBinding> bindings;
    for (size_t i = 0; i < colliderCount; ++i) {
        bindings.emplace_back(&colliders[i]);
    }

    LocalSortArray left;
    std::vector<Collider*> spanning;
    const size_t half = MAX_CHUNK_SIZE / 2;
    // Place 4 wide intervals starting in [0, 3] and ending in [MAX_CHUNK_SIZE-4, MAX_CHUNK_SIZE-1].
    constexpr size_t kSpanning = 4;
    for (size_t i = 0; i < kSpanning; ++i) {
        left.add({&bindings[i].xBinding.minProxy, static_cast<float>(i), false});
        spanning.push_back(&colliders[i]);
    }
    // Fill left half completely with short intervals inside [kSpanning, half).
    size_t nextId = kSpanning;
    float pos = static_cast<float>(kSpanning);
    while (left.getSize() < half) {
        left.add({&bindings[nextId].xBinding.minProxy, pos, false});
        left.add({&bindings[nextId].xBinding.maxProxy, pos + 0.5f, true});
        ++nextId;
        pos += 1.0f;
    }
    // Fill right half with short intervals followed by the closing max endpoints of spanning intervals.
    while (nextId < colliderCount) {
        left.add({&bindings[nextId].xBinding.minProxy, pos, false});
        left.add({&bindings[nextId].xBinding.maxProxy, pos + 0.5f, true});
        ++nextId;
        pos += 1.0f;
    }
    for (size_t i = 0; i < kSpanning; ++i) {
        left.add({&bindings[i].xBinding.maxProxy, pos + static_cast<float>(i), true});
    }
    require(left.getSize() == MAX_CHUNK_SIZE, "Expected full chunk before split");

    // Verify split checkpoint: left.getCheckpoints() holds every spanning collider crossing
    // the split boundary once, while right.getCheckpoints() keeps the original end boundary.
    LocalSortArray right;
    right.initFromSplit(&left, AxisRole::Primary);
    require(left.getSize() == half && right.getSize() == half, "Unexpected split sizes");
    auto checkLeftCrossing = [&](const std::string& label) {
        const auto& crossing = left.getCheckpoints();
        require(crossing.size() == spanning.size(),
                label + " crossing count mismatch: got=" + std::to_string(crossing.size()) +
                    " expected=" + std::to_string(spanning.size()));
        for (Collider* c : spanning) {
            require(crossing.contains(c),
                    label + " missing spanning collider in left checkpoint");
        }
        require(right.getCheckpoints().empty(),
                label + " right chunk must keep empty end checkpoint");
        // Verify min/max proxies for spanning colliders live in left/right respectively.
        for (size_t i = 0; i < kSpanning; ++i) {
            require(bindings[i].xBinding.minProxy.getChunk() == &left &&
                        bindings[i].xBinding.maxProxy.getChunk() == &right,
                    label + " spanning proxy chunk ownership mismatch");
        }
    };
    checkLeftCrossing("post-split");

    // Remove left-side non-spanning entries down to merge threshold, then merge right back into left.
    // Note: keep total <= CHUNK_MERGE_THRESHOLD so tryMergeWith succeeds.
    while (left.getSize() + right.getSize() > CHUNK_MERGE_THRESHOLD && left.getSize() > kSpanning) {
        left.remove(kSpanning);
    }
    require(left.tryMergeWith(right, AxisRole::Primary), "Underfull chunks with spanning intervals must merge");
    for (size_t i = 0; i < kSpanning; ++i) {
        require(bindings[i].xBinding.minProxy.getChunk() == &left &&
                    bindings[i].xBinding.maxProxy.getChunk() == &left,
                "post-merge spanning endpoints must both belong to merged left chunk");
    }
    require(left.getCheckpoints().empty(),
            "merged left chunk must not gain bogus checkpoint entries");
}

void testSegmentedIntervalListEndpointTieOrdering() {
    Runtime& runtime = Runtime::current();
    SceneScope sceneScope(runtime);
    std::vector<Collider*> colliders;
    for (int index = 0; index < 32; ++index) {
        auto* object =
            createStaticBox(runtime, "Tied X endpoint", 100.0f, 100.0f * index, 20.0f, 20.0f);
        sceneScope.add(object);
        auto* collider = object->getComponent<Collider>();
        platformator_detail::RuntimeAccess::gameManager().flushIfIdle();
        colliders.push_back(collider);
    }
    std::sort(colliders.begin(), colliders.end(), [](const Collider* a, const Collider* b) {
        return a->getHandle().slot < b->getHandle().slot;
    });
    const std::vector<Collider*> reversed(colliders.rbegin(), colliders.rend());

    for (bool bulk : {false, true}) {
        Grid grid;
        AABB aabb(&grid);
        if (bulk) {
            aabb.addBatch(reversed);
        } else {
            for (Collider* collider : colliders) {
                aabb.add(collider);
            }
        }
        const auto& intervals = aabb.getIntervalListX();
        require(intervals.getChunkCount() > 1, "Tied endpoints must span multiple chunks.");

        const auto checkOrder = [&] {
            std::vector<Collider*> visited;
            intervals.forEachOverlappingInterval(90.0f, 110.0f,
                                                 [&](Collider* c) { visited.push_back(c); });
            require(visited == colliders, "Coincident minima must be ordered by handle slot.");
        };
        const auto moveOutAndBack = [&](Collider* collider, float outsideX) {
            auto* object = collider->getGameObject();
            auto position = object->getPosition();
            for (float x : {outsideX, 100.0f}) {
                position.x() = x;
                object->setPosition(position);
                syncColliderInLocalAabb(grid, aabb, collider);
            }
            checkOrder();
        };
        checkOrder();
        moveOutAndBack(colliders.back(), 25.0f);
        moveOutAndBack(colliders.front(), 175.0f);
        for (Collider* collider : colliders) {
            aabb.remove(collider);
        }
        grid.mergePairWitnessDeltas();
    }
}

void testSegmentedIntervalListAgainstBruteForce() {
    Runtime& runtime = Runtime::current();
    SceneScope scene(runtime);
    Grid grid;
    AABB aabb(&grid);
    struct IntervalBox : BoxCollider {
        explicit IntervalBox(GameObject* object) : BoxCollider(object, 4, 6) {}
        void setIntervalBounds() {
            const auto center = getGameObject()->getPosition();
            const float halfW = getWidth() * 0.5f;
            const float halfH = getHeight() * 0.5f;
            fatMinX = center.x() - halfW;
            fatMaxX = center.x() + halfW;
            fatMinY = center.y() - halfH;
            fatMaxY = center.y() + halfH;
            setTightBounds(fatMinX, fatMaxX, fatMinY, fatMaxY);
        }
    };
    std::mt19937 random(3907);
    std::vector<Collider*> pool;
    const auto edit = [&](Collider* collider) {
        // Quantized positions produce ties. Wide intervals span several checkpoints.
        auto* object = collider->getGameObject();
        object->setPosition({float(random() % 80) * 4, float(random() % 8) * 4});
        object->setScale({float(random() % 10 == 0 ? 80 : 1 + random() % 6), 1});
        static_cast<IntervalBox*>(collider)->setIntervalBounds();
    };
    for (int i = 0; i < 96; ++i) {
        // Only the local grid should own these colliders' pair lists.
        auto* object = runtime.createGameObject()->setActive(false);
        scene.add(object);
        auto* collider = new IntervalBox(object);
        object->addComponent(collider);
        edit(collider);
        pool.push_back(collider);
    }
    aabb.addBatch(pool);
    auto live = pool;
    std::vector<const LocalSortArray*> chunks;
    std::unordered_set<Collider*> open, hits;
    for (int step = 0; step < 4000; ++step) {
        auto* target = pool[random() % pool.size()];
        auto found = std::find(live.begin(), live.end(), target);
        if (found == live.end()) {
            edit(target);
            aabb.add(target);
            live.push_back(target);
        } else if (random() % 5 == 0) {
            aabb.remove(target);
            live.erase(found);
        } else {
            edit(target);
            aabb.repair(target);
        }
        grid.mergePairWitnessDeltas();
        const auto check = [step](bool ok, const char* message) {
            if (!ok) {
                throw std::runtime_error(std::string(message) + " at edit " + std::to_string(step));
            }
        };
        chunks.clear();
        for (auto* collider : live) {
            const auto* binding = aabb.getBinding(collider);
            check(binding != nullptr, "Missing interval binding");
            chunks.push_back(binding->xBinding.minProxy.getChunk());
            chunks.push_back(binding->xBinding.maxProxy.getChunk());
        }
        size_t expectedPairs = 0;
        for (size_t i = 0; i < live.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                if (live[i]->overlapsFatBounds(*live[j])) {
                    check(grid.containsCandidatePair(live[i], live[j]), "Missing candidate");
                    ++expectedPairs;
                }
            }
        }
        check(grid.getCandidatePairCount() == expectedPairs, "Unexpected candidate count");

        // Reconstruct every checkpoint independently from the ordered endpoints.
        std::sort(chunks.begin(), chunks.end(), [](const auto* a, const auto* b) {
            return a->getLastEndpoint() < b->getLastEndpoint();
        });
        chunks.erase(std::unique(chunks.begin(), chunks.end()), chunks.end());
        check(chunks.size() == aabb.getIntervalListX().getChunkCount(), "Missing chunk");
        open.clear();
        const platformator_detail::ProjectionEndpoint* previous = nullptr;
        for (const auto* chunk : chunks) {
            for (size_t i = 0; i < chunk->getSize(); ++i) {
                const auto& endpoint = chunk->getEndpoint(i);
                check(!previous || *previous < endpoint, "Unsorted endpoints");
                previous = &endpoint;
                auto* collider = endpoint.proxy->getCollider();
                if (endpoint.maximum) {
                    check(open.erase(collider) == 1, "Maximum without minimum");
                } else {
                    check(open.insert(collider).second, "Duplicate minimum");
                }
            }
            check(chunk->getCheckpoints().size() == open.size(), "Checkpoint count mismatch");
            for (auto* collider : open) {
                check(chunk->getCheckpoints().contains(collider), "Missing checkpoint");
            }
        }
        check(open.empty(), "Unclosed interval");

        const float x = float(random() % 80) * 4;
        hits.clear();
        aabb.forEachOverlappingAABB(x, x + 5, -100, 100,
                                    [&](Collider* c, float, float, float, float) {
                                        check(hits.insert(c).second, "Duplicate query result");
                                    });
        for (auto* collider : live) {
            check((hits.erase(collider) == 1) == collider->overlapsTightBounds(x, x + 5, -100, 100),
                  "Query disagrees with brute force");
        }
        check(hits.empty(), "Query returned a removed collider");
    }
}

void testSegmentedIntervalListFastMotionCheckpoints() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    Grid grid;
    AABB aabb(&grid);

    constexpr size_t kAnchorCount = 64;
    constexpr float kSpacing = 100.0f;
    std::vector<Collider*> anchors;
    anchors.reserve(kAnchorCount);
    for (size_t i = 0; i < kAnchorCount; ++i) {
        const float x = 100.0f + static_cast<float>(i) * kSpacing;
        GameObject* obj = createStaticBox(gameManager, "Anchor", x, 120.0f, 20.0f, 20.0f);
        sceneScope.add(obj);
        Collider* c = obj->getComponent<Collider>();
        require(c != nullptr, "Fast-motion test lost anchor collider.");
        anchors.push_back(c);
        addColliderToLocalAabb(grid, aabb, c);
    }

    // Long-spanning collider kept in every intermediate chunk's checkpoints.
    GameObject* spannerObj =
        createStaticBox(gameManager, "Spanner", 3250.0f, 300.0f, 6200.0f, 20.0f);
    sceneScope.add(spannerObj);
    Collider* spanner = spannerObj->getComponent<Collider>();
    require(spanner != nullptr, "Fast-motion test lost spanner collider.");
    addColliderToLocalAabb(grid, aabb, spanner);

    GameObject* moverObj = createStaticBox(gameManager, "Mover", 100.0f, 120.0f, 20.0f, 20.0f);
    sceneScope.add(moverObj);
    auto* mover = moverObj->getComponent<BoxCollider>();
    require(mover != nullptr, "Fast-motion test lost mover collider.");
    addColliderToLocalAabb(grid, aabb, mover);

    require(aabb.getIntervalListX().getChunkCount() >= 4,
            "Fast-motion test requires at least 4 chunks in intervalListX.");

    const auto& moverProjection = aabb.getBinding(mover)->xBinding;
    const LocalSortArray* middleChunk = aabb.getBinding(anchors[24])->xBinding.minProxy.getChunk();
    const auto verifyMiddleCheckpoint = [&](bool expectMover) {
        const auto& checkpoints = middleChunk->getCheckpoints();
        require(checkpoints.contains(mover) == expectMover,
                "Middle checkpoint has incorrect membership for the mover.");
        require(checkpoints.contains(spanner), "Middle checkpoint lost the spanning collider.");
    };

    const auto verifyMoverPair = [&](size_t expectedIndex) {
        require(grid.getCandidatePairCount() == 1,
                "Fast-motion repair left stale or missing broadphase pair.");
        require(grid.containsCandidatePair(mover, anchors[expectedIndex]),
                "Fast-motion repair paired the mover with the wrong anchor.");
    };

    const auto queryContains = [&](float minX, float maxX, float minY, float maxY,
                                   Collider* target) {
        bool found = false;
        aabb.forEachOverlappingAABB(minX, maxX, minY, maxY,
                                    [&](Collider* c, float, float, float, float) {
                                        if (c == target) {
                                            found = true;
                                        }
                                    });
        return found;
    };

    verifyMoverPair(0);
    verifyMiddleCheckpoint(false);

    // 1. Fast jump right across multiple chunk boundaries in one repair.
    moverObj->setPosition(Eigen::Vector2f{100.0f + 60.0f * kSpacing, 120.0f});
    syncColliderInLocalAabb(grid, aabb, mover);
    verifyMoverPair(60);
    require(!queryContains(90.0f, 110.0f, 110.0f, 130.0f, mover),
            "Old chunk query must not return mover after fast jump right.");
    require(queryContains(6090.0f, 6110.0f, 110.0f, 130.0f, mover),
            "Destination chunk query must return mover after fast jump right.");
    require(queryContains(2500.0f, 2520.0f, 290.0f, 310.0f, spanner),
            "Intermediate chunk checkpoints must remain intact after fast jump right.");
    verifyMiddleCheckpoint(false);

    // 2. Fast jump left across multiple chunk boundaries in one repair.
    moverObj->setPosition(Eigen::Vector2f{100.0f + 2.0f * kSpacing, 120.0f});
    syncColliderInLocalAabb(grid, aabb, mover);
    verifyMoverPair(2);
    require(!queryContains(6090.0f, 6110.0f, 110.0f, 130.0f, mover),
            "Old chunk query must not return mover after fast jump left.");
    require(queryContains(290.0f, 310.0f, 110.0f, 130.0f, mover),
            "Destination chunk query must return mover after fast jump left.");
    require(queryContains(2500.0f, 2520.0f, 290.0f, 310.0f, spanner),
            "Intermediate chunk checkpoints must remain intact after fast jump left.");
    verifyMiddleCheckpoint(false);

    // 3. Expand and shrink in place so both endpoints cross chunk boundaries in opposite
    // directions.
    constexpr size_t middleAnchorIndex = 29;
    moverObj->setPosition(
        Eigen::Vector2f{100.0f + static_cast<float>(middleAnchorIndex) * kSpacing, 120.0f});
    syncColliderInLocalAabb(grid, aabb, mover);
    verifyMoverPair(middleAnchorIndex);
    const float narrowMin = mover->getFatMinX();
    const float narrowMax = mover->getFatMaxX();
    const LocalSortArray* narrowMinChunk = moverProjection.minProxy.getChunk();
    const LocalSortArray* narrowMaxChunk = moverProjection.maxProxy.getChunk();

    moverObj->setScale(Eigen::Vector2f{200.0f, 1.0f});
    syncColliderInLocalAabb(grid, aabb, mover);
    require(mover->getFatMinX() < narrowMin && mover->getFatMaxX() > narrowMax &&
                moverProjection.minProxy.getChunk() != narrowMinChunk &&
                moverProjection.maxProxy.getChunk() != narrowMaxChunk,
            "Expansion must move the left endpoint left and the right endpoint right across chunk "
            "boundaries.");
    verifyMiddleCheckpoint(true);
    require(queryContains(2500.0f, 2520.0f, 110.0f, 130.0f, mover),
            "Expanded mover must be found via intermediate chunk checkpoints.");

    moverObj->setScale(Eigen::Vector2f{1.0f, 1.0f});
    syncColliderInLocalAabb(grid, aabb, mover);
    require(mover->getFatMinX() == narrowMin && mover->getFatMaxX() == narrowMax &&
                moverProjection.minProxy.getChunk() == narrowMinChunk &&
                moverProjection.maxProxy.getChunk() == narrowMaxChunk,
            "Shrinking in place must restore the mover's narrow endpoints and chunks.");
    verifyMiddleCheckpoint(false);
    verifyMoverPair(middleAnchorIndex);

    removeColliderFromLocalAabb(grid, aabb, mover);
    removeColliderFromLocalAabb(grid, aabb, spanner);
    for (Collider* c : anchors) {
        removeColliderFromLocalAabb(grid, aabb, c);
    }
}

void testParallelBroadAndNarrowPhaseStress() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    constexpr int rowCount = 12;
    constexpr int columnCount = 12;
    constexpr int pairCount = rowCount * columnCount;
    constexpr float columnSpacing = 160.0f;
    constexpr float rowSpacing = 120.0f;
    constexpr float overlapOffsetX = 12.0f;
    constexpr float stayOffsetX = 6.0f;
    constexpr float separationOffsetX = 96.0f;

    std::vector<GameObject*> probes;
    probes.reserve(pairCount);

    std::vector<CollisionEventCounterBehavior*> counters;
    counters.reserve(pairCount);

    for (int row = 0; row < rowCount; ++row) {
        for (int column = 0; column < columnCount; ++column) {
            const float baseX = 120.0f + static_cast<float>(column) * columnSpacing;
            const float baseY = 120.0f + static_cast<float>(row) * rowSpacing;

            GameObject* anchor = createStaticBox(
                gameManager,
                "Parallel Anchor " + std::to_string(row) + "-" + std::to_string(column), baseX,
                baseY, 40.0f, 40.0f);
            GameObject* probe = createStaticBox(
                gameManager, "Parallel Probe " + std::to_string(row) + "-" + std::to_string(column),
                baseX + overlapOffsetX, baseY, 40.0f, 40.0f);

            sceneScope.add(anchor);
            sceneScope.add(probe);
            probes.push_back(probe);

            probe->addComponent<ScriptComponent>();
            ScriptComponent* scriptComponent = probe->getComponent<ScriptComponent>();
            require(scriptComponent != nullptr,
                    "Parallel broad/narrow regression failed to create a script component for a "
                    "probe collider.");

            auto* collisionCounter = new CollisionEventCounterBehavior();
            scriptComponent->addBehavior(collisionCounter);
            counters.push_back(collisionCounter);
        }
    }

    gameManager.simulateFrame(kTimeStep);

    for (const CollisionEventCounterBehavior* counter : counters) {
        require(counter->enterCount == 1 && counter->exitCount == 0,
                "Parallel broad/narrow regression expected exactly one enter event for each "
                "overlapping pair after the "
                "first frame.");
    }

    for (GameObject* probe : probes) {
        probe->setPosition(probe->getPosition() + Eigen::Vector2f(stayOffsetX, 0.0f));
    }

    gameManager.simulateFrame(kTimeStep);

    for (const CollisionEventCounterBehavior* counter : counters) {
        require(counter->enterCount == 1 && counter->exitCount == 0,
                "Parallel broad/narrow regression expected no repeated enter or exit for an "
                "unchanged contact after an "
                "in-overlap sync.");
    }

    for (GameObject* probe : probes) {
        probe->setPosition(probe->getPosition() + Eigen::Vector2f(separationOffsetX, 0.0f));
    }

    gameManager.simulateFrame(kTimeStep);

    for (const CollisionEventCounterBehavior* counter : counters) {
        require(counter->enterCount == 1 && counter->exitCount == 1,
                "Parallel broad/narrow regression expected exactly one exit event for each pair "
                "after separation.");
    }
}

void testSegmentedIntervalListFastMotionAcrossChunks() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    Grid localGrid;
    AABB localAabb(&localGrid);

    for (int index = 0; index < 17; ++index) {
        GameObject* filler =
            createStaticBox(gameManager, "Chunk Filler " + std::to_string(index),
                            10.0f + static_cast<float>(index) * 20.0f, 0.0f, 2.0f, 2.0f);
        sceneScope.add(filler);
        addColliderToLocalAabb(localGrid, localAabb, filler->getComponent<Collider>());
    }

    GameObject* bridge = createStaticBox(gameManager, "Fast Bridge", 110.0f, 100.0f, 80.0f, 20.0f);
    sceneScope.add(bridge);
    Collider* bridgeCollider = bridge->getComponent<Collider>();
    addColliderToLocalAabb(localGrid, localAabb, bridgeCollider);

    require(
        localGrid.getCandidatePairCount() == 0,
        "Fast-motion regression expected no broad-phase pairs before adding the probe collider.");

    bridge->setPosition(Eigen::Vector2f(170.0f, 100.0f));
    syncColliderInLocalAabb(localGrid, localAabb, bridgeCollider);

    GameObject* probe =
        createStaticBox(gameManager, "Checkpoint Probe", 145.0f, 100.0f, 2.0f, 20.0f);
    sceneScope.add(probe);
    Collider* probeCollider = probe->getComponent<Collider>();
    addColliderToLocalAabb(localGrid, localAabb, probeCollider);

    require(localGrid.getCandidatePairCount() == 1,
            "Fast-motion regression expected the probe to overlap the fast bridge through real "
            "chunk checkpoint handling.");

    bridge->setPosition(Eigen::Vector2f(250.0f, 100.0f));
    syncColliderInLocalAabb(localGrid, localAabb, bridgeCollider);

    require(localGrid.getCandidatePairCount() == 0,
            "Fast-motion regression expected the probe pair to be removed after the fast bridge "
            "moved away.");
}

void testSegmentedIntervalListMergesUnderfullChunks() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    Grid localGrid;
    AABB localAabb(&localGrid);
    const auto& xIntervalList = localAabb.getIntervalListX();

    require(
        xIntervalList.getChunkCount() == 1,
        "Chunk-merge regression expected a fresh segmented interval list to start with one chunk.");

    std::vector<Collider*> fillerColliders;
    fillerColliders.reserve(static_cast<size_t>(MAX_CHUNK_SIZE / 2) + 1);

    for (int index = 0; index < static_cast<int>(MAX_CHUNK_SIZE / 2) + 1; ++index) {
        GameObject* filler =
            createStaticBox(gameManager, "Merge Filler " + std::to_string(index),
                            10.0f + static_cast<float>(index) * 20.0f, 0.0f, 2.0f, 2.0f);
        sceneScope.add(filler);

        Collider* fillerCollider = filler->getComponent<Collider>();
        fillerColliders.push_back(fillerCollider);
        addColliderToLocalAabb(localGrid, localAabb, fillerCollider);
    }

    require(xIntervalList.getChunkCount() > 1,
            "Chunk-merge regression expected enough colliders to split the segmented interval list "
            "into multiple chunks.");
    require(localGrid.getCandidatePairCount() == 0,
            "Chunk-merge regression expected the split fillers to remain non-overlapping.");

    for (size_t index = 0; index < 3; ++index) {
        removeColliderFromLocalAabb(localGrid, localAabb, fillerColliders[index]);
    }

    require(xIntervalList.getChunkCount() == 1,
            "Chunk-merge regression expected removing enough colliders to merge "
            "neighboring underfull chunks back into one chunk.");
    require(localGrid.getCandidatePairCount() == 0,
            "Chunk-merge regression expected no broad-phase pairs before the post-merge overlap "
            "check.");

    GameObject* bridge =
        createStaticBox(gameManager, "Merged Bridge", 145.0f, 100.0f, 80.0f, 20.0f);
    sceneScope.add(bridge);
    Collider* bridgeCollider = bridge->getComponent<Collider>();
    addColliderToLocalAabb(localGrid, localAabb, bridgeCollider);

    GameObject* probe = createStaticBox(gameManager, "Merged Probe", 145.0f, 100.0f, 2.0f, 20.0f);
    sceneScope.add(probe);
    Collider* probeCollider = probe->getComponent<Collider>();
    addColliderToLocalAabb(localGrid, localAabb, probeCollider);

    require(xIntervalList.getChunkCount() == 1,
            "Chunk-merge regression expected the merged list to stay within one "
            "chunk during the post-merge overlap scenario.");
    require(localGrid.getCandidatePairCount() == 1,
            "Chunk-merge regression expected the post-merge bridge and probe to produce one "
            "broad-phase pair.");

    bridge->setPosition(Eigen::Vector2f(250.0f, 100.0f));
    syncColliderInLocalAabb(localGrid, localAabb, bridgeCollider);

    require(xIntervalList.getChunkCount() == 1,
            "Chunk-merge regression expected the list to remain merged after the post-merge bridge "
            "moved away.");
    require(localGrid.getCandidatePairCount() == 0,
            "Chunk-merge regression expected the post-merge bridge pair to be removed after "
            "separation.");
}

std::filesystem::path findWorkspaceRelativePath(const std::filesystem::path& relativePath) {
    std::filesystem::path searchDirectory = std::filesystem::current_path();

    while (true) {
        std::filesystem::path candidate = searchDirectory / relativePath;
        if (std::filesystem::exists(candidate)) {
            return candidate.lexically_normal();
        }

        std::filesystem::path parentDirectory = searchDirectory.parent_path();
        if (parentDirectory == searchDirectory) {
            break;
        }

        searchDirectory = parentDirectory;
    }

    throw std::runtime_error("Regression tests could not locate resource '" +
                             relativePath.generic_string() + "'.");
}

std::filesystem::path findRegressionAsset(const std::string& fileName) {
    return (std::filesystem::path("assets") / fileName).lexically_normal();
}

std::filesystem::path findRegressionAudioAsset(const std::string& fileName) {
    return (std::filesystem::path("assets") / "audio" / fileName).lexically_normal();
}

nlohmann::json makeVectorJson(float x, float y) {
    return nlohmann::json{{"x", x}, {"y", y}};
}

nlohmann::json makeRectJson(float x, float y, float w, float h) {
    return nlohmann::json{{"x", x}, {"y", y}, {"w", w}, {"h", h}};
}

nlohmann::json makeGameObjectJson(int id, const std::string& name) {
    return nlohmann::json{{"id", id},
                          {"rotation", 0.0f},
                          {"active", true},
                          {"position", makeVectorJson(0.0f, 0.0f)},
                          {"scale", makeVectorJson(1.0f, 1.0f)},
                          {"name", name},
                          {"tag", ""},
                          {"children", nlohmann::json::array()},
                          {"components", nlohmann::json::array()}};
}

const nlohmann::json* findSavedObject(const nlohmann::json& objects, const std::string& name) {
    for (const nlohmann::json& objectJson : objects) {
        if (!objectJson.is_object()) {
            continue;
        }

        const auto nameIt = objectJson.find("name");
        if (nameIt != objectJson.end() && nameIt->is_string() &&
            nameIt->get<std::string>() == name) {
            return &objectJson;
        }
    }

    return nullptr;
}

const nlohmann::json* findSavedComponent(const nlohmann::json& components,
                                         ComponentType componentType) {
    for (const nlohmann::json& componentJson : components) {
        if (!componentJson.is_object()) {
            continue;
        }

        const auto typeIt = componentJson.find("type");
        if (typeIt != componentJson.end() && typeIt->is_number_integer() &&
            typeIt->get<int>() == static_cast<int>(componentType)) {
            return &componentJson;
        }
    }

    return nullptr;
}

void writeJsonFile(const std::filesystem::path& path, const nlohmann::json& document,
                   const std::string& errorMessage) {
    if (path.has_parent_path()) {
        std::error_code directoryError;
        std::filesystem::create_directories(path.parent_path(), directoryError);
    }

    std::ofstream file(path);
    require(file.is_open(), errorMessage);
    file << document.dump(4);
}

void destroyNamedObject(Runtime& gameManager, const std::string& name) {
    GameObject* gameObject = gameManager.getGameObject(name);
    if (gameObject == nullptr) {
        return;
    }

    gameManager.destroyGameObject(gameObject);
}

void testSceneLoading() {
    Runtime& gameManager = Runtime::current();
    require(gameManager.getWindowHandle() != nullptr,
            "Scene loading regression requires an SDLWindow.");

    std::filesystem::path scenePath =
        std::filesystem::current_path() / "scene_loading_regression.scene";
    std::filesystem::path wallTexturePath = findRegressionAsset("wall.png");
    std::string sceneSpritePath = wallTexturePath.generic_string();

    auto cleanup = [&]() {
        destroyNamedObject(gameManager, "Loaded Ball");
        destroyNamedObject(gameManager, "Loaded Camera");

        drainPhysicsQueuesAndDeleteMarkedObjects(gameManager);

        std::error_code errorCode;
        std::filesystem::remove(scenePath, errorCode);
    };

    cleanup();

    try {
        nlohmann::json loadedBallJson = makeGameObjectJson(1100, "Loaded Ball");
        loadedBallJson["tag"] = "Player";
        loadedBallJson["position"] = makeVectorJson(123.0f, 234.0f);
        loadedBallJson["rotation"] = 0.5f;
        loadedBallJson["scale"] = makeVectorJson(2.0f, 1.5f);
        loadedBallJson["components"].push_back(
            {{"id", 1101},
             {"velocity", makeVectorJson(10.0f, -20.0f)},
             {"force", makeVectorJson(1.0f, 2.0f)},
             {"mass", 7.0f},
             {"angularVelocity", 0.25f},
             {"torque", 0.75f},
             {"friction", 0.4f},
             {"restitution", 0.6f},
             {"bodyType", static_cast<int>(BodyType::DYNAMIC)},
             {"type", static_cast<int>(ComponentType::RIGID_BODY)},
             {"gravity", false}});
        loadedBallJson["components"].push_back(
            {{"id", 1102},
             {"radius", 12.0f},
             {"offset", makeVectorJson(-3.0f, 4.0f)},
             {"trigger", false},
             {"collisionGroup", 3},
             {"type", static_cast<int>(ComponentType::COLLIDER)},
             {"colliderType", static_cast<int>(ColliderType::CircleCollider)},
             {"collisionMask", 5}});
        loadedBallJson["components"].push_back({{"id", 1103},
                                                {"textureFilePath", sceneSpritePath},
                                                {"flip", static_cast<int>(SDL_FLIP_HORIZONTAL)},
                                                {"width", 32.0f},
                                                {"height", 48.0f},
                                                {"sourceRectEnabled", false},
                                                {"type", static_cast<int>(ComponentType::SPRITE)}});

        nlohmann::json loadedCameraJson = makeGameObjectJson(1200, "Loaded Camera");
        loadedCameraJson["components"].push_back(
            {{"id", 1201},
             {"width", 320.0f},
             {"height", 240.0f},
             {"type", static_cast<int>(ComponentType::CAMERA)}});
        loadedCameraJson["position"] = makeVectorJson(5.0f, 10.0f);

        writeJsonFile(scenePath, nlohmann::json::array({loadedBallJson, loadedCameraJson}),
                      "Scene loading regression failed to create the temporary scene file.");

        Scene scene(scenePath.string());
        gameManager.loadScene(scene);

        GameObject* loadedBall = gameManager.getGameObject("Loaded Ball");
        require(loadedBall != nullptr,
                "Scene loading regression failed to create the ball object.");
        require(loadedBall->getTag() == "Player",
                "Scene loading regression failed to load the object tag.");
        require(std::abs(loadedBall->getPosition().x() - 123.0f) <= 1e-5f &&
                    std::abs(loadedBall->getPosition().y() - 234.0f) <= 1e-5f,
                "Scene loading regression failed to load the object position.");
        require(std::abs(loadedBall->getRotation() - 0.5f) <= 1e-5f,
                "Scene loading regression failed to load the object rotation.");
        require(std::abs(loadedBall->getScale().x() - 2.0f) <= 1e-5f &&
                    std::abs(loadedBall->getScale().y() - 1.5f) <= 1e-5f,
                "Scene loading regression failed to load the object scale.");

        Rigidbody* rigidbody = loadedBall->getComponent<Rigidbody>();
        require(rigidbody != nullptr,
                "Scene loading regression failed to load the rigidbody component.");
        require(rigidbody->getBodyType() == BodyType::DYNAMIC && !rigidbody->getGravity(),
                "Scene loading regression failed to load rigidbody type or gravity.");
        require(std::abs(rigidbody->getMass() - 7.0f) <= 1e-5f,
                "Scene loading regression failed to load rigidbody mass.");
        require(std::abs(rigidbody->getVelocity().x() - 10.0f) <= 1e-5f &&
                    std::abs(rigidbody->getVelocity().y() + 20.0f) <= 1e-5f,
                "Scene loading regression failed to load rigidbody velocity.");
        require(std::abs(rigidbody->getForce().x() - 1.0f) <= 1e-5f &&
                    std::abs(rigidbody->getForce().y() - 2.0f) <= 1e-5f,
                "Scene loading regression failed to load rigidbody force.");
        require(std::abs(rigidbody->getAngularVelocity() - 0.25f) <= 1e-5f &&
                    std::abs(rigidbody->getTorque() - 0.75f) <= 1e-5f,
                "Scene loading regression failed to load angular rigidbody values.");
        require(std::abs(rigidbody->getFriction() - 0.4f) <= 1e-5f &&
                    std::abs(rigidbody->getRestitution() - 0.6f) <= 1e-5f,
                "Scene loading regression failed to load rigidbody material properties.");

        CircleCollider* circleCollider = loadedBall->getComponent<CircleCollider>();
        require(circleCollider != nullptr,
                "Scene loading regression failed to load the circle collider.");
        require(std::abs(circleCollider->getRadius() - 24.0f) <= 1e-5f,
                "Scene loading regression failed to load the circle collider radius.");
        require(circleCollider->getCollisionGroup() == 3 &&
                    circleCollider->getCollisionMask() == 5 && !circleCollider->getIsTrigger(),
                "Scene loading regression failed to load the circle collider filter settings.");
        require(std::abs(circleCollider->getOffset().x() + 3.0f) <= 1e-5f &&
                    std::abs(circleCollider->getOffset().y() - 4.0f) <= 1e-5f,
                "Scene loading regression failed to load the circle collider offset.");

        Sprite* sprite = loadedBall->getComponent<Sprite>();
        require(sprite != nullptr, "Scene loading regression failed to load the sprite component.");
        require(sprite->getTexture() != nullptr,
                "Scene loading regression failed to load the sprite texture.");
        require(sprite->getFlip() == SDL_FLIP_HORIZONTAL,
                "Scene loading regression failed to load the sprite flip mode.");
        require(std::abs(sprite->getWidthWithoutScale() - 32.0f) <= 1e-5f &&
                    std::abs(sprite->getHeightWithoutScale() - 48.0f) <= 1e-5f,
                "Scene loading regression failed to load the sprite size.");

        GameObject* loadedCameraObject = gameManager.getGameObject("Loaded Camera");
        require(loadedCameraObject != nullptr,
                "Scene loading regression failed to create the camera object.");

        Camera* camera = loadedCameraObject->getComponent<Camera>();
        require(camera != nullptr, "Scene loading regression failed to load the camera component.");
        require(
            gameManager.getMainCamera() == camera,
            "Scene loading regression failed to register the loaded camera as the main camera.");
        const SDL_FRect& cameraRect = camera->getCamera();
        require(std::abs(cameraRect.x - 5.0f) <= 1e-5f && std::abs(cameraRect.y - 10.0f) <= 1e-5f &&
                    std::abs(cameraRect.w - 320.0f) <= 1e-5f &&
                    std::abs(cameraRect.h - 240.0f) <= 1e-5f,
                "Scene loading regression failed to load the camera viewport.");

        cleanup();
    } catch (const std::exception&) {
        cleanup();
        throw;
    }
}

void testSceneSavingRoundTrip() {
    Runtime& gameManager = Runtime::current();
    require(gameManager.getWindowHandle() != nullptr,
            "Scene round-trip regression requires an SDLWindow.");

    std::filesystem::path scenePath =
        std::filesystem::current_path() / "scene_roundtrip_regression.scene";
    std::filesystem::path wallTexturePath = findRegressionAsset("wall.png");
    std::string expectedSavedSpritePath = wallTexturePath.generic_string();
    std::string wallTexturePathString = wallTexturePath.generic_string();

    auto cleanup = [&]() {
        destroyNamedObject(gameManager, "Roundtrip Ball");
        destroyNamedObject(gameManager, "Roundtrip Camera");

        drainPhysicsQueuesAndDeleteMarkedObjects(gameManager);

        std::error_code errorCode;
        std::filesystem::remove(scenePath, errorCode);
    };

    cleanup();

    try {
        GameObject* roundtripBall = gameManager.createGameObject()
                                        ->setName("Roundtrip Ball")
                                        ->setTag("Roundtrip")
                                        ->setPosition(Eigen::Vector2f(210.0f, 220.0f))
                                        ->setRotation(0.25f)
                                        ->setScale(Eigen::Vector2f(2.0f, 1.5f))
                                        ->addComponent<Rigidbody>(KINEMATIC, false)
                                        ->addComponent<CircleCollider>(12.0f)
                                        ->addComponent<Sprite>(wallTexturePathString.c_str(),
                                                               SDL_FLIP_VERTICAL, 32.0f, 48.0f);

        Sprite* sourceSprite = roundtripBall->getComponent<Sprite>();
        require(sourceSprite != nullptr && sourceSprite->getTexture() != nullptr,
                "Scene round-trip regression failed to create the source sprite texture.");

        Rigidbody* rigidbody = roundtripBall->getComponent<Rigidbody>();
        require(rigidbody != nullptr,
                "Scene round-trip regression failed to create the source rigidbody.");
        rigidbody->setMass(9.0f)
            ->setVelocity(Eigen::Vector2f(30.0f, -40.0f))
            ->setForce(Eigen::Vector2f(4.0f, 5.0f))
            ->setAngularVelocity(0.6f)
            ->setTorque(1.2f)
            ->setFriction(0.3f)
            ->setRestitution(0.7f);

        CircleCollider* circleCollider = roundtripBall->getComponent<CircleCollider>();
        require(circleCollider != nullptr,
                "Scene round-trip regression failed to create the source circle collider.");
        circleCollider->setOffset(Eigen::Vector2f(6.0f, -8.0f));
        circleCollider->setIsTrigger(true);
        circleCollider->setCollisionGroup(7);
        circleCollider->setCollisionMask(11);

        GameObject* roundtripCamera = gameManager.createGameObject()
                                          ->setName("Roundtrip Camera")
                                          ->addComponent<Camera>(3.0f, 4.0f, 300.0f, 200.0f);

        Scene scene(scenePath.string());
        gameManager.saveScene(scene);

        require(std::filesystem::exists(scenePath),
                "Scene round-trip regression failed to create the saved scene file.");

        std::ifstream savedSceneFile(scenePath);
        require(savedSceneFile.is_open(),
                "Scene round-trip regression failed to reopen the saved scene file.");
        const nlohmann::json savedScene = nlohmann::json::parse(savedSceneFile);
        require(savedScene.is_array(),
                "Scene round-trip regression failed to save the objects array.");
        const nlohmann::json* savedBall = findSavedObject(savedScene, "Roundtrip Ball");
        require(savedBall != nullptr,
                "Scene round-trip regression failed to save the ball object.");
        const nlohmann::json* savedSprite =
            findSavedComponent(savedBall->at("components"), ComponentType::SPRITE);
        require(
            savedSprite != nullptr &&
                savedSprite->at("textureFilePath").get<std::string>() == expectedSavedSpritePath,
            "Scene round-trip regression failed to save sprite paths relative to the scene file.");
        const nlohmann::json* savedCollider =
            findSavedComponent(savedBall->at("components"), ComponentType::COLLIDER);
        require(savedCollider != nullptr,
                "Scene round-trip regression failed to save the collider component.");
        require(std::abs(savedCollider->at("offset").at("x").get<float>() - 6.0f) <= 1e-5f &&
                    std::abs(savedCollider->at("offset").at("y").get<float>() + 8.0f) <= 1e-5f,
                "Scene round-trip regression failed to save the collider offset.");

        destroyNamedObject(gameManager, "Roundtrip Ball");
        destroyNamedObject(gameManager, "Roundtrip Camera");
        drainPhysicsQueuesAndDeleteMarkedObjects(gameManager);

        gameManager.loadScene(scene);

        GameObject* loadedBall = gameManager.getGameObject("Roundtrip Ball");
        require(loadedBall != nullptr,
                "Scene round-trip regression failed to recreate the saved ball.");
        require(loadedBall->getTag() == "Roundtrip",
                "Scene round-trip regression failed to preserve the object tag.");
        require(std::abs(loadedBall->getPosition().x() - 210.0f) <= 1e-5f &&
                    std::abs(loadedBall->getPosition().y() - 220.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the object position.");
        require(std::abs(loadedBall->getRotation() - 0.25f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the object rotation.");
        require(std::abs(loadedBall->getScale().x() - 2.0f) <= 1e-5f &&
                    std::abs(loadedBall->getScale().y() - 1.5f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the object scale.");

        Rigidbody* loadedRigidbody = loadedBall->getComponent<Rigidbody>();
        require(loadedRigidbody != nullptr,
                "Scene round-trip regression failed to reload the rigidbody.");
        require(
            loadedRigidbody->getBodyType() == BodyType::KINEMATIC && !loadedRigidbody->getGravity(),
            "Scene round-trip regression failed to preserve rigidbody bodyType or gravity.");
        require(std::abs(loadedRigidbody->getMass() - 9.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve rigidbody mass.");
        require(std::abs(loadedRigidbody->getVelocity().x() - 30.0f) <= 1e-5f &&
                    std::abs(loadedRigidbody->getVelocity().y() + 40.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve rigidbody velocity.");
        require(std::abs(loadedRigidbody->getForce().x() - 4.0f) <= 1e-5f &&
                    std::abs(loadedRigidbody->getForce().y() - 5.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve rigidbody force.");
        require(std::abs(loadedRigidbody->getAngularVelocity() - 0.6f) <= 1e-5f &&
                    std::abs(loadedRigidbody->getTorque() - 1.2f) <= 1e-5f,
                "Scene round-trip regression failed to preserve angular rigidbody values.");
        require(std::abs(loadedRigidbody->getFriction() - 0.3f) <= 1e-5f &&
                    std::abs(loadedRigidbody->getRestitution() - 0.7f) <= 1e-5f,
                "Scene round-trip regression failed to preserve rigidbody material properties.");

        CircleCollider* loadedCircleCollider = loadedBall->getComponent<CircleCollider>();
        require(loadedCircleCollider != nullptr,
                "Scene round-trip regression failed to reload the circle collider.");
        require(std::abs(loadedCircleCollider->getRadius() - 24.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the circle collider radius.");
        require(
            loadedCircleCollider->getIsTrigger() &&
                loadedCircleCollider->getCollisionGroup() == 7 &&
                loadedCircleCollider->getCollisionMask() == 11,
            "Scene round-trip regression failed to preserve the circle collider filter settings.");
        require(std::abs(loadedCircleCollider->getOffset().x() - 6.0f) <= 1e-5f &&
                    std::abs(loadedCircleCollider->getOffset().y() + 8.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the collider offset.");

        Sprite* loadedSprite = loadedBall->getComponent<Sprite>();
        require(loadedSprite != nullptr,
                "Scene round-trip regression failed to reload the sprite.");
        require(loadedSprite->getTexture() != nullptr,
                "Scene round-trip regression failed to reload the sprite texture.");
        require(loadedSprite->getFlip() == SDL_FLIP_VERTICAL,
                "Scene round-trip regression failed to preserve the sprite flip mode.");
        require(std::abs(loadedSprite->getWidthWithoutScale() - 32.0f) <= 1e-5f &&
                    std::abs(loadedSprite->getHeightWithoutScale() - 48.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the sprite size.");

        GameObject* loadedCameraObject = gameManager.getGameObject("Roundtrip Camera");
        require(loadedCameraObject != nullptr,
                "Scene round-trip regression failed to recreate the saved camera.");
        Camera* loadedCamera = loadedCameraObject->getComponent<Camera>();
        require(loadedCamera != nullptr,
                "Scene round-trip regression failed to reload the camera component.");
        require(gameManager.getMainCamera() == loadedCamera,
                "Scene round-trip regression failed to register the reloaded camera as the main "
                "camera.");
        const SDL_FRect& loadedCameraRect = loadedCamera->getCamera();
        require(std::abs(loadedCameraRect.x - 3.0f) <= 1e-5f &&
                    std::abs(loadedCameraRect.y - 4.0f) <= 1e-5f &&
                    std::abs(loadedCameraRect.w - 300.0f) <= 1e-5f &&
                    std::abs(loadedCameraRect.h - 200.0f) <= 1e-5f,
                "Scene round-trip regression failed to preserve the camera viewport.");

        cleanup();
    } catch (const std::exception&) {
        cleanup();
        throw;
    }
}

void testRestitutionBounce() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* floor = createStaticBox(gameManager, "Bounce Floor", 220.0f, 320.0f, 400.0f, 40.0f);
    GameObject* ball = createDynamicCircle(gameManager, "Bounce Ball", 220.0f, 120.0f, 20.0f);
    sceneScope.add(floor);
    sceneScope.add(ball);

    Rigidbody* rigidbody = ball->getComponent<Rigidbody>();
    require(rigidbody != nullptr, "Restitution regression lost the circle rigidbody.");
    rigidbody->setRestitution(0.8f);
    rigidbody->setFriction(0.0f);

    const float expectedContactHeight = 320.0f - 20.0f - 20.0f;
    bool observedBounce = false;

    for (int frameIndex = 0; frameIndex < 360; ++frameIndex) {
        gameManager.simulateFrame(kTimeStep);

        if (ball->getPosition().y() >= expectedContactHeight - 2.0f &&
            rigidbody->getVelocity().y() < -5.0f) {
            observedBounce = true;
            break;
        }
    }

    require(observedBounce,
            "Restitution regression never produced an upward post-impact velocity.");
}

void testKinematicBodySemantics() {
    Runtime& gameManager = Runtime::current();

    {
        SceneScope sceneScope(gameManager);
        GameObject* kinematicMover =
            createKinematicBox(gameManager, "Kinematic Mover", 100.0f, 100.0f, 80.0f, 20.0f, true);
        GameObject* staticWall =
            createStaticBox(gameManager, "Kinematic Wall", 200.0f, 100.0f, 20.0f, 220.0f);
        sceneScope.add(kinematicMover);
        sceneScope.add(staticWall);

        Rigidbody* kinematicBody = kinematicMover->getComponent<Rigidbody>();
        require(kinematicBody != nullptr, "Kinematic regression lost the mover rigidbody.");

        kinematicBody->setVelocity(Eigen::Vector2f(120.0f, 0.0f));
        kinematicBody->setForce(Eigen::Vector2f(5000.0f, 5000.0f));

        simulateFrames(gameManager, 180);

        require(kinematicBody->getInverseMass() == 0.0f,
                "Kinematic bodies must have zero inverse mass in the solver.");
        require(kinematicBody->getInverseMomentOfInertia() == 0.0f,
                "Kinematic bodies must have zero inverse inertia in the solver.");
        require(kinematicMover->getPosition().x() <= 151.0f,
                "Kinematic body passed through a static wall instead of being blocked.");
        require(std::abs(kinematicMover->getPosition().y() - 100.0f) <= 1.0f,
                "Kinematic body should ignore gravity and force-based integration.");
        require(std::abs(kinematicBody->getVelocity().x()) <= 1.0f,
                "Kinematic body should have its wall-normal velocity cancelled on contact.");
    }

    {
        SceneScope sceneScope(gameManager);
        GameObject* kinematicFloor =
            createKinematicBox(gameManager, "Kinematic Floor", 260.0f, 340.0f, 360.0f, 40.0f, true);
        GameObject* dynamicBox =
            createDynamicBox(gameManager, "Dynamic On Kinematic", 260.0f, 180.0f, 40.0f, 40.0f);
        sceneScope.add(kinematicFloor);
        sceneScope.add(dynamicBox);

        simulateFrames(gameManager, 720);

        Rigidbody* dynamicBody = dynamicBox->getComponent<Rigidbody>();
        require(dynamicBody != nullptr, "Kinematic floor regression lost the dynamic rigidbody.");
        require(std::abs(kinematicFloor->getPosition().y() - 340.0f) <= 0.5f,
                "Kinematic floor should not be displaced by gravity or solver impulses.");
        require(dynamicBody->hasSupportContact(),
                "Dynamic body failed to register support from a kinematic floor.");
        require(std::abs(dynamicBox->getPosition().y() - 300.0f) <= 6.0f,
                "Dynamic body failed to settle on the kinematic floor.");
    }

    {
        SceneScope sceneScope(gameManager);
        GameObject* staticFloor = createStaticBox(gameManager, "Static Floor For Kinematic", 260.0f,
                                                  340.0f, 360.0f, 40.0f);
        GameObject* kinematicBox = createKinematicBox(gameManager, "Kinematic Supported Box",
                                                      260.0f, 300.0f, 40.0f, 40.0f, false);
        sceneScope.add(staticFloor);
        sceneScope.add(kinematicBox);

        gameManager.simulateFrame(kTimeStep);

        Rigidbody* kinematicBody = kinematicBox->getComponent<Rigidbody>();
        require(kinematicBody != nullptr, "Kinematic support regression lost the rigidbody.");
        require(
            kinematicBody->hasSupportContact(),
            "Kinematic body failed to register support contact while resting on a static floor.");
    }
}

void testAnimatorComponentPlayback() {
    Runtime& gameManager = Runtime::current();

    const std::filesystem::path frameAPath =
        createTemporaryBmpAsset("animator_frame_a_regression.bmp", 255, 0, 0);
    const std::filesystem::path frameBPath =
        createTemporaryBmpAsset("animator_frame_b_regression.bmp", 0, 255, 0);
    const std::string canonicalFrameAPath = canonicalAssetPathForTest(frameAPath);
    const std::string canonicalFrameBPath = canonicalAssetPathForTest(frameBPath);

    auto cleanupFiles = [&]() {
        std::error_code errorCode;
        std::filesystem::remove(frameAPath, errorCode);
        std::filesystem::remove(frameBPath, errorCode);
    };

    try {
        auto frameATexture =
            gameManager.loadTexture(canonicalAssetPathForTest(frameAPath));
        auto frameBTexture =
            gameManager.loadTexture(canonicalAssetPathForTest(frameBPath));
        require(frameATexture && frameBTexture,
                "Animator regression failed to load the test frame textures.");

        const std::vector<AnimationFrame> blinkFrames = {AnimationFrame(frameATexture, 0.1f),
                                                         AnimationFrame(frameBTexture, 0.1f)};
        AnimationClip blinkAnimationClip(blinkFrames, true);

        SceneScope sceneScope(gameManager);
        GameObject* animatedObject =
            gameManager.createGameObject()
                ->setName("Animated Sprite")
                ->addComponent<Sprite>(canonicalFrameAPath.c_str(), SDL_FLIP_NONE, 8.0f, 8.0f)
                ->addComponent<Animator>();
        sceneScope.add(animatedObject);

        Animator* animator = animatedObject->getComponent<Animator>();
        Sprite* sprite = animatedObject->getComponent<Sprite>();
        require(animator != nullptr,
                "Animator regression failed to create the animator component.");
        require(sprite != nullptr, "Animator regression failed to create the sprite component.");

        require(animator->play(blinkAnimationClip),
                "Animator regression failed to start the test animation clip.");
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalFrameAPath,
                "Animator regression failed to apply the initial clip frame.");

        simulateFrames(gameManager, 4);
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalFrameAPath,
                "Animator regression failed to respect the animation clip playback speed.");

        simulateFrames(gameManager, 9);
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalFrameBPath,
                "Animator regression failed to advance to the second frame.");

        require(animator->play(blinkAnimationClip),
                "Animator regression restarted instead of reusing the current animation clip.");
        require(animator->getCurrentFrameIndex() == 1,
                "Animator regression reset the current frame when asked to play the already active "
                "animation clip.");

        simulateFrames(gameManager, 12);
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalFrameAPath,
                "Animator regression failed to loop back to the first frame.");

        cleanupFiles();
    } catch (const std::exception&) {
        cleanupFiles();
        throw;
    }
}

void testAnimatorAdvancedPlayback() {
    Runtime& gameManager = Runtime::current();

    const std::filesystem::path frameAPath =
        createTemporaryBmpAsset("animator_advanced_idle_regression.bmp", 255, 0, 0);
    const std::filesystem::path sheetPath =
        createTemporaryStripBmpAsset("animator_advanced_sheet_regression.bmp");
    const std::string canonicalFrameAPath = canonicalAssetPathForTest(frameAPath);
    const std::string canonicalSheetPath = canonicalAssetPathForTest(sheetPath);

    auto cleanupFiles = [&]() {
        std::error_code errorCode;
        std::filesystem::remove(frameAPath, errorCode);
        std::filesystem::remove(sheetPath, errorCode);
    };

    try {
        auto idleTexture =
            gameManager.loadTexture(canonicalAssetPathForTest(frameAPath));
        auto sheetTexture =
            gameManager.loadTexture(canonicalAssetPathForTest(sheetPath));
        require(idleTexture && sheetTexture,
                "Advanced animator regression failed to load the clip textures.");

        const std::vector<AnimationFrame> idleFrames = {AnimationFrame(idleTexture, 1.0f)};

        const std::vector<AnimationFrame> stripFrames = {
            AnimationFrame(sheetTexture, SDL_FRect{0.0f, 0.0f, 4.0f, 4.0f}, 0.05f),
            AnimationFrame(sheetTexture, SDL_FRect{4.0f, 0.0f, 4.0f, 4.0f}, 0.05f)};
        AnimationClip stripAnimationClip(stripFrames, false);
        AnimationClip idleAnimationClip(idleFrames, true);

        SceneScope sceneScope(gameManager);
        GameObject* animatedObject =
            gameManager.createGameObject()
                ->setName("Advanced Animated Sprite")
                ->addComponent<Sprite>(canonicalFrameAPath.c_str(), SDL_FLIP_NONE, 4.0f, 4.0f)
                ->addComponent<Animator>();
        sceneScope.add(animatedObject);

        Animator* animator = animatedObject->getComponent<Animator>();
        Sprite* sprite = animatedObject->getComponent<Sprite>();
        require(animator != nullptr,
                "Advanced animator regression failed to create the animator component.");
        require(sprite != nullptr,
                "Advanced animator regression failed to create the sprite component.");

        require(animator->play(stripAnimationClip),
                "Advanced animator regression failed to start one-shot playback.");

        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalSheetPath,
                "Advanced animator regression failed to apply the strip texture.");
        require(sprite->getSourceRect() != nullptr &&
                    std::abs(sprite->getSourceRect()->x - 0.0f) <= 1e-5f,
                "Advanced animator regression failed to apply the first strip source rectangle.");

        simulateFrames(gameManager, 7);
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalSheetPath,
                "Advanced animator regression unexpectedly changed the strip texture mid-clip.");
        require(sprite->getSourceRect() != nullptr &&
                    std::abs(sprite->getSourceRect()->x - 4.0f) <= 1e-5f,
                "Advanced animator regression failed to advance to the second strip frame.");

        simulateFrames(gameManager, 7);
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalSheetPath,
                "Advanced animator regression failed to keep the final one-shot frame active after "
                "playback completed.");
        require(sprite->getSourceRect() != nullptr &&
                    std::abs(sprite->getSourceRect()->x - 4.0f) <= 1e-5f,
                "Advanced animator regression failed to stop on the final one-shot frame.");
        require(!animator->getIsPlaying(),
                "Advanced animator regression failed to stop playback when a non-looping animation "
                "finished.");

        require(animator->play(idleAnimationClip),
                "Advanced animator regression failed to switch to a replacement animation clip.");
        require(sprite->getTextureRegion().texture &&
                    sprite->getTextureRegion().texture.getFilePathView() == canonicalFrameAPath,
                "Advanced animator regression failed to switch to the idle animation clip.");
        require(sprite->getSourceRect() == nullptr,
                "Advanced animator regression failed to clear the sprite source "
                "rectangle when switching to a full-frame animation clip.");

        cleanupFiles();
    } catch (const std::exception&) {
        cleanupFiles();
        throw;
    }
}

void testAnimationClipFileRoundTrip() {
    Runtime& gameManager = Runtime::current();

    const std::filesystem::path frameAPath =
        createTemporaryBmpAsset("animationclip_roundtrip_idle_regression.bmp", 255, 0, 0);
    const std::filesystem::path sheetPath =
        createTemporaryStripBmpAsset("animationclip_roundtrip_sheet_regression.bmp");
    const std::filesystem::path clipPath =
        makeRuntimeAssetPath("animationclip_roundtrip_regression.animset");
    const std::string canonicalFrameAPath = canonicalAssetPathForTest(frameAPath);
    const std::string canonicalSheetPath = canonicalAssetPathForTest(sheetPath);

    auto cleanupFiles = [&]() {
        std::error_code errorCode;
        std::filesystem::remove(frameAPath, errorCode);
        std::filesystem::remove(sheetPath, errorCode);
        std::filesystem::remove(clipPath, errorCode);
    };

    try {
        auto idleTexture =
            gameManager.loadTexture(canonicalAssetPathForTest(frameAPath));
        auto sheetTexture =
            gameManager.loadTexture(canonicalAssetPathForTest(sheetPath));
        require(idleTexture && sheetTexture,
                "Animation clip file round-trip regression failed to load the source textures.");

        const std::vector<AnimationFrame> frames = {
            AnimationFrame(idleTexture, 0.05f),
            AnimationFrame(sheetTexture, SDL_FRect{4.0f, 0.0f, 4.0f, 4.0f}, 0.05f)};
        const AnimationClip sourceClip(frames, false, canonicalAssetPathForTest(clipPath));

        writeJsonFile(clipPath, sourceClip.toDocument(),
                      "Animation clip file round-trip regression failed to create the clip file.");
        auto loadedClip =
            gameManager.loadAnimationClip(canonicalAssetPathForTest(clipPath));
        require(bool(loadedClip),
                "Animation clip file round-trip regression failed to load the saved clip file.");

        require(!loadedClip.getLoop(),
                "Animation clip file round-trip regression lost the clip loop flag.");
        require(loadedClip.getFrames().size() == 2,
                "Animation clip file round-trip regression lost clip frames during save/load.");

        const AnimationFrame& loadedIdleFrame = loadedClip.getFrames()[0];
        const AnimationFrame& loadedStripFrame = loadedClip.getFrames()[1];

        require(loadedIdleFrame.region.texture &&
                    loadedIdleFrame.region.texture.getFilePathView() == canonicalFrameAPath,
                "Animation clip file round-trip regression lost the first frame texture path.");
        require(!loadedIdleFrame.region.hasSourceRect,
                "Animation clip file round-trip regression added an unexpected source rectangle to "
                "the first frame.");
        require(loadedStripFrame.region.texture &&
                    loadedStripFrame.region.texture.getFilePathView() == canonicalSheetPath,
                "Animation clip file round-trip regression lost the second frame texture path.");
        require(loadedStripFrame.region.hasSourceRect,
                "Animation clip file round-trip regression lost the strip frame source rectangle.");
        require(std::abs(loadedStripFrame.duration - 0.05f) <= 1e-5f,
                "Animation clip file round-trip regression lost the strip frame duration.");
        require(std::abs(loadedStripFrame.region.sourceRect.x - 4.0f) <= 1e-5f &&
                    std::abs(loadedStripFrame.region.sourceRect.y) <= 1e-5f &&
                    std::abs(loadedStripFrame.region.sourceRect.w - 4.0f) <= 1e-5f &&
                    std::abs(loadedStripFrame.region.sourceRect.h - 4.0f) <= 1e-5f,
                "Animation clip file round-trip regression lost the strip frame source rectangle "
                "contents.");

        // T061: reject finite positive doubles that overflow or underflow float duration on
        // AnimationClip & AnimationFrame
        for (const double extremeDuration : {1e39, 1e-50}) {
            AnimationFrame preservedFrame({}, 0.25f);
            bool frameRejected = false;
            try {
                const nlohmann::json badFrameJson = {
                    {"duration", extremeDuration},
                    {"sourceRect", {{"x", 0.0}, {"y", 0.0}, {"w", 0.0}, {"h", 0.0}}},
                    {"hasSourceRect", false},
                    {"textureWrapperFilePath", ""}};
                from_json(badFrameJson, preservedFrame);
            } catch (const std::exception&) {
                frameRejected = true;
            }
            require(frameRejected && std::abs(preservedFrame.duration - 0.25f) <= 1e-6f,
                    "AnimationFrame deserialization must reject float-overflow/underflow duration "
                    "without mutation.");

            platformator_detail::AnimationClipResource preservedClip({AnimationFrame({}, 0.5f)}, false,
                                        "assets/preserved.animset");
            bool clipRejected = false;
            try {
                const nlohmann::json badClipJson = {
                    {"frames",
                     nlohmann::json::array(
                         {{{"duration", extremeDuration},
                           {"sourceRect", {{"x", 0.0}, {"y", 0.0}, {"w", 0.0}, {"h", 0.0}}},
                           {"hasSourceRect", false},
                           {"textureWrapperFilePath", ""}}})},
                    {"loop", true},
                    {"filePath", "assets/bad.animset"}};
                from_json(badClipJson, preservedClip);
            } catch (const std::exception&) {
                clipRejected = true;
            }
            require(
                clipRejected && preservedClip.getFrames().size() == 1 && !preservedClip.getLoop(),
                "AnimationClip deserialization must reject float-overflow/underflow duration "
                "without mutation.");
        }

        cleanupFiles();
    } catch (const std::exception&) {
        cleanupFiles();
        throw;
    }
}

void testAudioComponentControls() {
    Runtime& gameManager = Runtime::current();
    require(gameManager.getWindowHandle() != nullptr, "Audio regression requires an SDLWindow.");

    const std::filesystem::path audioPath = findRegressionAudioAsset("jump.wav");
    const std::string audioPathString = audioPath.string();

    SceneScope sceneScope(gameManager);
    GameObject* audioObject = gameManager.createGameObject()
                                  ->setName("Audio Object")
                                  ->addComponent<Audio>(audioPathString.c_str());
    sceneScope.add(audioObject);

    Audio* audio = audioObject->getComponent<Audio>();
    require(audio != nullptr, "Audio regression failed to create the audio component.");
    require(bool(audio->getAudioClip()),
            "Audio regression failed to load the test audio asset.");

    audio->setGain(0.5f);
    require(std::abs(audio->getGain() - 0.5f) <= 1e-5f,
            "Audio regression failed to apply the configured gain.");

    require(audio->play(), "Audio regression failed to start playback.");
    require(audio->isPlaying(), "Audio regression expected the track to be playing after play().");

    require(audio->pause(), "Audio regression failed to pause playback.");
    require(audio->isPaused(), "Audio regression expected the track to be paused after pause().");

    require(audio->resume(), "Audio regression failed to resume playback.");
    require(audio->isPlaying(),
            "Audio regression expected the track to be playing after resume().");

    require(audio->stop(), "Audio regression failed to stop playback.");
    require(!audio->isPlaying() && !audio->isPaused(),
            "Audio regression expected the track to be idle after stop().");
}

void testPathManagerCanonicalizationAndMissingAsset() {
    PathManager& pathManager = PathManager::getInstance();

    const ResolvedAssetPath sanitizedTexturePath = pathManager.resolveAssetPath("assets\\ball.png");
    require(sanitizedTexturePath.canonicalPath == "assets/ball.png",
            "PathManager regression failed to normalize separators in an assets path.");
    require(std::filesystem::is_regular_file(sanitizedTexturePath.absolutePath),
            "PathManager regression failed to resolve the canonical texture path to a real file on "
            "disk.");

    bool missingRejected = false;
    try {
        pathManager.resolveAssetPath("assets/textures/DOES_NOT_EXIST.PNG");
    } catch (const std::runtime_error&) {
        missingRejected = true;
    }
    require(missingRejected, "Missing assets must fail without fallback.");

    bool rejected = false;
    try {
        pathManager.resolveAssetPath("/tmp/not_in_assets/default_cube.obj");
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected,
            "Absolute paths outside the explicit root must reject rather than silently remap.");
}

void testPathManagerLookupDoesNotDependOnCurrentWorkingDirectory() {
    PathManager& pathManager = PathManager::getInstance();
    const std::filesystem::path temporaryWorkingDirectory =
        std::filesystem::temp_directory_path() / "platformator_pathmanager_cwd_regression";
    WorkingDirectoryScope workingDirectoryScope(std::filesystem::current_path());

    std::filesystem::create_directories(temporaryWorkingDirectory);
    std::filesystem::current_path(temporaryWorkingDirectory);

    const ResolvedAssetPath resolvedTexturePath = pathManager.resolveAssetPath("assets/ball.png");

    require(resolvedTexturePath.canonicalPath == "assets/ball.png",
            "PathManager regression changed the canonical asset path after the working directory "
            "changed.");
    require(std::filesystem::is_regular_file(resolvedTexturePath.absolutePath),
            "PathManager regression failed to find a real asset using executable-relative lookup.");
}

void testSceneLookupDoesNotDependOnCurrentWorkingDirectory() {
    const std::filesystem::path temporaryWorkingDirectory =
        std::filesystem::temp_directory_path() / "platformator_scene_cwd_regression";
    WorkingDirectoryScope workingDirectoryScope(std::filesystem::current_path());

    std::filesystem::create_directories(temporaryWorkingDirectory);
    std::filesystem::current_path(temporaryWorkingDirectory);

    Scene scene("assets/scenes/default.scene");
    std::vector<GameObject*> loadedObjects = scene.loadScene();
    require(!loadedObjects.empty(),
            "Scene path regression failed to load the default scene after changing the working "
            "directory.");
}

void testSceneLookupUsesConfiguredRootForBenchmarkScenes() {
    const std::filesystem::path temporaryWorkingDirectory =
        std::filesystem::temp_directory_path() / "platformator_scene_benchmark_path_regression";
    WorkingDirectoryScope workingDirectoryScope(std::filesystem::current_path());

    std::filesystem::create_directories(temporaryWorkingDirectory);
    std::filesystem::current_path(temporaryWorkingDirectory);

    Scene scene("assets/scenes/benchmarks/broad_phase_churn.scene");
    std::vector<GameObject*> loadedObjects = scene.loadScene();
    require(!loadedObjects.empty(),
            "Scene path regression failed to load a benchmark scene beneath the configured root.");
}

void testRotatedBoxSupportEdgeSelection() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* boxObject =
        createStaticBox(gameManager, "Rotated Support Box", 240.0f, 180.0f, 80.0f, 40.0f);
    sceneScope.add(boxObject);

    boxObject->setRotation(0.6f);

    BoxCollider* boxCollider = boxObject->getComponent<BoxCollider>();
    require(boxCollider != nullptr, "Rotated support-edge regression lost the box collider.");

    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();

    const auto& vertices = boxCollider->getVertices();

    auto verifyFaceEdge = [&](int axis, bool positive, const Eigen::Vector2f& normal,
                              const char* label) {
        Edge edge = boxCollider->getFaceEdge(axis, positive);

        float maxProjection = -std::numeric_limits<float>::infinity();
        for (const Eigen::Vector2f& vertex : vertices) {
            maxProjection = std::max(maxProjection, vertex.dot(normal));
        }

        constexpr float kProjectionTolerance = 1e-3f;
        require(
            std::abs(edge.v1.dot(normal) - maxProjection) <= kProjectionTolerance,
            std::string("Rotated support-edge regression chose a non-support first vertex for ") +
                label + ".");
        require(
            std::abs(edge.v2.dot(normal) - maxProjection) <= kProjectionTolerance,
            std::string("Rotated support-edge regression chose a non-support second vertex for ") +
                label + ".");
    };

    const auto& normals = boxCollider->getAxes();
    verifyFaceEdge(0, true, normals[0], "+x face normal");
    verifyFaceEdge(0, false, -normals[0], "-x face normal");
    verifyFaceEdge(1, true, normals[1], "+y face normal");
    verifyFaceEdge(1, false, -normals[1], "-y face normal");
}

void testParentChildRelativeMovement() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* parent = gameManager.createGameObject()->setName("Parent");
    sceneScope.add(parent);

    GameObject* child = gameManager.createGameObject();
    sceneScope.add(child);
    child->setName("Child");
    child->addComponent<BoxCollider>(20.0f, 10.0f);

    parent->addChild(child);
    require(gameManager.getObjectById(child->getId()) == child,
            "Parent-child regression expected manager-created children to remain registered after "
            "parenting.");

    child->setPosition(Eigen::Vector2f(15.0f, -8.0f));
    parent->setPosition(Eigen::Vector2f(120.0f, 64.0f));

    require((child->getPosition() - Eigen::Vector2f(135.0f, 56.0f)).squaredNorm() <= 1e-6f,
            "Parent-child regression expected child world position to follow parent movement while "
            "preserving local "
            "offset.");
    gameManager.simulateFrame(FRAME_TIME);

    BoxCollider* childCollider = child->getComponent<BoxCollider>();
    require(childCollider != nullptr, "Parent-child regression lost the child box collider.");

    Eigen::Vector2f colliderCenter = Eigen::Vector2f::Zero();
    for (const Eigen::Vector2f& vertex : childCollider->getVertices()) {
        colliderCenter += vertex;
    }
    colliderCenter /= 4.0f;

    require((colliderCenter - child->getPosition()).squaredNorm() <= 1e-6f,
            "Parent-child regression expected the child collider center to move with the child "
            "transform.");
}

void testColliderOffsetAffectsGeometry() {
    Runtime& gameManager = Runtime::current();

    SceneScope sceneScope(gameManager);
    GameObject* boxObject =
        createStaticBox(gameManager, "Offset Box", 200.0f, 120.0f, 40.0f, 20.0f);
    sceneScope.add(boxObject);

    BoxCollider* boxCollider = boxObject->getComponent<BoxCollider>();
    require(boxCollider != nullptr, "Collider offset regression lost the box collider.");

    boxCollider->setOffset(Eigen::Vector2f(10.0f, -5.0f));
    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();

    Eigen::Vector2f boxCenter = Eigen::Vector2f::Zero();
    for (const Eigen::Vector2f& vertex : boxCollider->getVertices()) {
        boxCenter += vertex;
    }
    boxCenter /= 4.0f;

    require(
        (boxCenter - Eigen::Vector2f(210.0f, 115.0f)).squaredNorm() <= 1e-6f,
        "Collider offset regression expected an unrotated box collider to shift by its offset.");

    boxObject->setRotation(std::numbers::pi_v<float> / 2.0f);
    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();

    boxCenter = Eigen::Vector2f::Zero();
    for (const Eigen::Vector2f& vertex : boxCollider->getVertices()) {
        boxCenter += vertex;
    }
    boxCenter /= 4.0f;

    require(
        (boxCenter - Eigen::Vector2f(205.0f, 130.0f)).squaredNorm() <= 1e-5f,
        "Collider offset regression expected the offset to rotate with the owning game object.");

    GameObject* circleObject =
        createDynamicCircle(gameManager, "Offset Circle", 80.0f, 90.0f, 12.0f);
    sceneScope.add(circleObject);

    CircleCollider* circleCollider = circleObject->getComponent<CircleCollider>();
    require(circleCollider != nullptr, "Collider offset regression lost the circle collider.");

    circleCollider->setOffset(Eigen::Vector2f(-6.0f, 4.0f));
    platformator_detail::RuntimeAccess::gameManager().flushIfIdle();

    require(std::abs((circleCollider->getTightMinX() + circleCollider->getTightMaxX()) * 0.5f -
                     74.0f) <= 1e-6f,
            "Collider offset regression expected the circle collider X projection center to "
            "include its offset.");
    require(std::abs((circleCollider->getTightMinY() + circleCollider->getTightMaxY()) * 0.5f -
                     94.0f) <= 1e-6f,
            "Collider offset regression expected the circle collider Y projection center to "
            "include its offset.");
}

void testFlatIdMapMovesLeaveSourceReusable() {
    struct Object : BaseObject {};

    Object object;
    platformator_detail::FlatIdMap source;
    source.insertOrAssign(1, &object);

    platformator_detail::FlatIdMap constructed(std::move(source));
    require(constructed.size() == 1 && constructed.find(1) == &object,
            "Move construction transfers the entry");
    require(source.empty() && source.find(1) == nullptr, "Move construction empties the source");
    source.insertOrAssign(2, &object);
    source.erase(2);
    require(source.empty(), "The move-constructed source supports insertion and erase");

    source.insertOrAssign(3, &object);
    constructed = std::move(source);
    require(
        constructed.size() == 1 && constructed.find(3) == &object && constructed.find(1) == nullptr,
        "Move assignment replaces the destination entries");
    require(source.empty() && source.find(3) == nullptr, "Move assignment empties the source");
    source.insertOrAssign(4, &object);
    source.erase(4);
    require(source.empty(), "The move-assigned source supports insertion and erase");
}

void testFlatHashMapAndSetProbeChainsAndSemantics() {
    struct CollidingHash {
        size_t operator()(int key) const noexcept {
            return static_cast<size_t>(key & 1);
        }
    };

    int values[64];
    for (int i = 0; i < 64; ++i) {
        values[i] = i;
    }

    FlatHashMap<int, int*, CollidingHash, std::equal_to<int>, 8> map;
    map.insertOrAssign(0, &values[0]);
    require(map.find(0) == &values[0] && map.size() == 1,
            "FlatHashMap supports key 0 because nullptr value is sentinel");

    for (int i = 1; i < 32; ++i) {
        int* inserted = map.emplaceIfAbsent(i, [&]() { return &values[i]; });
        require(inserted == &values[i], "emplaceIfAbsent returns newly inserted pointer");
    }

    bool factoryCalled = false;
    int* duplicate = map.emplaceIfAbsent(5, [&]() {
        factoryCalled = true;
        return &values[60];
    });
    require(duplicate == nullptr && !factoryCalled,
            "emplaceIfAbsent returns nullptr without calling factory on duplicate");

    int* existing = map.findOrEmplace(5, [&]() {
        factoryCalled = true;
        return &values[60];
    });
    require(existing == &values[5] && !factoryCalled,
            "findOrEmplace returns existing pointer without calling factory");

    int* newlyCreated = map.findOrEmplace(40, [&]() { return &values[40]; });
    require(newlyCreated == &values[40] && map.find(40) == &values[40],
            "findOrEmplace creates missing entries");

    // Heavy backward-shift deletion across colliding probe chains.
    for (int i = 0; i < 32; i += 2) {
        int* extracted = map.extract(i);
        require(extracted == &values[i], "extract returns removed value for colliding keys");
        require(map.find(i) == nullptr, "extracted key is no longer present");
    }
    for (int i = 1; i < 32; i += 2) {
        require(map.find(i) == &values[i],
                "backward-shift deletion preserves surviving colliding entries");
    }
    require(map.find(40) == &values[40],
            "backward-shift deletion preserves high-key colliding entry");

    size_t visited = 0;
    map.forEach([&](int key, int* value) {
        require(value == &values[key], "forEach visits consistent key-value pairs");
        ++visited;
    });
    require(visited == map.size(), "forEach visits every live map entry");

    FlatHashMap<int, int*, CollidingHash, std::equal_to<int>, 8> moved(std::move(map));
    require(map.empty() && moved.size() == visited,
            "FlatHashMap move transfers ownership and empties source");
    map.insertOrAssign(12, &values[12]);
    require(map.find(12) == &values[12], "Moved-from FlatHashMap remains reusable");
    moved.clearAndRelease();
    require(moved.empty() && moved.find(1) == nullptr, "clearAndRelease empties map");

    // FlatHashSet probe chain and clear retention behavior.
    FlatPointerSet<int> set;
    for (int i = 0; i < 64; ++i) {
        require(set.insert(&values[i]), "FlatPointerSet inserts distinct pointers");
        require(!set.insert(&values[i]), "FlatPointerSet rejects duplicate pointers");
    }
    for (int i = 0; i < 64; i += 3) {
        require(set.erase(&values[i]) == 1, "FlatPointerSet erases present pointers");
        require(set.erase(&values[i]) == 0, "FlatPointerSet returns 0 when erasing absent pointer");
    }
    size_t iterated = 0;
    for (int* ptr : set) {
        require(ptr != nullptr && set.contains(ptr),
                "FlatPointerSet iteration yields only live pointers");
        ++iterated;
    }
    require(iterated == set.size(), "FlatPointerSet iteration visits exact live count");
    set.clear();
    require(set.empty() && set.begin() == set.end(), "FlatPointerSet clear empties set");
    require(set.insert(&values[0]) && set.contains(&values[0]),
            "FlatPointerSet stays reusable after clear");
}

void testChunkedSlotPoolStabilityReuseAndExceptionSafety() {
    struct TrackedObject {
        int id;
        int* liveCounter;

        TrackedObject(int id, int* liveCounter, bool shouldThrow = false)
            : id(id), liveCounter(liveCounter) {
            if (shouldThrow) {
                throw std::runtime_error("intentional ctor failure");
            }
            ++(*liveCounter);
        }

        ~TrackedObject() {
            --(*liveCounter);
        }
    };

    int liveCounter = 0;
    platformator_detail::ChunkedSlotPool<TrackedObject, 2, 8> pool;

    std::vector<TrackedObject*> objects;
    objects.reserve(30);
    for (int i = 0; i < 30; ++i) {
        objects.push_back(pool.create(i, &liveCounter));
    }
    require(liveCounter == 30, "ChunkedSlotPool constructs every allocated object");
    for (int i = 0; i < 30; ++i) {
        require(objects[i]->id == i,
                "ChunkedSlotPool preserves pointer stability across block growth");
    }

    // Destroy a slot and verify LIFO reuse without allocating a new slot.
    TrackedObject* recycledAddr = objects[10];
    pool.destroy(recycledAddr);
    objects[10] = nullptr;
    require(liveCounter == 29, "destroy invokes destructor");

    // Constructor throw must roll back the popped slot onto the intrusive free list.
    bool threw = false;
    try {
        (void)pool.create(999, &liveCounter, true);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    require(threw && liveCounter == 29, "Throwing constructor leaves live object count unchanged");

    TrackedObject* reused = pool.create(1010, &liveCounter);
    require(reused == recycledAddr && reused->id == 1010 && liveCounter == 30,
            "ChunkedSlotPool rolls back failed construction and reuses the same slot");
    objects[10] = reused;

    // Move preserves pointer stability and leaves moved-from pool reusable.
    platformator_detail::ChunkedSlotPool<TrackedObject, 2, 8> movedPool(std::move(pool));
    for (int i = 0; i < 30; ++i) {
        require(objects[i]->id == (i == 10 ? 1010 : i),
                "Moving ChunkedSlotPool keeps all live pointers valid");
    }

    TrackedObject* freshFromSource = pool.create(77, &liveCounter);
    require(freshFromSource->id == 77, "Moved-from ChunkedSlotPool remains reusable");
    pool.destroy(freshFromSource);
    pool.clear();

    for (TrackedObject* obj : objects) {
        movedPool.destroy(obj);
    }
    require(liveCounter == 0, "Destroying all objects brings live counter back to zero");
    movedPool.clear();

    TrackedObject* afterClear = movedPool.create(55, &liveCounter);
    require(afterClear->id == 55 && liveCounter == 1,
            "ChunkedSlotPool remains reusable after clear()");
    movedPool.destroy(afterClear);
    movedPool.clear();
}

struct TestCase {
    const char* name;
    void (*run)();
};
}  // namespace

int main() {
    test_support::headlessEnvironment();
    platformator::Runtime runtime;

    static const TestCase testCases[] = {
        {"circle_collision_stability", testCircleCollisionStability},
        {"warm_start_feature_reuse", testWarmStartFeatureReuse},
        {"clip_segment_feature_propagation", testClipSegmentFeaturePropagation},
        {"sleeping_on_support", testSleepingOnSupport},
        {"sleeping_on_steep_slope", testSleepingOnSteepSlope},
        {"last_support_removal_wakes_body", testLastSupportRemovalWakesBody},
        {"sleeping_stack_stays_asleep", testSleepingStackStaysAsleep},
        {"sleeping_tall_stack_stays_asleep", testSleepingTallStackStaysAsleep},
        {"sleeping_wide_pile_stays_asleep", testSleepingWidePileStaysAsleep},
        {"broad_phase_pair_tracking", testBroadPhasePairTracking},
        {"grid_rejects_out_of_range_collider_positions",
         testGridRejectsOutOfRangeColliderPositions},
        {"segmented_interval_list_fast_motion_checkpoints",
         testSegmentedIntervalListFastMotionCheckpoints},
        {"segmented_interval_list_against_brute_force", testSegmentedIntervalListAgainstBruteForce},
        {"local_sort_array_full_chunk_polarity", testLocalSortArrayFullChunkPolarity},
        {"local_sort_array_split_merge_checkpoints", testLocalSortArraySplitMergeCheckpoints},
        {"segmented_interval_list_endpoint_tie_ordering",
         testSegmentedIntervalListEndpointTieOrdering},
        {"parallel_broad_and_narrow_phase_stress", testParallelBroadAndNarrowPhaseStress},
        {"segmented_interval_fast_motion_across_chunks",
         testSegmentedIntervalListFastMotionAcrossChunks},
        {"segmented_interval_merges_underfull_chunks",
         testSegmentedIntervalListMergesUnderfullChunks},
        {"flat_id_map_moves_leave_source_reusable", testFlatIdMapMovesLeaveSourceReusable},
        {"flat_hash_map_and_set_probe_chains_and_semantics",
         testFlatHashMapAndSetProbeChainsAndSemantics},
        {"chunked_slot_pool_stability_reuse_and_exception_safety",
         testChunkedSlotPoolStabilityReuseAndExceptionSafety},
        {"scene_loading", testSceneLoading},
        {"scene_saving_round_trip", testSceneSavingRoundTrip},
        {"restitution_bounce", testRestitutionBounce},
        {"kinematic_body_semantics", testKinematicBodySemantics},
        {"animator_component_playback", testAnimatorComponentPlayback},
        {"animator_advanced_playback", testAnimatorAdvancedPlayback},
        {"animationclip_file_round_trip", testAnimationClipFileRoundTrip},
        {"audio_component_controls", testAudioComponentControls},
        {"path_manager_canonicalization_and_missing_asset",
         testPathManagerCanonicalizationAndMissingAsset},
        {"path_manager_lookup_does_not_depend_on_current_working_directory",
         testPathManagerLookupDoesNotDependOnCurrentWorkingDirectory},
        {"scene_lookup_does_not_depend_on_current_working_directory",
         testSceneLookupDoesNotDependOnCurrentWorkingDirectory},
        {"scene_lookup_uses_configured_root_for_benchmark_scenes",
         testSceneLookupUsesConfiguredRootForBenchmarkScenes},
        {"rotated_box_support_edge_selection", testRotatedBoxSupportEdgeSelection},
        {"parent_child_relative_movement", testParentChildRelativeMovement},
        {"collider_offset_affects_geometry", testColliderOffsetAffectsGeometry},
    };

    size_t failureCount = 0;
    for (const TestCase& testCase : testCases) {
        try {
            testCase.run();
            std::cout << "[PASS] " << testCase.name << '\n';
        } catch (const std::exception& exception) {
            ++failureCount;
            std::cerr << "[FAIL] " << testCase.name << ": " << exception.what() << '\n';
        }
    }

    if (failureCount != 0) {
        std::cerr << failureCount << " regression test(s) failed.\n";
        return 1;
    }

    std::cout << "All Platformator regression tests passed.\n";
    return 0;
}
