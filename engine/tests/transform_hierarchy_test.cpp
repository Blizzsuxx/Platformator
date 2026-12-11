#include <oneapi/tbb/global_control.h>
#include <platformator/boxcollider.h>
#include <platformator/camera.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>
#include <platformator/sprite.h>

#include <cmath>
#include <iostream>
#include <limits>

#include "runtime_work_probe.h"
#include "test_support.h"

using namespace test_support;

namespace {
struct Contacts : test_support::Behavior {
    explicit Contacts(int& enters) : enters(enters) {}

    void onCollisionEnter(const Collision*, Collider*, double) override {
        ++enters;
    }

    int& enters;
};

void parentMotion(bool childFirst) {
    int enters = 0;
    platformator::Runtime runtime(physicsOnly());
    auto* first = runtime.createGameObject();
    auto* second = runtime.createGameObject();
    auto* parent = childFirst ? second : first;
    auto* child = childFirst ? first : second;
    child->addComponent<BoxCollider>(10, 10)->addComponent<ScriptComponent>();
    child->getComponent<ScriptComponent>()->addBehavior(new Contacts(enters));
    parent->addChild(child);
    runtime.createGameObject()->setPosition({1000, 0})->addComponent<BoxCollider>(10, 10);
    runtime.simulateFrame(dt);
    parent->setPosition({1000, 0});
    require(child->getPosition() == Eigen::Vector2f(1000, 0),
            "Main-thread reads must see parent edits immediately");
    runtime.simulateFrame(dt);
    require(enters == 1, "Parent-only movement must automatically refresh a collider-only child");
    auto* newParent = runtime.createGameObject()->setPosition({500, 0});
    newParent->addChild(child);
    require(child->getPosition() == Eigen::Vector2f(1000, 0),
            "Dirty reparent preserves world translation");
    newParent->setPosition({700, 0});
    require(child->getPosition() == Eigen::Vector2f(1200, 0),
            "Reparented reads use the new ancestor");
    runtime.simulateFrame(dt);
    require(child->getComponent<BoxCollider>()->getGridCellRange().minX > 0,
            "Reparented geometry must publish automatically");
}

std::pair<float, float> integratedHierarchy(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* parent =
        runtime.createGameObject()->setPosition({10, 0})->addComponent<Rigidbody>(KINEMATIC, false);
    auto* child = runtime.createGameObject()
                      ->setPosition({30, 0})
                      ->addComponent<Rigidbody>(KINEMATIC, false)
                      ->addComponent<BoxCollider>(5, 5);
    parent->addChild(child);
    parent->getComponent<Rigidbody>()->setVelocity({12, 0});
    child->getComponent<Rigidbody>()->setVelocity({24, 0});
    auto* leaf = runtime.createGameObject()->setPosition({35, 0})->addComponent<BoxCollider>(2, 2);
    child->addChild(leaf);
    // Fill the movement batch so the multi-worker run integrates the hierarchy in parallel.
    for (int i = 0; i < 256; ++i) {
        runtime.createGameObject()
            ->addComponent<Rigidbody>(KINEMATIC, false)
            ->getComponent<Rigidbody>()
            ->setVelocity({12, 0});
    }
    runtime.simulateFrame(dt);
    require(std::abs(child->getX() - 30.3f) < 0.002f && std::abs(leaf->getX() - 35.3f) < 0.002f,
            "One synchronized batch publishes parent and child motion together");
    for (int i = 0; i < 119; ++i) {
        runtime.simulateFrame(dt);
    }
    require(std::abs(child->getX() - 66) < 0.002f && std::abs(leaf->getX() - 71) < 0.002f,
            "Parent/child workers integrate their own local motion without overwriting ancestor "
            "translation");
    return {child->getX(), leaf->getX()};
}

void immediateHierarchy() {
    platformator::Runtime runtime(physicsOnly());
    auto* root = runtime.createGameObject()->setPosition({10, 4});
    auto* middle = runtime.createGameObject()->setPosition({20, 7});
    auto* leaf = runtime.createGameObject()->setPosition({25, 9});
    root->addChild(middle);
    middle->addChild(leaf);
    root->setPosition({30, 4});
    require(leaf->getPosition() == Eigen::Vector2f(45, 9),
            "Nested reads reflect unsynchronized ancestor edits");
    for (int read = 0; read < 64; ++read) {
        require(leaf->getPosition() == Eigen::Vector2f(45, 9),
                "Repeated reads preserve the current nested position");
    }
    middle->setPosition({40, 8});
    require(leaf->getPosition() == Eigen::Vector2f(45, 10),
            "Nested reads reflect unsynchronized local edits");
    require(root->removeChild(middle), "Detach succeeds");
    root->setPosition({50, 4});
    require(leaf->getPosition() == Eigen::Vector2f(45, 10),
            "Detached descendants retain their positions");
    root->addChild(middle);
    root->setPosition({55, 4});
    require(leaf->getPosition() == Eigen::Vector2f(50, 10),
            "Reparented descendants follow their new ancestor");
}

void coalescedHierarchyMoves() {
    platformator::Runtime runtime(physicsOnly());
    auto* root = runtime.createGameObject();
    auto* leaf = root;
    constexpr int depth = 64;
    for (int i = 0; i < depth; ++i) {
        auto* node = runtime.createGameObject();
        leaf->addChild(node);
        node->setLocalPosition({1, 0});
        leaf = node;
    }
    runtime.simulateFrame(dt);
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        platformator_test::work.worldPositionDirtyVisits = 0;
        root->setPosition({1, 0});
        require(platformator_test::work.worldPositionDirtyVisits == depth + 1,
                "The first move dirties the entire hierarchy");
        constexpr int moves = 32;
        for (int i = 2; i <= moves + 1; ++i) {
            root->setPosition({static_cast<float>(i), 0});
        }
        require(platformator_test::work.worldPositionDirtyVisits == depth + 1 + moves,
                "Repeated moves only visit the already-dirty root");
        require(root->getX() == moves + 1 && leaf->getX() == depth + moves + 1,
                "Root and deep descendant reads reflect the latest edit before synchronization");
    });
}

void earlyReadPreservesCommitNotifications() {
    RuntimeOptions options;
    options.windowSettings.width = 160;
    options.windowSettings.height = 120;
    platformator::Runtime runtime(options);
    runtime.createGameObject()->addComponent<Camera>(160.f, 120.f);
    auto* parent = runtime.createGameObject();
    auto* child = runtime.createGameObject()
                      ->setPosition({20, 20})
                      ->addComponent<BoxCollider>(8, 8)
                      ->addComponent<Sprite>(runtime.loadTexture("assets/wall.png"), 8.f, 8.f);
    parent->addChild(child);
    auto* collider = child->getComponent<BoxCollider>();
    runtime.simulateAndRenderFrame(dt);
    platformator_test::work.renderSubmittedSprites = 0;
    runtime.simulateAndRenderFrame(dt);
    require(platformator_test::work.renderSubmittedSprites == 1,
            "The sprite starts in the cached visible selection");

    platformator_test::work.renderSubmittedSprites = 0;
    runtime.simulateAndRenderFrameWithCustomCallback(dt, [&](double) {
        parent->setPosition({500, 0});
        require(child->getPosition() == Eigen::Vector2f(520, 20) &&
                    collider->getCachedWorldPosition() == Eigen::Vector2f(20, 20),
                "An immediate child read precedes collider publication");
    });
    require(collider->getCachedWorldPosition() == Eigen::Vector2f(520, 20) &&
                platformator_test::work.renderSubmittedSprites == 0,
            "Commit updates the collider and invalidates the cached sprite selection after a read");
}

void validateDescendantPositions() {
    platformator::Runtime runtime(physicsOnly());
    constexpr float maximum = std::numeric_limits<float>::max();
    const float halfUlp = std::ldexp(1.0f, 103);
    auto* root = runtime.createGameObject();
    auto* sibling = runtime.createGameObject();
    auto* child = runtime.createGameObject();
    root->addChild(sibling);
    root->addChild(child);
    root->setPosition({-maximum, 0});
    root->setPosition({maximum, 0});
    require(child->getX() == maximum,
            "A finite descendant move across the float range must succeed");

    root->setPosition({maximum - 2 * halfUlp, 0});
    child->setLocalPosition({halfUlp, 0});
    const auto priorRoot = root->getPosition();
    const auto priorChild = child->getPosition();
    bool rejected = false;
    try {
        root->setPosition({maximum, 0});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected && root->getPosition() == priorRoot && child->getPosition() == priorChild &&
                sibling->getPosition() == priorRoot,
            "Overflow in a descendant must reject the entire edit before publication");
    runtime.simulateFrame(dt);
    require(root->getPosition() == priorRoot && child->getPosition() == priorChild,
            "Later synchronization must preserve the last valid hierarchy");
    root->setPosition({maximum - 4 * halfUlp, 0});
    require(sibling->getX() == root->getX() && child->getX() == maximum - 3 * halfUlp,
            "A valid edit after rejection must use only the new descendant positions");
}

void hierarchyReadsUsePublishedAdditionOrder() {
    platformator::Runtime runtime(physicsOnly());
    auto* root = runtime.createGameObject();
    auto* middle = runtime.createGameObject();
    auto* leaf = runtime.createGameObject();
    root->addChild(middle);
    middle->addChild(leaf);
    root->setLocalPosition({100000000.0f, 0});
    middle->setLocalPosition({-100000000.0f, 0});
    leaf->setLocalPosition({10, 0})->addComponent<BoxCollider>(2, 2);
    runtime.simulateFrame(dt);
    require(
        leaf->getX() == 10.0f &&
            leaf->getComponent<Collider>()->getCachedWorldPosition().x() == leaf->getX(),
        "A hierarchy read must use the same floating-point addition order as collider publication");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        parentMotion(false);
        parentMotion(true);
        require(integratedHierarchy(1) == integratedHierarchy(6),
                "Hierarchy integration is identical with one and six workers");
        immediateHierarchy();
        coalescedHierarchyMoves();
        earlyReadPreservesCommitNotifications();
        validateDescendantPositions();
        hierarchyReadsUsePublishedAdditionOrder();
        std::cout << "[PASS] hierarchy transforms\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
