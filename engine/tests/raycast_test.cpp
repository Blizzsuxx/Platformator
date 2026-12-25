#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/parallel_for.h>
#include <platformator/behavior.h>
#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/collisiontypes.h>
#include <platformator/gameobject.h>
#include <platformator/rigidbody.h>
#include <platformator/runtime.h>
#include <platformator/scriptcomponent.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <numbers>
#include <stdexcept>
#include <vector>

#include "core/constants.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "runtime_work_probe.h"
#include "test_support.h"

namespace {
bool gCountAllocations = false;
std::size_t gAllocationCount = 0;
}  // namespace

void* operator new(std::size_t size) {
    if (gCountAllocations) {
        ++gAllocationCount;
    }
    if (void* ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc();
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

using namespace test_support;

namespace {
bool nearFloat(float actual, float expected, float eps = 1e-4f) {
    return std::abs(actual - expected) <= eps;
}

bool nearVec(const Eigen::Vector2f& actual, const Eigen::Vector2f& expected, float eps = 1e-4f) {
    return nearFloat(actual.x(), expected.x(), eps) && nearFloat(actual.y(), expected.y(), eps);
}

void requireThrowsInvalidArg(const auto& fn, const std::string& message) {
    bool threw = false;
    try {
        fn();
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw, message);
}

void testAabbRotatedScaledOffsetBoxesAndCircles() {
    platformator::Runtime runtime(physicsOnly());

    // 1. Axis-aligned box centered at (50, 10) with width=20, height=10 -> x in [40, 60], y in [5,
    // 15].
    GameObject* aabbObj = runtime.createGameObject()->setName("AABB");
    aabbObj->setPosition({50.0f, 10.0f});
    aabbObj->addComponent<BoxCollider>(20.0f, 10.0f);
    Collider* aabbCollider = aabbObj->getComponent<Collider>();

    // Non-unit direction {4.0f, 0.0f} must normalize while keeping maxDistance in world units.
    platformator::RaycastHit hit;
    require(runtime.raycast({10.0f, 10.0f}, {4.0f, 0.0f}, 35.0f, hit),
            "Ray should reach x=40 within maxDistance 35 from x=10");
    require(hit.collider == aabbCollider && hit.gameObject == aabbObj,
            "RaycastHit must identify hit collider and GameObject");
    require(nearVec(hit.point, {40.0f, 10.0f}) && nearVec(hit.normal, {-1.0f, 0.0f}) &&
                nearFloat(hit.distance, 30.0f) && nearFloat(hit.fraction, 30.0f / 35.0f),
            "AABB hit distance, fraction, point, and outward normal must match exact geometry");

    // Miss when maxDistance ends just short of the surface.
    hit.distance = 999.0f;
    require(!runtime.raycast({10.0f, 10.0f}, {1.0f, 0.0f}, 29.9f, hit),
            "Ray stopping short at 39.9 must miss box starting at x=40");
    require(hit.distance == 999.0f, "Failed outHit raycast must leave caller outHit untouched");

    // 2. Rotated + scaled + offset BoxCollider:
    // Local offset (2, 0), base (10, 4), scale (2, 1.5) -> scaled offset (4, 0), world extents (20,
    // 6) -> halfW=10, halfH=3. Rotated by 90 deg (pi/2): center moves to (200 + 0, 100 + 4) = (200,
    // 104), local +X aligns with world +Y, local +Y aligns with world -X. World AABB becomes x in
    // [197, 203], y in [94, 114].
    GameObject* rotObj = runtime.createGameObject()->setName("RotScaledBox");
    rotObj->setPosition({200.0f, 100.0f});
    rotObj->setRotation(std::numbers::pi_v<float> * 0.5f);
    rotObj->setScale({2.0f, 1.5f});
    rotObj->addComponent<BoxCollider>(10.0f, 4.0f);
    rotObj->getComponent<Collider>()->setOffset({2.0f, 0.0f});
    runtime.simulateFrame(dt);

    auto rotHit = runtime.raycast({190.0f, 104.0f}, {1.0f, 0.0f}, 50.0f);
    require(rotHit.has_value(), "Rotated, scaled, offset box should be hit along +X");
    require(nearVec(rotHit->point, {197.0f, 104.0f}) && nearVec(rotHit->normal, {-1.0f, 0.0f}) &&
                nearFloat(rotHit->distance, 7.0f),
            "Rotated+scaled+offset box hit point/normal/distance must reflect exact OBB");

    // 3. 45-degree rotated square box centered at (0, 200), size 20x20 -> vertex at (0, 200 -
    // 10*sqrt(2)).
    GameObject* diagObj = runtime.createGameObject()->setName("DiagBox");
    diagObj->setPosition({0.0f, 200.0f});
    diagObj->setRotation(std::numbers::pi_v<float> * 0.25f);
    diagObj->addComponent<BoxCollider>(20.0f, 20.0f);
    // Cast along (-1, -1) normalized from (20, 220) onto upper-right rotated face at distance =
    // 20*sqrt(2) - 10
    const Eigen::Vector2f diagDir = Eigen::Vector2f{-1.0f, -1.0f}.normalized();
    auto diagHit = runtime.raycast({20.0f, 220.0f}, diagDir, 100.0f);
    require(diagHit.has_value(), "45-degree box must be hit along diagonal normal");
    const float expectedDist = 20.0f * std::sqrt(2.0f) - 10.0f;
    const Eigen::Vector2f expectedNormal = Eigen::Vector2f{1.0f, 1.0f}.normalized();
    require(nearFloat(diagHit->distance, expectedDist) && nearVec(diagHit->normal, expectedNormal),
            "45-degree OBB hit distance and rotated normal must match within 1e-4");

    // 4. Scaled & offset CircleCollider:
    // Collider::getWorldPosition() applies position + rotated offset (without scaling offset):
    // position (300, 50) + offset (3, -1) = (303, 49); scale (2, 2), radius 5 -> world radius 10.
    // Ray from (303, 20) downward (+Y) hits top of circle at (303, 39), distance = 19.
    GameObject* circleObj = runtime.createGameObject()->setName("ScaledCircle");
    circleObj->setPosition({300.0f, 50.0f});
    circleObj->setScale({2.0f, 2.0f});
    circleObj->addComponent<CircleCollider>(5.0f);
    circleObj->getComponent<Collider>()->setOffset({3.0f, -1.0f});
    runtime.simulateFrame(dt);

    auto circleHit = runtime.raycast({303.0f, 20.0f}, {0.0f, 1.0f}, 50.0f);
    require(circleHit.has_value(), "Scaled/offset circle must be hit");
    require(nearVec(circleHit->point, {303.0f, 39.0f}) &&
                nearVec(circleHit->normal, {0.0f, -1.0f}) && nearFloat(circleHit->distance, 19.0f),
            "Scaled/offset circle hit point, normal, and distance must match exact sphere math");

    // Tangential miss just outside circle radius
    require(!runtime.raycast({313.05f, 20.0f}, {0.0f, 1.0f}, 60.0f).has_value(),
            "Ray outside circle radius must miss");
    // Ray pointing away from circle
    require(!runtime.raycast({303.0f, 20.0f}, {0.0f, -1.0f}, 100.0f).has_value(),
            "Ray pointing away from circle must miss");
}

void testImmediateTransformsMasksTriggersAndLifecycle() {
    platformator::Runtime runtime(physicsOnly());

    GameObject* parent = runtime.createGameObject()->setName("Parent");
    parent->setPosition({0.0f, 0.0f});
    GameObject* child = runtime.createGameObject()->setName("Child");
    parent->addChild(child);
    child->setPosition({10.0f, 0.0f});
    child->addComponent<CircleCollider>(5.0f);
    Collider* childCol = child->getComponent<Collider>();
    childCol->setCollisionGroup(0b0010ULL);

    // Move parent and step simulation so physics world Grid+AABB reflects world position (110, 0).
    parent->setPosition({100.0f, 0.0f});
    runtime.simulateFrame(dt);
    require(!runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 50.0f).has_value(),
            "Pre-move local position must not leave phantom hit after syncing parent move");
    auto movedHit = runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f);
    require(movedHit.has_value() && nearVec(movedHit->point, {105.0f, 0.0f}),
            "Raycast must observe synchronized parent->child world position");

    // Collision group bitmask filtering
    require(!runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f, 0b0100ULL).has_value(),
            "Non-matching collisionMask must exclude collider");
    require(runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f, 0b0010ULL).has_value(),
            "Matching collisionMask bit must include collider");
    require(!runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f, 0ULL).has_value(),
            "Zero collisionMask must hit nothing");

    // Trigger filtering
    childCol->setIsTrigger(true);
    require(!runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f, ~uint64_t{0}, false).has_value(),
            "Trigger collider must be ignored when includeTriggers == false");
    require(runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f, ~uint64_t{0}, true).has_value(),
            "Trigger collider must be included when includeTriggers == true");
    childCol->setIsTrigger(false);

    // Inactive GameObject filtering
    child->setActive(false);
    require(!runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f).has_value(),
            "Inactive GameObject collider must be excluded");
    child->setActive(true);
    require(runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f).has_value(),
            "Reactivated GameObject collider must resume hitting");

    // Destroyed GameObject filtering
    runtime.destroyGameObject(child);
    require(!runtime.raycast({95.0f, 0.0f}, {1.0f, 0.0f}, 30.0f).has_value(),
            "Destroyed / marked-for-deletion GameObject must be excluded immediately");
}

void testInsideOriginTieBreakAndRaycastAll() {
    platformator::Runtime runtime(physicsOnly());

    // Box centered at (0, 0) size 20x20 (x,y in [-10, 10])
    GameObject* insideBox = runtime.createGameObject()->setName("InsideBox");
    insideBox->addComponent<BoxCollider>(20.0f, 20.0f);

    // Origin strictly inside box & maxDistance == 0.0f -> distance=0, fraction=0, point=origin,
    // normal=-dir
    const Eigen::Vector2f dir{3.0f, 4.0f};
    const Eigen::Vector2f expectedNormal = -dir.normalized();
    auto insideHit = runtime.raycast({2.0f, -3.0f}, dir, 0.0f);
    require(insideHit.has_value(), "Inside origin must hit even when maxDistance == 0");
    require(
        nearFloat(insideHit->distance, 0.0f) && nearFloat(insideHit->fraction, 0.0f) &&
            nearVec(insideHit->point, {2.0f, -3.0f}) && nearVec(insideHit->normal, expectedNormal),
        "Inside-origin hit must set distance=0, fraction=0, point=origin, normal=-normalizedDir");

    // Boundary origin on box edge (10, 0)
    auto edgeHit = runtime.raycast({10.0f, 0.0f}, {1.0f, 0.0f}, 5.0f);
    require(edgeHit.has_value() && nearFloat(edgeHit->distance, 0.0f) &&
                nearVec(edgeHit->point, {10.0f, 0.0f}) && nearVec(edgeHit->normal, {-1.0f, 0.0f}),
            "Boundary-origin hit must set distance=0, point=origin, normal=-normalizedDir");

    // Equal-distance tie-breaking: reorder colliderComponents via swap-and-pop so the higher-ID
    // collider is visited before the lower-ID collider, proving tie-break uses collider->getId()
    // rather than list order.
    GameObject* slotDummy = runtime.createGameObject()->setName("SlotDummy");
    slotDummy->setPosition({500.0f, 500.0f});
    slotDummy->addComponent<BoxCollider>(10.0f, 10.0f);

    GameObject* tieLow = runtime.createGameObject()->setName("TieLow");
    tieLow->setPosition({100.0f, 0.0f});
    tieLow->addComponent<BoxCollider>(20.0f, 20.0f);
    Collider* colLow = tieLow->getComponent<Collider>();

    GameObject* tieHigh = runtime.createGameObject()->setName("TieHigh");
    tieHigh->setPosition({100.0f, 0.0f});
    tieHigh->addComponent<BoxCollider>(20.0f, 20.0f);
    Collider* colHigh = tieHigh->getComponent<Collider>();
    require(colLow->getId() < colHigh->getId(), "Sequential colliders must receive ascending IDs");

    runtime.destroyGameObject(slotDummy);
    runtime.simulateFrame(dt);

    // Further circle at (150, 0) radius 5 -> front face at x=145
    GameObject* farCircle = runtime.createGameObject()->setName("FarCircle");
    farCircle->setPosition({150.0f, 0.0f});
    farCircle->addComponent<CircleCollider>(5.0f);
    Collider* colFar = farCircle->getComponent<Collider>();

    auto closestTie = runtime.raycast({50.0f, 0.0f}, {1.0f, 0.0f}, 120.0f);
    require(closestTie.has_value() && closestTie->collider == colLow &&
                nearFloat(closestTie->distance, 40.0f),
            "Equal-distance tie in raycast must pick lower collider->getId() deterministically");

    const auto allHits = runtime.raycastAll({50.0f, 0.0f}, {1.0f, 0.0f}, 120.0f);
    require(allHits.size() == 3,
            "raycastAll must return all 3 intersecting colliders along the ray");
    require(allHits[0].collider == colLow && allHits[1].collider == colHigh &&
                allHits[2].collider == colFar,
            "raycastAll must sort by (distance, collider->getId()) ascending");
    require(nearFloat(allHits[0].distance, 40.0f) && nearFloat(allHits[1].distance, 40.0f) &&
                nearFloat(allHits[2].distance, 95.0f) &&
                nearFloat(allHits[2].fraction, 95.0f / 120.0f),
            "raycastAll hit distances and fractions must be exact");
}

void testInvalidArgumentsAndZeroAllocations() {
    platformator::Runtime runtime(physicsOnly());

    GameObject* boxObj = runtime.createGameObject()->setName("AllocBox");
    boxObj->setPosition({40.0f, 0.0f});
    boxObj->addComponent<BoxCollider>(10.0f, 10.0f);

    GameObject* circleObj = runtime.createGameObject()->setName("AllocCircle");
    circleObj->setPosition({80.0f, 20.0f});
    circleObj->addComponent<CircleCollider>(6.0f);

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    requireThrowsInvalidArg([&] { (void)runtime.raycast({nan, 0.0f}, {1.0f, 0.0f}, 10.0f); },
                            "NaN origin must throw invalid_argument");
    requireThrowsInvalidArg([&] { (void)runtime.raycast({0.0f, 0.0f}, {inf, 0.0f}, 10.0f); },
                            "Inf direction must throw invalid_argument");
    requireThrowsInvalidArg([&] { (void)runtime.raycast({0.0f, 0.0f}, {0.0f, 0.0f}, 10.0f); },
                            "Zero direction must throw invalid_argument");
    requireThrowsInvalidArg([&] { (void)runtime.raycast({0.0f, 0.0f}, {1e-7f, 0.0f}, 10.0f); },
                            "Sub-epsilon direction must throw invalid_argument");
    requireThrowsInvalidArg([&] { (void)runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, -0.1f); },
                            "Negative maxDistance must throw invalid_argument");
    requireThrowsInvalidArg([&] { (void)runtime.raycastAll({0.0f, 0.0f}, {1.0f, 0.0f}, inf); },
                            "Infinite maxDistance in raycastAll must throw invalid_argument");

    platformator::RaycastHit outHit;
    gAllocationCount = 0;
    gCountAllocations = true;
    const bool hitTrue = runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 100.0f, outHit);
    const bool hitMiss = runtime.raycast({0.0f, 500.0f}, {1.0f, 0.0f}, 100.0f, outHit);
    const auto optHit = runtime.raycast({80.0f, 0.0f}, {0.0f, 1.0f}, 100.0f);
    const auto optMiss = runtime.raycast({0.0f, 0.0f}, {-1.0f, 0.0f}, 100.0f);
    gCountAllocations = false;

    require(hitTrue && !hitMiss && optHit.has_value() && !optMiss.has_value(),
            "Zero-alloc raycast verification hits/misses must match expected state");
    require(gAllocationCount == 0,
            "Runtime::raycast must perform zero heap allocations across hits and misses");
}

void testLargeDirectionNormalization() {
    platformator::Runtime runtime(physicsOnly());

    GameObject* boxObj = runtime.createGameObject()->setName("NormBox");
    boxObj->setPosition({100.0f, 0.0f});
    boxObj->addComponent<BoxCollider>(20.0f, 20.0f);

    GameObject* circleObj = runtime.createGameObject()->setName("NormCircle");
    circleObj->setPosition({160.0f, 0.0f});
    circleObj->addComponent<CircleCollider>(10.0f);

    const auto unitHit = runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 200.0f);
    const auto hugeHit = runtime.raycast({0.0f, 0.0f}, {1e30f, 0.0f}, 200.0f);
    require(unitHit.has_value() && hugeHit.has_value(),
            "Huge finite direction (1e30, 0) must not overflow normalization");
    require(
        hugeHit->collider == unitHit->collider && nearFloat(hugeHit->distance, unitHit->distance) &&
            nearVec(hugeHit->point, unitHit->point) && nearVec(hugeHit->normal, unitHit->normal),
        "Huge direction and unit direction must produce identical closest-hit results");

    const auto unitAll = runtime.raycastAll({0.0f, 0.0f}, {1.0f, 0.0f}, 200.0f);
    const auto hugeAll = runtime.raycastAll({0.0f, 0.0f}, {1e30f, 0.0f}, 200.0f);
    require(unitAll.size() == 2 && hugeAll.size() == 2 &&
                hugeAll[0].collider == unitAll[0].collider &&
                hugeAll[1].collider == unitAll[1].collider &&
                nearFloat(hugeAll[1].distance, unitAll[1].distance),
            "Huge direction and unit direction must produce identical raycastAll hits");

    const auto unitInside = runtime.raycast({100.0f, 0.0f}, {1.0f, 0.0f}, 20.0f);
    const auto hugeInside = runtime.raycast({100.0f, 0.0f}, {1e30f, 0.0f}, 20.0f);
    require(unitInside.has_value() && hugeInside.has_value() &&
                nearFloat(hugeInside->distance, 0.0f) &&
                nearVec(hugeInside->normal, unitInside->normal),
            "Inside-origin normal must match between unit and huge finite direction");
}

void testDistantCirclePrecisionAndNearParallelSlab() {
    platformator::Runtime runtime(physicsOnly());

    // Radius-1 circle 8192 units away along +X
    GameObject* farCircle = runtime.createGameObject()->setName("FarCircle8192");
    farCircle->setPosition({8192.0f, 0.0f});
    farCircle->addComponent<CircleCollider>(1.0f);

    const auto hit = runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 9000.0f);
    require(hit.has_value(), "Radius-1 circle at distance 8192 must hit");
    require(nearFloat(hit->distance, 8191.0f, 1e-3f) &&
                nearVec(hit->point, {8191.0f, 0.0f}, 1e-3f) &&
                nearVec(hit->normal, {-1.0f, 0.0f}, 1e-4f),
            "Distant circle entry distance, point, and unit normal must remain accurate");

    const auto miss = runtime.raycast({0.0f, 1.05f}, {1.0f, 0.0f}, 9000.0f);
    require(!miss.has_value(),
            "Ray at y=1.05 past radius-1 circle at y=0, x=8192 must miss cleanly");

    // Near-parallel OBB slab entry check (Box 20x20 centered at (50, 0) -> y in [-10, 10])
    GameObject* slabBox = runtime.createGameObject()->setName("NearParallelBox");
    slabBox->setPosition({50.0f, 0.0f});
    slabBox->addComponent<BoxCollider>(20.0f, 20.0f);

    const auto tinyInsideHit = runtime.raycast({0.0f, 9.5f}, {1.0f, 1e-9f}, 100.0f);
    require(tinyInsideHit.has_value() &&
                tinyInsideHit->collider == slabBox->getComponent<Collider>() &&
                nearFloat(tinyInsideHit->distance, 40.0f, 1e-3f),
            "Box raycast with tiny non-zero Y (1e-9f) starting inside Y slab must hit X entry");

    // Origin just above y=+10 slab with downward 1e-7f slope enters y <= 10 at t = 10 <= 40,
    // hitting left face!
    const auto tinyEnterHit = runtime.raycast({0.0f, 10.0f + 1e-6f}, {1.0f, -1e-7f}, 100.0f);
    require(tinyEnterHit.has_value() &&
                tinyEnterHit->collider == slabBox->getComponent<Collider>() &&
                nearFloat(tinyEnterHit->distance, 40.0f, 1e-3f),
            "Non-zero near-parallel ray component (-1e-7f) entering slab within segment must hit");

    // Origin above y=+10 slab right above box X span [40, 60] entering Y face via tiny slope -1e-6f
    // at t=5
    const auto topSlabEnter = runtime.raycast({40.5f, 10.0f + 5e-6f}, {1.0f, -1e-6f}, 100.0f);
    require(
        !topSlabEnter.has_value() || topSlabEnter->collider == slabBox->getComponent<Collider>(),
        "Valid entry guard");
    require(topSlabEnter.has_value() && nearVec(topSlabEnter->normal, {0.0f, 1.0f}, 1e-3f),
            "Tiny negative Y component (-1e-6f) entering top box face within segment must hit top "
            "face");
}

void testBoundedSpatialTraversalAndSameFrameMovement() {
    platformator::Runtime runtime(physicsOnly());

    std::vector<GameObject*> objects;
    objects.reserve(400);
    for (int gy = 0; gy < 16; ++gy) {
        for (int gx = 0; gx < 25; ++gx) {
            GameObject* obj = runtime.createGameObject();
            obj->setPosition({static_cast<float>(gx) * 250.0f + 100.0f,
                              static_cast<float>(gy) * 250.0f + 100.0f});
            obj->addComponent<BoxCollider>(16.0f, 16.0f);
            objects.push_back(obj);
        }
    }
    runtime.simulateFrame(dt);

#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work = {};
#endif
    platformator::RaycastHit shortHit;
    gAllocationCount = 0;
    gCountAllocations = true;
    const bool ok = runtime.raycast({50.0f, 100.0f}, {1.0f, 0.0f}, 150.0f, shortHit);
    gCountAllocations = false;

    require(ok && nearFloat(shortHit.distance, 42.0f),
            "Bounded spatial raycast must hit first cell box cleanly");
    require(gAllocationCount == 0, "Bounded spatial raycast must allocate zero heap memory");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.raycastCandidateVisits > 0 &&
                platformator_test::work.raycastCandidateVisits < 25,
            "Bounded spatial traversal must skip distant colliders (visits=" +
                std::to_string(platformator_test::work.raycastCandidateVisits) + " out of 400)");
#endif

    // Movement of a distant synced collider followed by physics sync:
    GameObject* distantObj = objects.back();
    const Eigen::Vector2f oldPos = distantObj->getLocalPosition();
    distantObj->setPosition({70.0f, 100.0f});
    runtime.simulateFrame(dt);

    require(!runtime.raycast({oldPos.x() - 30.0f, oldPos.y()}, {1.0f, 0.0f}, 60.0f).has_value(),
            "Moved collider must not produce a stale phantom hit at its previous cell");
    const auto movedHit = runtime.raycast({50.0f, 100.0f}, {1.0f, 0.0f}, 150.0f);
    require(movedHit.has_value() && movedHit->gameObject == distantObj &&
                nearFloat(movedHit->distance, 12.0f),
            "Bounded traversal must find collider at its new synced position");
}

void testConcurrentRaycastsAfterBoundaryRemoval() {
    struct RetireBoundary : test_support::Behavior {
        void update(double) override {
            getGameObject()->destroy();
        }
    };

    platformator::Runtime runtime(physicsOnly());
    auto* target = runtime.createGameObject()->addComponent<BoxCollider>(10, 10);
    auto* boundary =
        runtime.createGameObject()->setPosition({100000, 0})->addComponent<BoxCollider>(10, 10);
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    // Retain a reference so checking publication cannot itself refresh a lazy cache.
    const auto& bounds = grid.getActiveCellBounds();
    const int initialMax = bounds.maxX;
    const auto check = [&] {
        tbb::parallel_for(size_t{0}, size_t{256}, [&](size_t i) {
            const Eigen::Vector2f origin{-50, float(i % 9) - 4};
            const auto hit = runtime.raycast(origin, {1, 0}, 100);
            const auto all = runtime.raycastAll(origin, {1, 0}, 100);
            require(hit && hit->gameObject == target && nearFloat(hit->distance, 45) &&
                        all.size() == 1 && all.front().gameObject == target,
                    "Concurrent first queries must see the surviving collider");
        });
    };
    boundary->setPosition({10000, 0});
    runtime.simulateFrame(dt);
    require(bounds.maxX < initialMax, "Movement must publish the smaller grid before any query");
    check();

    boundary->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
        new RetireBoundary);
    runtime.simulateFrame(dt);
    require(bounds == target->getComponent<Collider>()->getGridCellRange(),
            "Update retirement must publish the smaller grid before any query");
    check();
}

void testConcurrentRaycastsAndZeroPositionWrites() {
    platformator::Runtime runtime(physicsOnly());

    for (int i = 0; i < 120; ++i) {
        GameObject* obj = runtime.createGameObject();
        obj->setPosition(
            {static_cast<float>(i % 20) * 120.0f, static_cast<float>(i / 20) * 120.0f});
        if (i % 2 == 0) {
            obj->addComponent<BoxCollider>(18.0f, 18.0f);
        } else {
            obj->addComponent<CircleCollider>(9.0f);
        }
    }
    runtime.simulateFrame(dt);

    struct QuerySpec {
        Eigen::Vector2f origin;
        Eigen::Vector2f dir;
        float maxDist;
    };

    constexpr std::size_t kQueries = 256;
    std::vector<QuerySpec> queries(kQueries);
    for (std::size_t q = 0; q < kQueries; ++q) {
        const float angle = static_cast<float>(q) * 0.137f;
        queries[q] = {Eigen::Vector2f{static_cast<float>((q * 53) % 2000),
                                      static_cast<float>((q * 29) % 700)},
                      Eigen::Vector2f{std::cos(angle), std::sin(angle)}, 500.0f};
    }

    std::vector<std::optional<platformator::RaycastHit>> serialSingle(kQueries);
    std::vector<std::vector<platformator::RaycastHit>> serialAll(kQueries);
    for (std::size_t q = 0; q < kQueries; ++q) {
        serialSingle[q] = runtime.raycast(queries[q].origin, queries[q].dir, queries[q].maxDist);
        serialAll[q] = runtime.raycastAll(queries[q].origin, queries[q].dir, queries[q].maxDist);
    }

#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work = {};
#endif
    std::vector<std::optional<platformator::RaycastHit>> parallelSingle(kQueries);
    std::vector<std::vector<platformator::RaycastHit>> parallelAll(kQueries);
    tbb::parallel_for(std::size_t(0), kQueries, [&](std::size_t q) {
        parallelSingle[q] = runtime.raycast(queries[q].origin, queries[q].dir, queries[q].maxDist);
        parallelAll[q] = runtime.raycastAll(queries[q].origin, queries[q].dir, queries[q].maxDist);
    });

    for (std::size_t q = 0; q < kQueries; ++q) {
        require(serialSingle[q].has_value() == parallelSingle[q].has_value(),
                "Concurrent single raycast hit presence must match serial oracle");
        if (serialSingle[q].has_value()) {
            require(serialSingle[q]->collider == parallelSingle[q]->collider &&
                        nearFloat(serialSingle[q]->distance, parallelSingle[q]->distance, 1e-6f) &&
                        nearVec(serialSingle[q]->point, parallelSingle[q]->point, 1e-6f) &&
                        nearVec(serialSingle[q]->normal, parallelSingle[q]->normal, 1e-6f),
                    "Concurrent single raycast hit values must match serial oracle");
        }
        require(serialAll[q].size() == parallelAll[q].size(),
                "Concurrent raycastAll hit counts must match serial oracle");
        for (std::size_t h = 0; h < serialAll[q].size(); ++h) {
            require(serialAll[q][h].collider == parallelAll[q][h].collider &&
                        nearFloat(serialAll[q][h].distance, parallelAll[q][h].distance, 1e-6f),
                    "Concurrent raycastAll ordering and distances must match serial oracle");
        }
    }
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.positionReadVisits == 0,
            "Concurrent raycasts must never touch non-atomic GameObject::positionReadVisits");
#endif
}

void testGridAabbChunksMultiCellAndLongEmptyRay() {
    platformator::Runtime runtime(physicsOnly());

    // Place 60 boxes in the same GridCell (0, 0) along Y to force SegmentedIntervalList chunk
    // splitting (MAX_CHUNK_SIZE=32) and checkpoints, plus one multi-cell wall spanning multiple
    // GridCells.
    for (int i = 0; i < 60; ++i) {
        GameObject* box = runtime.createGameObject();
        box->setPosition(
            {20.0f + static_cast<float>(i % 10) * 14.0f, 10.0f + static_cast<float>(i) * 3.0f});
        box->addComponent<BoxCollider>(8.0f, 2.5f);
    }

    GameObject* wideWall = runtime.createGameObject();
    wideWall->setPosition({400.0f, 95.0f});
    wideWall->addComponent<BoxCollider>(500.0f, 40.0f);
    auto* wideCollider = wideWall->getComponent<BoxCollider>();

    runtime.simulateFrame(dt);

    // 1. Long miss completely outside active Grid AABB must prune before traversing cells (0
    // candidate visits).
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work = {};
#endif
    require(!runtime.raycast({-5000.0f, -2000.0f}, {1.0f, 0.0f}, 1e6f).has_value(),
            "Long ray missing active Grid AABB must miss");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.raycastCandidateVisits == 0,
            "Long ray missing active Grid AABB must visit 0 colliders (visits=" +
                std::to_string(platformator_test::work.raycastCandidateVisits) + ")");
#endif

    // 2. Long ray from far outside Grid entering at X=0 along Y=95 must hit chunked boxes and
    // deduplicate multi-cell wall.
    const auto allAlong = runtime.raycastAll({-5000.0f, 95.0f}, {1.0f, 0.0f}, 1e6f);
    std::size_t wideCount = 0;
    for (const auto& h : allAlong) {
        if (h.collider == wideCollider) {
            ++wideCount;
        }
    }
    require(wideCount == 1,
            "Multi-cell collider crossed by one ray must appear once in raycastAll");
    require(!allAlong.empty(), "Long ray entering Grid AABB must still hit aligned cell colliders");

    gAllocationCount = 0;
    gCountAllocations = true;
    const auto singleWide = runtime.raycast({170.0f, 95.0f}, {-1.0f, 0.0f}, 300.0f);
    gCountAllocations = false;
    require(gAllocationCount == 0,
            "Grid+AABB raycast through multi-cell and chunked cell must allocate zero heap memory");
    require(singleWide.has_value(), "Ray through multi-chunk cell must hit an aligned box cleanly");
}

void testDeduplicationAfterMultiCellCacheFills() {
    platformator::Runtime runtime(physicsOnly());
    constexpr int count = 80;
    for (int index = 0; index < count; ++index) {
        runtime.createGameObject()
            ->setPosition({5000.f * index, 0.f})
            ->addComponent<BoxCollider>(2000.f, 4.f);
    }
    runtime.simulateFrame(dt);
#if PLATFORMATOR_ENABLE_WORK_PROBES
    platformator_test::work.raycastCandidateVisits = 0;
#endif
    const auto hits = runtime.raycastAll({-1500.f, 0.f}, {1.f, 0.f}, 5000.f * count);
    require(hits.size() == count,
            "Multi-cell colliders beyond the inline cache must still appear once");
#if PLATFORMATOR_ENABLE_WORK_PROBES
    require(platformator_test::work.raycastCandidateVisits == static_cast<uint64_t>(count),
            "Spilled multi-cell dedup set must test each multi-cell collider only once");
#endif
    for (int index = 0; index < count; ++index) {
        require(nearFloat(hits[index].distance, 500.f + 5000.f * index),
                "Hits must be in distance order");
    }
}

void testPublishedGeometryPublicationOrdering() {
    platformator::Runtime runtime(physicsOnly());

    GameObject* boxObj = runtime.createGameObject()->setName("PubBox");
    boxObj->setPosition({100.0f, 0.0f});
    boxObj->addComponent<BoxCollider>(20.0f, 10.0f);
    BoxCollider* box = boxObj->getComponent<BoxCollider>();

    GameObject* circleObj = runtime.createGameObject()->setName("PubCircle");
    circleObj->setPosition({100.0f, 120.0f});
    circleObj->addComponent<CircleCollider>(5.0f);
    CircleCollider* circle = circleObj->getComponent<CircleCollider>();

    runtime.simulateFrame(dt);

    // Queue all 5 geometry/pose mutations BEFORE publication:
    // 1) resize, 2) rotation, 3) scale, 4) offset, 5) movement.
    box->setWidth(4.0f);
    box->setHeight(4.0f);
    boxObj->setRotation(std::numbers::pi_v<float> * 0.5f);
    boxObj->setScale({3.0f, 1.0f});
    box->setOffset({30.0f, 0.0f});
    boxObj->setPosition({250.0f, 0.0f});

    circle->setRadius(2.0f);
    circleObj->setScale({4.0f, 4.0f});
    circle->setOffset({-20.0f, 0.0f});
    circleObj->setPosition({260.0f, 120.0f});

    // Before publication, both raycast and raycastAll must observe the previous consistent
    // published geometry (box centered at (100,0) with halfW=10, halfH=5; circle centered at
    // (100,120) with r=5) — never mixed state.
    const auto preBoxSingle = runtime.raycast({50.0f, 0.0f}, {1.0f, 0.0f}, 80.0f);
    const auto preBoxAll = runtime.raycastAll({50.0f, 0.0f}, {1.0f, 0.0f}, 80.0f);
    require(preBoxSingle.has_value() && preBoxAll.size() == 1 &&
                nearFloat(preBoxSingle->distance, 40.0f) &&
                nearFloat(preBoxAll[0].distance, 40.0f) &&
                nearVec(preBoxSingle->normal, {-1.0f, 0.0f}),
            "Queued box mutations must not affect raycasts before publication");

    const auto preCircleSingle = runtime.raycast({50.0f, 120.0f}, {1.0f, 0.0f}, 80.0f);
    const auto preCircleAll = runtime.raycastAll({50.0f, 120.0f}, {1.0f, 0.0f}, 80.0f);
    require(preCircleSingle.has_value() && preCircleAll.size() == 1 &&
                nearFloat(preCircleSingle->distance, 45.0f) &&
                nearFloat(preCircleAll[0].distance, 45.0f),
            "Queued circle mutations must not affect raycasts before publication");

    // Step to publish synchronized geometry to Grid + AABB.
    runtime.simulateFrame(dt);

    // Miss at old positions.
    require(!runtime.raycast({50.0f, 0.0f}, {1.0f, 0.0f}, 80.0f).has_value() &&
                !runtime.raycast({50.0f, 120.0f}, {1.0f, 0.0f}, 80.0f).has_value(),
            "Published mutations must remove stale old hits");

    // Box after publication: pos=(250,0), rot=90deg, offset=(30,0) -> center=(250,30);
    // base=(4,4)*scale(3,1) => local half=(6, 2), rotated 90deg => world halfX=2, halfY=6.
    // Ray from (240, 34) along +X hits x=248 at dist=8.
    const auto postBoxSingle = runtime.raycast({240.0f, 34.0f}, {1.0f, 0.0f}, 30.0f);
    const auto postBoxAll = runtime.raycastAll({240.0f, 34.0f}, {1.0f, 0.0f}, 30.0f);
    require(
        postBoxSingle.has_value() && postBoxAll.size() == 1 &&
            nearFloat(postBoxSingle->distance, 8.0f) && nearFloat(postBoxAll[0].distance, 8.0f) &&
            nearVec(postBoxSingle->normal, {-1.0f, 0.0f}),
        "Published box resize/rotation/scale/offset/move must agree across raycast and raycastAll");

    // Circle after publication: center=(240, 120), published radius=2*4=8 -> front face at x=232.
    const auto postCircleSingle = runtime.raycast({220.0f, 120.0f}, {1.0f, 0.0f}, 30.0f);
    const auto postCircleAll = runtime.raycastAll({220.0f, 120.0f}, {1.0f, 0.0f}, 30.0f);
    require(postCircleSingle.has_value() && postCircleAll.size() == 1 &&
                nearFloat(postCircleSingle->distance, 12.0f) &&
                nearFloat(postCircleAll[0].distance, 12.0f),
            "Published circle resize/scale/offset/move must agree across raycast and raycastAll");

    // Reverse the queue order so each shape reuses the other shape's scratch slot.
    circle->setRadius(3.0f);
    circleObj->setScale({1.5f, 2.5f});
    box->setWidth(8.0f);
    boxObj->setRotation(0.0f);
    runtime.simulateFrame(dt);

    require(
        nearFloat(circle->getPublishedRadius(), 7.5f) && nearFloat(circle->getTightMinX(), 232.5f),
        "A reused slot must publish the new scaled circle radius and matching bounds");
    require(nearFloat(box->getPublishedHalfWidth(), 12.0f) &&
                nearVec(box->getPublishedXAxis(), {1.0f, 0.0f}) &&
                nearVec(box->getVertices().front(), {268.0f, -2.0f}) &&
                nearFloat(box->getTightMinX(), 268.0f),
            "A reused slot must publish the new box frame and matching bounds");
}

void testEqualFloatDistanceRoundingTieOrderIndependence() {
    // Both intersections are about 10.0 + 1e-7 and round down to float 10.0f.
    // The circle farther left has a larger y offset, so broadphase visit order
    // can vary while both hits still round to the same distance.
    enum class CellTier { Small, Medium, Dense };
    auto verifyOrder = [](bool reverseVisitOrder, CellTier tier) {
        platformator::Runtime runtime(physicsOnly());
        const Eigen::Vector2f center{15.0f, 1e-3f};
        const Eigen::Vector2f leftCenter{std::nextafter(15.0f, 0.0f), 3.25e-3f};
        GameObject* objLow = runtime.createGameObject()->setName("TieRoundLow");
        objLow->setPosition(reverseVisitOrder ? center : leftCenter);
        objLow->addComponent<CircleCollider>(5.0f);
        Collider* colLow = objLow->getComponent<Collider>();

        GameObject* objHigh = runtime.createGameObject()->setName("TieRoundHigh");
        objHigh->setPosition(reverseVisitOrder ? leftCenter : center);
        objHigh->addComponent<CircleCollider>(5.0f);
        Collider* colHigh = objHigh->getComponent<Collider>();
        require(colLow->getId() < colHigh->getId(), "Expected ascending collider IDs");

        const int fillerCount = (tier == CellTier::Small) ? 0 : (tier == CellTier::Medium ? 4 : 32);
        for (int i = 0; i < fillerCount; ++i) {
            GameObject* filler = runtime.createGameObject()->setName("TieTierFiller");
            filler->setPosition({10.0f + 11.0f * static_cast<float>(i % 16),
                                 100.0f + 15.0f * static_cast<float>(i / 16)});
            filler->addComponent<CircleCollider>(2.0f);
        }

        runtime.simulateFrame(dt);
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr, "Expected the raycast tie fixture in the origin cell");
        const bool tierMatches = (tier == CellTier::Small && cell->isSmall()) ||
                                 (tier == CellTier::Medium && cell->isMedium()) ||
                                 (tier == CellTier::Dense && cell->isDense());
        require(tierMatches,
                "The raycast tie fixture must exercise the requested cell storage mode");
        std::vector<Collider*> visited;
        cell->forEachOverlappingAABB(
            0.0f, 50.0f, 0.0f, 0.0f,
            [&](Collider* c, float, float, float, float) { visited.push_back(c); });
        const std::vector<Collider*> expected{reverseVisitOrder ? colHigh : colLow,
                                              reverseVisitOrder ? colLow : colHigh};
        require(visited == expected,
                "The raycast tie fixture must exercise the requested broadphase visit order");

        const auto closest = runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
        const auto all = runtime.raycastAll({0.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
        require(all.size() == 2 && closest.has_value(),
                "Expected both equal-float-distance circles to hit");
        require(closest->distance == 10.0f && all[0].distance == 10.0f && all[1].distance == 10.0f,
                "Double intersection slightly above 10.0f must round to 10.0f");
        require(closest->collider == colLow && all[0].collider == colLow,
                "Equal-float-distance hit rounding down must select lower collider ID in both "
                "visit orders");
        require(!runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 9.99999f).has_value(),
                "Caller maxDistance bound must strictly reject hits at 10.0f");
    };

    for (CellTier tier : {CellTier::Small, CellTier::Medium, CellTier::Dense}) {
        verifyOrder(false, tier);
        verifyOrder(true, tier);
    }
}

void testThreeTierVisitOrderAndRaycastParity() {
    // Verify forEachOverlappingAABB visit order (fatMinX, handle.slot, pointer) and raycast /
    // raycastAll parity across Small (4), Medium (16), and Dense (36) cells, including exact
    // fatMinX ties broken by handle.slot.
    auto runScenario = [](int fillerCount, const char* expectedTier) {
        platformator::Runtime runtime(physicsOnly());
        // Place 4 target boxes overlapping the query band y in [10, 30] with deliberate fatMinX
        // ties (b1 and b2 share x=40.0f) and reversed insertion order (b0 at x=60, b3 at x=20).
        auto* b0 = runtime.createGameObject()
                       ->setName("Target60")
                       ->setPosition({60.0f, 20.0f})
                       ->addComponent<BoxCollider>(6.0f, 6.0f);
        auto* b1 = runtime.createGameObject()
                       ->setName("Target40A")
                       ->setPosition({40.0f, 20.0f})
                       ->addComponent<BoxCollider>(6.0f, 6.0f);
        auto* b2 = runtime.createGameObject()
                       ->setName("Target40B")
                       ->setPosition({40.0f, 20.0f})
                       ->addComponent<BoxCollider>(6.0f, 6.0f);
        auto* b3 = runtime.createGameObject()
                       ->setName("Target20")
                       ->setPosition({20.0f, 20.0f})
                       ->addComponent<BoxCollider>(6.0f, 6.0f);

        for (int i = 0; i < fillerCount; ++i) {
            runtime.createGameObject()
                ->setName("TierFiller")
                ->setPosition({10.0f + 11.0f * static_cast<float>(i % 16),
                               120.0f + 15.0f * static_cast<float>(i / 16)})
                ->addComponent<BoxCollider>(2.0f, 2.0f);
        }

        runtime.simulateFrame(dt);
        const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
        const GridCell* cell = grid.getCells().find({0, 0});
        require(cell != nullptr, std::string("Missing cell for ") + expectedTier);
        if (std::string(expectedTier) == "Small") {
            require(cell->isSmall(), "Expected Small tier");
        } else if (std::string(expectedTier) == "Medium") {
            require(cell->isMedium(), "Expected Medium tier");
        } else {
            require(cell->isDense(), "Expected Dense tier");
        }

        std::vector<std::string> visitedNames;
        cell->forEachOverlappingAABB(
            0.0f, 100.0f, 10.0f, 30.0f, [&](Collider* c, float, float, float, float) {
                visitedNames.push_back(c->getGameObject()->getName());
            });
        const std::vector<std::string> expectedOrder = {"Target20", "Target40A", "Target40B",
                                                        "Target60"};
        require(visitedNames == expectedOrder,
                std::string("forEachOverlappingAABB visit order mismatch in ") + expectedTier);

        const auto closest = runtime.raycast({0.0f, 20.0f}, {1.0f, 0.0f}, 100.0f);
        const auto all = runtime.raycastAll({0.0f, 20.0f}, {1.0f, 0.0f}, 100.0f);
        require(closest.has_value() && closest->gameObject == b3,
                std::string("Closest raycast mismatch in ") + expectedTier);
        require(all.size() == 4 && all[0].gameObject == b3 && all[1].gameObject == b1 &&
                    all[2].gameObject == b2 && all[3].gameObject == b0,
                std::string("raycastAll tie-breaking order mismatch in ") + expectedTier);
    };

    runScenario(0, "Small");
    runScenario(12, "Medium");
    runScenario(32, "Dense");
}

void testFixedUpdateBehaviorRaycasts() {
    struct ScriptDriver final : test_support::Behavior {
        GameObject* bodyTarget = nullptr;
        GameObject* scriptTarget = nullptr;
        GameObject* fixedTarget = nullptr;
        int step = 0;
        bool sawPriorBodyInFixed = false;
        bool sawAllSyncedInUpdate = false;
        double observedDt = 0.0;

        void fixedUpdate(double timeDelta) override {
            observedDt = timeDelta;
            ++step;
            if (step == 2) {
                // FixedUpdate sees the prior step's published physics movement (x=50, near face
                // x=45 -> distance 20).
                const auto bodyHit = getRuntime().raycast({25.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
                sawPriorBodyInFixed = bodyHit.has_value() && bodyHit->gameObject == bodyTarget &&
                                      nearFloat(bodyHit->distance, 20.0f, 1e-2f);
                if (fixedTarget != nullptr) {
                    fixedTarget->setPosition({100.0f, 200.0f});
                }
            }
        }

        void update(double) override {
            if (step == 1 && scriptTarget != nullptr) {
                scriptTarget->setPosition({100.0f, 100.0f});
            } else if (step == 2) {
                const auto bodyHit = getRuntime().raycast({25.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
                const auto scriptHit = getRuntime().raycast({70.0f, 100.0f}, {1.0f, 0.0f}, 50.0f);
                const auto fixedHit = getRuntime().raycast({70.0f, 200.0f}, {1.0f, 0.0f}, 50.0f);
                sawAllSyncedInUpdate = bodyHit.has_value() && bodyHit->gameObject == bodyTarget &&
                                       nearFloat(bodyHit->distance, 30.0f, 1e-2f) &&
                                       scriptHit.has_value() &&
                                       scriptHit->gameObject == scriptTarget &&
                                       fixedHit.has_value() && fixedHit->gameObject == fixedTarget;
                if (scriptHit.has_value()) {
                    scriptHit->gameObject->destroy();
                    scriptTarget = nullptr;
                }
            }
        }
    };

    platformator::Runtime runtime(physicsOnly());
    GameObject* bodyTarget = runtime.createGameObject()->setName("BodyTarget");
    bodyTarget->setPosition({40.0f, 0.0f});
    bodyTarget->addComponent<BoxCollider>(10.0f, 10.0f);
    bodyTarget->addComponent<Rigidbody>(KINEMATIC, false);
    bodyTarget->getComponent<Rigidbody>()->setVelocity(
        {1200.0f, 0.0f});  // moves +10 in dt=1/120 to x=50

    GameObject* scriptTarget = runtime.createGameObject()->setName("ScriptTarget");
    scriptTarget->setPosition({500.0f, 500.0f});
    scriptTarget->addComponent<BoxCollider>(10.0f, 10.0f);

    GameObject* fixedTarget = runtime.createGameObject()->setName("FixedTarget");
    fixedTarget->setPosition({500.0f, 600.0f});
    fixedTarget->addComponent<BoxCollider>(10.0f, 10.0f);

    GameObject* observer = runtime.createGameObject()->setName("Observer");
    auto* driver = new ScriptDriver();
    driver->bodyTarget = bodyTarget;
    driver->scriptTarget = scriptTarget;
    driver->fixedTarget = fixedTarget;
    observer->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(driver);

    runtime.simulateFrame(dt);
    runtime.simulateFrame(dt);
    require(driver->sawPriorBodyInFixed && driver->sawAllSyncedInUpdate &&
                nearFloat(static_cast<float>(driver->observedDt), static_cast<float>(dt), 1e-6f),
            "Update must observe post-solve movement and coalesced prior Update and "
            "FixedUpdate edits");
    require(runtime.getGameObject("ScriptTarget") == nullptr &&
                !runtime.raycast({70.0f, 100.0f}, {1.0f, 0.0f}, 50.0f).has_value(),
            "Destroying a raycast hit inside Update must retire and remove it cleanly");
}

void testSimultaneousGridCornerCrossings() {
    platformator::Runtime runtime(physicsOnly());

    // Box spanning [200, 240] x [200, 240] lives exclusively in GridCell (1, 1); corner (200, 200)
    // is the shared intersection of cells (0,0), (1,0), (0,1), and (1,1).
    GameObject* posBox = runtime.createGameObject()->setName("CornerBoxPos");
    posBox->setPosition({220.0f, 220.0f});
    posBox->addComponent<BoxCollider>(40.0f, 40.0f);
    Collider* posCol = posBox->getComponent<Collider>();

    // Negative-coordinate box spanning [-200, -160] x [-200, -160] lives exclusively in GridCell
    // (-1, -1); corner (-200, -200) is shared by (-2,-2), (-1,-2), (-2,-1), and (-1,-1).
    GameObject* negBox = runtime.createGameObject()->setName("CornerBoxNeg");
    negBox->setPosition({-180.0f, -180.0f});
    negBox->addComponent<BoxCollider>(40.0f, 40.0f);
    Collider* negCol = negBox->getComponent<Collider>();

    runtime.simulateFrame(dt);

    const float expectedCornerDist = std::hypot(50.0f, 50.0f);
    auto verifyCornerCast = [&](const Eigen::Vector2f& origin, const Eigen::Vector2f& dir,
                                float maxDist, Collider* expectedCol,
                                const Eigen::Vector2f& expectedPoint, const std::string& label) {
        gAllocationCount = 0;
        gCountAllocations = true;
        const auto single = runtime.raycast(origin, dir, maxDist);
        gCountAllocations = false;
        require(gAllocationCount == 0,
                label + ": closest-hit raycast must allocate zero heap memory");

        const auto all = runtime.raycastAll(origin, dir, maxDist);
        require(single.has_value() && single->collider == expectedCol && all.size() == 1 &&
                    all[0].collider == expectedCol,
                label + ": both raycast and raycastAll must hit corner collider once");
        require(nearFloat(single->distance, expectedCornerDist) &&
                    nearVec(single->point, expectedPoint) &&
                    nearFloat(all[0].distance, expectedCornerDist) &&
                    nearVec(all[0].point, expectedPoint),
                label + ": corner hit distance and point must match");
    };

    // Opposing rays along x + y = 400 passing through (200, 200)
    verifyCornerCast({250.0f, 150.0f}, {-1.0f, 1.0f}, 120.0f, posCol, {200.0f, 200.0f},
                     "x+y=400 (-1,+1) full");
    verifyCornerCast({150.0f, 250.0f}, {1.0f, -1.0f}, 120.0f, posCol, {200.0f, 200.0f},
                     "x+y=400 (+1,-1) full");
    // Clipped endpoints landing right on the shared grid corner (200, 200)
    verifyCornerCast({250.0f, 150.0f}, {-1.0f, 1.0f}, expectedCornerDist, posCol, {200.0f, 200.0f},
                     "x+y=400 (-1,+1) clipped at corner");
    verifyCornerCast({150.0f, 250.0f}, {1.0f, -1.0f}, expectedCornerDist, posCol, {200.0f, 200.0f},
                     "x+y=400 (+1,-1) clipped at corner");
    verifyCornerCast({150.0f, 150.0f}, {1.0f, 1.0f}, expectedCornerDist, posCol, {200.0f, 200.0f},
                     "(+1,+1) clipped at corner");
    require(
        !runtime.raycast({250.0f, 150.0f}, {-1.0f, 1.0f}, expectedCornerDist - 1e-3f).has_value() &&
            !runtime.raycast({150.0f, 250.0f}, {1.0f, -1.0f}, expectedCornerDist - 1e-3f)
                 .has_value(),
        "Rays clipped strictly before (200, 200) must miss");

    // Opposing rays along x + y = -400 across negative grid coordinates through (-200, -200)
    verifyCornerCast({-250.0f, -150.0f}, {1.0f, -1.0f}, 120.0f, negCol, {-200.0f, -200.0f},
                     "x+y=-400 (+1,-1) full");
    verifyCornerCast({-150.0f, -250.0f}, {-1.0f, 1.0f}, 120.0f, negCol, {-200.0f, -200.0f},
                     "x+y=-400 (-1,+1) full");
    verifyCornerCast({-250.0f, -150.0f}, {1.0f, -1.0f}, expectedCornerDist, negCol,
                     {-200.0f, -200.0f}, "x+y=-400 (+1,-1) clipped at corner");
    verifyCornerCast({-150.0f, -250.0f}, {-1.0f, 1.0f}, expectedCornerDist, negCol,
                     {-200.0f, -200.0f}, "x+y=-400 (-1,+1) clipped at corner");
}

void testObliqueTangentCircles() {
    platformator::Runtime runtime(physicsOnly());

    GameObject* circleAObj = runtime.createGameObject()->setName("TangentCircleA");
    circleAObj->setPosition({26.0f, 43.0f});
    circleAObj->addComponent<CircleCollider>(5.0f);
    Collider* colA = circleAObj->getComponent<Collider>();

    GameObject* circleBObj = runtime.createGameObject()->setName("TangentCircleB");
    circleBObj->setPosition({34.0f, 37.0f});
    circleBObj->addComponent<CircleCollider>(5.0f);
    Collider* colB = circleBObj->getComponent<Collider>();
    require(colA->getId() < colB->getId(), "Expected ascending collider IDs for tangent tie-break");

    runtime.simulateFrame(dt);

    for (float maxDist : {60.0f, 50.0f}) {
        const auto single = runtime.raycast({0.0f, 0.0f}, {3.0f, 4.0f}, maxDist);
        const auto all = runtime.raycastAll({0.0f, 0.0f}, {3.0f, 4.0f}, maxDist);
        require(all.size() == 2 && single.has_value(),
                "Oblique (3,4) ray must hit both tangent circles at distance 50");
        require(single->collider == colA && all[0].collider == colA && all[1].collider == colB,
                "Tangent tie must deterministically select lower collider ID first");
        require(nearFloat(single->distance, 50.0f) && nearVec(single->point, {30.0f, 40.0f}) &&
                    nearVec(single->normal, {0.8f, -0.6f}),
                "Circle (26,43) tangent hit distance, point (30,40), and outward normal (0.8,-0.6) "
                "must be exact");
        require(nearFloat(all[1].distance, 50.0f) && nearVec(all[1].point, {30.0f, 40.0f}) &&
                    nearVec(all[1].normal, {-0.8f, 0.6f}),
                "Circle (34,37) tangent hit distance, point (30,40), and outward normal (-0.8,0.6) "
                "must be exact");
    }

    // Nearby distance miss just shy of 50
    const float shortDist = std::nextafter(50.0f, 0.0f);
    require(!runtime.raycast({0.0f, 0.0f}, {3.0f, 4.0f}, shortDist).has_value() &&
                runtime.raycastAll({0.0f, 0.0f}, {3.0f, 4.0f}, shortDist).empty(),
            "Ray ending 1 ULP before tangent distance 50 must miss both circles");

    // Nearby geometric miss when each circle shifts slightly away from the ray
    circleAObj->setPosition({25.999f, 43.0f});
    circleBObj->setPosition({34.001f, 37.0f});
    runtime.simulateFrame(dt);
    require(!runtime.raycast({0.0f, 0.0f}, {3.0f, 4.0f}, 60.0f).has_value() &&
                runtime.raycastAll({0.0f, 0.0f}, {3.0f, 4.0f}, 60.0f).empty(),
            "Nearby non-tangent circles shifted 1e-3 away must miss cleanly");
}

void testPrunedLimitDoesNotClampFartherCollider() {
    platformator::Runtime runtime(physicsOnly());
    // Create the farther collider first so it gets a lower ID than the origin-containing collider.
    // Using width 2e-6f (halfW 1e-6f) places its left face at ~5e-9f > 0 in float precision.
    auto* fartherObj = runtime.createGameObject()
                           ->setPosition({1e-6f + 5e-9f, 0.0f})
                           ->addComponent<BoxCollider>(2e-6f, 20.0f);
    auto* originObj = runtime.createGameObject()
                          ->setPosition({0.0f, 0.0f})
                          ->addComponent<BoxCollider>(20.0f, 20.0f);
    runtime.simulateFrame(dt);

    const auto single = runtime.raycast({0.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
    const auto all = runtime.raycastAll({0.0f, 0.0f}, {1.0f, 0.0f}, 50.0f);
    require(single.has_value() && all.size() == 2,
            "Expected both colliders to be hit by raycastAll");
    require(single->gameObject == originObj && all.front().gameObject == originObj &&
                all[1].gameObject == fartherObj && all[1].distance > 0.0f,
            "Pruned search limit must not clamp a farther lower-ID collider down to best.distance");
}

void testRaycastAfterGridPreparationFailure(size_t workers) {
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    platformator::Runtime runtime(physicsOnly());
    auto* moved = runtime.createGameObject()->addComponent<BoxCollider>(4.0f, 4.0f);
    auto* circle = runtime.createGameObject()
                       ->setPosition({0.0f, -50.0f})
                       ->addComponent<CircleCollider>(3.0f)
                       ->getComponent<CircleCollider>();
    auto* invalid = runtime.createGameObject()
                        ->setPosition({-30.0f, 0.0f})
                        ->addComponent<BoxCollider>(4.0f, 4.0f);
    runtime.createGameObject()->setPosition({1003.0f, 0.0f})->addComponent<BoxCollider>(4.0f, 4.0f);
    std::vector<GameObject*> fillers;
    if (workers > 1) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (int i = 0; i < 512; ++i) {
                fillers.push_back(runtime.createGameObject()
                                      ->setPosition({10.0f * i, 50.0f})
                                      ->addComponent<BoxCollider>(2.0f, 2.0f));
            }
        });
    }
    runtime.simulateFrame(dt);

    const auto* invalidCollider = invalid->getComponent<BoxCollider>();
    const auto oldCenter = invalidCollider->getCachedWorldPosition();
    const auto oldVertex = invalidCollider->getVertices().front();
    const float oldMinX = invalidCollider->getTightMinX();
    bool rejected = false;
    try {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            moved->setPosition({1000.0f, 0.0f});
            circle->setRadius(6.0f);
            invalid->getComponent<BoxCollider>()->setWidth(12.0f);
            invalid->setPosition({1e14f, 0.0f});
            for (auto* object : fillers) {
                object->setLocalPosition({object->getX(), 100.0f});
            }
        });
    } catch (const std::out_of_range&) {
        rejected = true;
    }
    require(rejected, "The out-of-range collider must interrupt grid preparation");
    require(nearFloat(circle->getPublishedRadius(), 3.0f),
            "A failed batch must preserve the previously published circle radius");
    const auto oldHit = runtime.raycast({-5.0f, 0.0f}, {1.0f, 0.0f}, 10.0f);
    require(oldHit && oldHit->gameObject == moved && nearFloat(oldHit->distance, 3.0f) &&
                !runtime.raycast({995.0f, 0.0f}, {1.0f, 0.0f}, 5.0f),
            "An invalid batch must preserve the published position of earlier valid colliders");
    for (auto* object : fillers) {
        require(object->getComponent<BoxCollider>()->getCachedWorldPosition().y() == 50,
                "Workers must not publish another chunk before every projection is valid");
    }
    require(invalidCollider->getCachedWorldPosition() == oldCenter &&
                invalidCollider->getVertices().front() == oldVertex &&
                invalidCollider->getTightMinX() == oldMinX,
            "A rejected range must preserve the last valid collider geometry");
    invalid->setPosition({-30.0f, 0.0f});
    circle->setRadius(8.0f);
    runtime.simulateFrame(dt);
    require(nearFloat(circle->getPublishedRadius(), 8.0f),
            "Recovery must prepare the latest radius instead of publishing the rejected one");

    const auto hit = runtime.raycast({990.0f, 0.0f}, {1.0f, 0.0f}, 25.0f);
    require(hit && hit->gameObject == moved && nearFloat(hit->distance, 8.0f),
            "A valid collider move must reach its new cells after a failed grid preparation");
    require(platformator_detail::RuntimeAccess::physicsManager()->getActiveContactCount() == 1,
            "The recovered grid update must generate the new contact");
}

void testPostSolveIntegrationFailureAndRecovery(size_t workers) {
    // Part A: Direct physics->step(dt) — verify recovery BEFORE AfterStep cleanup can mask
    // missing queue-index repair.
    {
        tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        constexpr size_t fillerCount = 596;
        constexpr size_t totalMovers = fillerCount + 4;  // 600 > 256 (move) and > 512 (geometry)
        static_assert(totalMovers > BODY_INTEGRATION_PARALLEL_THRESHOLD &&
                          totalMovers > GRID_GEOMETRY_PREP_PARALLEL_THRESHOLD,
                      "Post-solve failure fixture must exceed parallel movement and geometry "
                      "thresholds");

        auto* moved = runtime.createGameObject()
                          ->setPosition({0.0f, 0.0f})
                          ->addComponent<BoxCollider>(4.0f, 4.0f)
                          ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* circleObj = runtime.createGameObject()
                              ->setPosition({0.0f, -60.0f})
                              ->addComponent<CircleCollider>(3.0f)
                              ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* circle = circleObj->getComponent<CircleCollider>();
        auto* toCancel = runtime.createGameObject()
                             ->setPosition({0.0f, -120.0f})
                             ->addComponent<BoxCollider>(4.0f, 4.0f)
                             ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* invalid = runtime.createGameObject()
                            ->setPosition({-30.0f, 0.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f)
                            ->addComponent<Rigidbody>(DYNAMIC, false);
        std::vector<GameObject*> fillers;
        fillers.reserve(fillerCount);
        for (size_t i = 0; i < fillerCount; ++i) {
            fillers.push_back(runtime.createGameObject()
                                  ->setPosition({10.0f * static_cast<float>(i), 100.0f})
                                  ->addComponent<BoxCollider>(2.0f, 2.0f)
                                  ->addComponent<Rigidbody>(DYNAMIC, false));
        }
        runtime.simulateFrame(dt);

        const auto* invalidCollider = invalid->getComponent<BoxCollider>();
        const auto oldCenter = invalidCollider->getCachedWorldPosition();
        const auto oldVertex = invalidCollider->getVertices().front();
        const float oldMinX = invalidCollider->getTightMinX();

        // Trigger out-of-range strictly through body integration inside commitMovedBodies().
        moved->getComponent<Rigidbody>()->setVelocity({120000.0f, 0.0f});  // +1000 in 1 step
        circleObj->getComponent<Rigidbody>()->setVelocity({120.0f, 0.0f});
        toCancel->getComponent<Rigidbody>()->setVelocity({120.0f, 0.0f});
        invalid->getComponent<Rigidbody>()->setVelocity({1.2e16f, 0.0f});  // +1e14 in 1 step
        for (auto* obj : fillers) {
            obj->getComponent<Rigidbody>()->setVelocity({0.0f, 600.0f});  // +5 in 1 step
        }

        bool rejected = false;
        try {
            physics->step(dt);
        } catch (const std::out_of_range&) {
            rejected = true;
        }
        require(rejected, "Direct physics->step() integration must trigger out_of_range");

        // Immediately inspect BEFORE any AfterStep cleanup or idle registration.
        require(moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    circle->getIsQueuedForSync() &&
                    toCancel->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    invalidCollider->getIsQueuedForSync(),
                "Queued survivors must report valid membership immediately after post-solve "
                "failure");
        for (auto* obj : fillers) {
            require(obj->getComponent<BoxCollider>()->getIsQueuedForSync(),
                    "Every queued filler must retain valid membership before AfterStep cleanup");
            require(obj->getComponent<BoxCollider>()->getCachedWorldPosition().y() == 100.0f,
                    "Post-solve failure must preserve previously published filler positions");
        }
        const auto oldHit = runtime.raycast({-5.0f, 0.0f}, {1.0f, 0.0f}, 10.0f);
        require(oldHit && oldHit->gameObject == moved && nearFloat(oldHit->distance, 3.0f) &&
                    !runtime.raycast({995.0f, 0.0f}, {1.0f, 0.0f}, 5.0f),
                "Direct post-solve failure must keep previously published raycast geometry");
        require(nearFloat(circle->getPublishedRadius(), 3.0f) &&
                    invalidCollider->getCachedWorldPosition() == oldCenter &&
                    invalidCollider->getVertices().front() == oldVertex &&
                    invalidCollider->getTightMinX() == oldMinX,
                "Direct post-solve failure must keep old circle and invalid collider geometry");

        // Cancel one queued collider, re-edit another, fix invalid pose, and retry cleanly.
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            moved->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
            circleObj->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
            toCancel->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
            invalid->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
            for (auto* obj : fillers) {
                obj->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
            }
            runtime.destroyGameObject(toCancel);
            circle->setRadius(8.0f);
            invalid->setPosition({-30.0f, 0.0f});
        });
        require(!moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    !circle->getIsQueuedForSync() && !invalidCollider->getIsQueuedForSync(),
                "Recovered post-solve step must consume all surviving queue entries");
        require(nearFloat(circle->getPublishedRadius(), 8.0f),
                "Recovered circle must publish latest edited radius");
        const auto newHit = runtime.raycast({990.0f, 0.0f}, {1.0f, 0.0f}, 20.0f);
        require(newHit && newHit->gameObject == moved,
                "Recovered moved collider must publish its integrated position");
        for (auto* obj : fillers) {
            require(!obj->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                        nearFloat(obj->getComponent<BoxCollider>()->getCachedWorldPosition().y(),
                                  105.0f, 1e-3f),
                    "Every filler must publish its integrated Y position once on recovery");
        }
    }

    // Part B: Normal runtime.simulateFrame(dt) — verify AfterStep defer, idle registration
    // while deferred prefix stays hidden, deferred cancel, re-edit, and retry.
    {
        tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
        platformator::Runtime runtime(physicsOnly());
        constexpr size_t fillerCount = 596;
        auto* moved = runtime.createGameObject()
                          ->setPosition({0.0f, 0.0f})
                          ->addComponent<BoxCollider>(4.0f, 4.0f)
                          ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* circleObj = runtime.createGameObject()
                              ->setPosition({0.0f, -60.0f})
                              ->addComponent<CircleCollider>(3.0f)
                              ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* circle = circleObj->getComponent<CircleCollider>();
        auto* toCancel = runtime.createGameObject()
                             ->setPosition({0.0f, -120.0f})
                             ->addComponent<BoxCollider>(4.0f, 4.0f)
                             ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* invalid = runtime.createGameObject()
                            ->setPosition({-30.0f, 0.0f})
                            ->addComponent<BoxCollider>(4.0f, 4.0f)
                            ->addComponent<Rigidbody>(DYNAMIC, false);
        std::vector<GameObject*> fillers;
        fillers.reserve(fillerCount);
        for (size_t i = 0; i < fillerCount; ++i) {
            fillers.push_back(runtime.createGameObject()
                                  ->setPosition({10.0f * static_cast<float>(i), 100.0f})
                                  ->addComponent<BoxCollider>(2.0f, 2.0f)
                                  ->addComponent<Rigidbody>(DYNAMIC, false));
        }
        runtime.simulateFrame(dt);

        moved->getComponent<Rigidbody>()->setVelocity({120000.0f, 0.0f});
        circleObj->getComponent<Rigidbody>()->setVelocity({120.0f, 0.0f});
        toCancel->getComponent<Rigidbody>()->setVelocity({120.0f, 0.0f});
        invalid->getComponent<Rigidbody>()->setVelocity({1.2e16f, 0.0f});
        for (auto* obj : fillers) {
            obj->getComponent<Rigidbody>()->setVelocity({0.0f, 600.0f});
        }

        bool rejected = false;
        try {
            runtime.simulateFrame(dt);
        } catch (const std::out_of_range&) {
            rejected = true;
        }
        require(rejected, "runtime.simulateFrame() integration must trigger out_of_range");
        require(moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    circle->getIsQueuedForSync() &&
                    toCancel->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    invalid->getComponent<BoxCollider>()->getIsQueuedForSync(),
                "Deferred survivors must remain queued after AfterStep commit");

        // Cancel a deferred collider while idle; must not throw or advance deferred prefix.
        runtime.destroyGameObject(toCancel);
        require(moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    !runtime.raycast({995.0f, 0.0f}, {1.0f, 0.0f}, 5.0f),
                "Cancelling a deferred collider must leave deferred survivors unpublished");

        // Register an idle addition; it must publish immediately while deferred prefix stays
        // hidden.
        auto* idleObj = runtime.createGameObject()
                            ->setPosition({500.0f, -200.0f})
                            ->addComponent<BoxCollider>(6.0f, 6.0f);
        const auto idleHit = runtime.raycast({490.0f, -200.0f}, {1.0f, 0.0f}, 20.0f);
        require(idleHit && idleHit->gameObject == idleObj,
                "Idle registration must publish immediately despite deferred prefix");
        require(moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    runtime.raycast({-5.0f, 0.0f}, {1.0f, 0.0f}, 10.0f) &&
                    !runtime.raycast({995.0f, 0.0f}, {1.0f, 0.0f}, 5.0f) &&
                    nearFloat(circle->getPublishedRadius(), 3.0f),
                "Idle registration must not advance deferred post-solve survivors");

        // Re-edit a deferred survivor, fix invalid pose, stop velocities, and retry.
        circle->setRadius(8.0f);
        moved->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        circleObj->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        invalid->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        invalid->setPosition({-30.0f, 0.0f});
        for (auto* obj : fillers) {
            obj->getComponent<Rigidbody>()->setVelocity({0.0f, 0.0f});
        }
        runtime.simulateFrame(dt);

        require(!moved->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                    !circle->getIsQueuedForSync() &&
                    !invalid->getComponent<BoxCollider>()->getIsQueuedForSync(),
                "Retry frame must consume all surviving deferred entries");
        require(nearFloat(circle->getPublishedRadius(), 8.0f),
                "Deferred re-edit radius must publish on retry");
        const auto newHit = runtime.raycast({990.0f, 0.0f}, {1.0f, 0.0f}, 20.0f);
        require(newHit && newHit->gameObject == moved,
                "Deferred moved collider must publish on retry");
        for (auto* obj : fillers) {
            require(!obj->getComponent<BoxCollider>()->getIsQueuedForSync() &&
                        nearFloat(obj->getComponent<BoxCollider>()->getCachedWorldPosition().y(),
                                  105.0f, 1e-3f),
                    "All deferred fillers must publish exactly once on retry");
        }
    }
}

void testLargeCoordinateParallelAndSparseRaycast() {
    platformator::Runtime runtime(physicsOnly());
    // At x = 1e8, unclamped 1e-6 * maxAbsCoord = 100 would exceed smaller grid cell sizes.
    auto* target = runtime.createGameObject()
                       ->setPosition({1.0e8f, 0.0f})
                       ->addComponent<BoxCollider>(10.0f, 10.0f);
    auto* distant = runtime.createGameObject()
                        ->setPosition({0.0f, 0.0f})
                        ->addComponent<BoxCollider>(10.0f, 10.0f);
    runtime.simulateFrame(dt);

    const auto parallelHit = runtime.raycast({1.0e8f - 40.0f, 0.0f}, {1.0f, 0.0f}, 100.0f);
    require(parallelHit && parallelHit->gameObject == target &&
                nearFloat(parallelHit->distance, 35.0f, 1e-2f),
            "Large-coordinate axis-aligned raycast must still hit its target accurately");

    const auto sparseHit = runtime.raycast({-50.0f, 0.0f}, {1.0f, 0.0f}, 2.0e8f);
    require(sparseHit && sparseHit->gameObject == distant && nearFloat(sparseHit->distance, 45.0f),
            "Long raycast across a sparse grid must hit the nearest collider cleanly");
}

void testUpdateRaycastObservesPostStepPhysicsMovement() {
    struct Observer final : test_support::Behavior {
        GameObject* target = nullptr;
        bool sawUpdate = false;

        bool seesPostStepPosition() {
            const auto hit = getRuntime().raycast({20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f);
            return nearFloat(target->getX(), 50.0f, 1e-3f) && hit && hit->gameObject == target &&
                   nearFloat(hit->distance, 25.0f, 1e-2f) &&
                   !getRuntime().raycast({20.0f, 0.0f}, {1.0f, 0.0f}, 20.0f);
        }

        void update(double) override {
            sawUpdate = seesPostStepPosition();
        }
    };

    platformator::Runtime runtime(physicsOnly());
    auto* mover = runtime.createGameObject()
                      ->setPosition({40.0f, 0.0f})
                      ->addComponent<BoxCollider>(10.0f, 10.0f)
                      ->addComponent<Rigidbody>(KINEMATIC, false);
    mover->getComponent<Rigidbody>()->setVelocity({1200.0f, 0.0f});

    auto* observer = new Observer;
    observer->target = mover;
    runtime.createGameObject()
        ->addComponent<ScriptComponent>()
        ->getComponent<ScriptComponent>()
        ->addBehavior(observer);
    runtime.simulateFrame(dt);
    const auto hit = runtime.raycast({20.0f, 0.0f}, {1.0f, 0.0f}, 40.0f);
    require(observer->sawUpdate && hit && hit->gameObject == mover &&
                nearFloat(hit->distance, 25.0f, 1e-2f),
            "Update and the owner after the step must observe integrated geometry");
}

void testLargeWorldInitialCellSizeSelection() {
    platformator::Runtime runtime(physicsOnly());
    // Coordinate 1e12 overflows int32 cell indices at the default 200.0f cell size,
    // but fits cleanly once initial adaptive sizing selects 710.0f before range computation.
    constexpr float baseX = 1.0e12f;
    GameObject* target = nullptr;
    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        for (int i = 0; i < 40; ++i) {
            auto* object = runtime.createGameObject()
                               ->setPosition({baseX - static_cast<float>(i) * 1000.0f, 0.0f})
                               ->addComponent<BoxCollider>(100.0f, 100.0f);
            if (i == 0) {
                target = object;
            }
        }
    });

    const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
    require(physics->getGridCellSize() == 710.0f,
            "Initial adaptive sizing must select 710.0f cell size before computing cell ranges");
    const auto hit = runtime.raycast({baseX + 200.0f, 0.0f}, {-1.0f, 0.0f}, 300.0f);
    require(hit && hit->gameObject == target,
            "Large-coordinate world must be queryable after initial cell-size selection");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        testAabbRotatedScaledOffsetBoxesAndCircles();
        testImmediateTransformsMasksTriggersAndLifecycle();
        testInsideOriginTieBreakAndRaycastAll();
        testInvalidArgumentsAndZeroAllocations();
        testLargeDirectionNormalization();
        testDistantCirclePrecisionAndNearParallelSlab();
        testBoundedSpatialTraversalAndSameFrameMovement();
        testConcurrentRaycastsAfterBoundaryRemoval();
        testConcurrentRaycastsAndZeroPositionWrites();
        testGridAabbChunksMultiCellAndLongEmptyRay();
        testDeduplicationAfterMultiCellCacheFills();
        testPublishedGeometryPublicationOrdering();
        testEqualFloatDistanceRoundingTieOrderIndependence();
        testThreeTierVisitOrderAndRaycastParity();
        testFixedUpdateBehaviorRaycasts();
        testSimultaneousGridCornerCrossings();
        testObliqueTangentCircles();
        testPrunedLimitDoesNotClampFartherCollider();
        testRaycastAfterGridPreparationFailure(1);
        testRaycastAfterGridPreparationFailure(6);
        testPostSolveIntegrationFailureAndRecovery(1);
        testPostSolveIntegrationFailureAndRecovery(6);
        testLargeCoordinateParallelAndSparseRaycast();
        testUpdateRaycastObservesPostStepPhysicsMovement();
        testLargeWorldInitialCellSizeSelection();
        std::cout << "[PASS] raycast tests\n";
        return 0;
    } catch (const std::exception& error) {
        gCountAllocations = false;
        std::cerr << "[FAIL] raycast tests: " << error.what() << '\n';
        return 1;
    }
}
