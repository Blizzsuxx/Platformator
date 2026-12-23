#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/collision.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>

#include "test_support.h"

using namespace test_support;

namespace {
void collisionNormalsStartAtZero() {
    BoxCollider box;
    CircleCollider circle;
    require(Collision().getNormal().isZero(0), "An empty collision must start with a zero normal");
    require(Collision(&box, &circle).getNormal().isZero(0),
            "A collision with endpoints must start with a zero normal");
}

struct Contact : test_support::Behavior {
    explicit Contact(int& count) : count(count) {}

    void onCollisionEnter(const Collision* collision, Collider*, double) override {
        ++count;
        const auto direction = (collision->getIncidentObject()->getWorldPosition() -
                                collision->getReferenceObject()->getWorldPosition())
                                   .eval();
        require(
            collision->getNormal().allFinite() && collision->getNormal().dot(direction) >= -0.0001f,
            "Normals must orient by collider centers, including offsets");
        const auto& points = collision->getContactPoints();
        require(points.count > 0 && points.count <= 2,
                "Accepted geometry must have a bounded manifold");
        for (size_t i = 0; i < points.count; ++i) {
            require(std::isfinite(points.points[i].separation),
                    "Contact separation must be finite");
        }
    }

    int& count;
};

void circleBox(Eigen::Vector2f center, bool expected, float rotation = 0,
               Eigen::Vector2f offset = Eigen::Vector2f::Zero()) {
    int contacts = 0;
    platformator::Runtime runtime(physicsOnly());
    auto* box =
        runtime.createGameObject()->setRotation(rotation)->addComponent<BoxCollider>(20, 20);
    auto* circle = runtime.createGameObject()
                       ->setPosition(center)
                       ->addComponent<CircleCollider>(1)
                       ->addComponent<ScriptComponent>();
    circle->getComponent<CircleCollider>()->setOffset(offset);
    circle->getComponent<ScriptComponent>()->addBehavior(new Contact(contacts));
    runtime.simulateFrame(dt);
    require((contacts == 1) == expected, "Circle/box closest-point oracle disagrees at " +
                                             std::to_string(center.x()) + "," +
                                             std::to_string(center.y()));
}

void circleCircle(Eigen::Vector2f offset, bool expected) {
    int contacts = 0;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->addComponent<CircleCollider>(2)
                  ->addComponent<ScriptComponent>();
    runtime.createGameObject()->setPosition(offset)->addComponent<CircleCollider>(2);
    a->getComponent<ScriptComponent>()->addBehavior(new Contact(contacts));
    runtime.simulateFrame(dt);
    require((contacts == 1) == expected,
            "Circle distance oracle must distinguish AABB candidates from confirmed contact");
}

void roundedBoxGap() {
    // In double precision these OBBs have a 3e-5 separating gap. Float SAT
    // projections round to touching, but clipping must not publish an empty contact.
    int contacts = 0;
    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->setPosition({-431.325165f, 138.851532f})
                  ->setRotation(-0.81292206f)
                  ->addComponent<BoxCollider>(28, 28)
                  ->addComponent<ScriptComponent>();
    runtime.createGameObject()
        ->setPosition({-450.082489f, 161.533493f})
        ->setRotation(-2.28055906f)
        ->addComponent<BoxCollider>(28, 28);
    a->getComponent<ScriptComponent>()->addBehavior(new Contact(contacts));
    runtime.simulateFrame(dt);
    require(contacts == 0, "A rounded SAT gap cannot publish an empty contact manifold");
}

void exactCornerToCornerContact() {
    int contacts = 0;
    Eigen::Vector2f observedPoint = Eigen::Vector2f::Zero();
    uint32_t observedCount = 0;

    struct CornerProbe : test_support::Behavior {
        CornerProbe(int& contacts, Eigen::Vector2f& point, uint32_t& count)
            : contacts(contacts), point(point), count(count) {}

        void onCollisionEnter(const Collision* collision, Collider*, double) override {
            ++contacts;
            const auto& manifold = collision->getContactPoints();
            count = manifold.count;
            if (manifold.count > 0) {
                point = manifold.points[0].point.point;
            }
        }

        int& contacts;
        Eigen::Vector2f& point;
        uint32_t& count;
    };

    platformator::Runtime runtime(physicsOnly());
    auto* a = runtime.createGameObject()
                  ->setPosition({0.f, 0.f})
                  ->addComponent<BoxCollider>(20.f, 2.f)
                  ->addComponent<ScriptComponent>();
    runtime.createGameObject()->setPosition({11.f, 2.f})->addComponent<BoxCollider>(2.f, 2.f);
    a->getComponent<ScriptComponent>()->addBehavior(
        new CornerProbe(contacts, observedPoint, observedCount));
    runtime.simulateFrame(dt);
    require(contacts == 1 && observedCount == 1 &&
                (observedPoint - Eigen::Vector2f(10.f, 1.f)).norm() < 1e-4f,
            "Exact corner-to-corner box contact must preserve the true corner point instead of a "
            "center midpoint");
}

void parameters() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>();
    auto* circle =
        runtime.createGameObject()->addComponent<CircleCollider>(5)->getComponent<CircleCollider>();
    const std::function<void()> invalid[] = {
        [&] { object->getComponent<BoxCollider>()->setWidth(0); },
        [&] { object->getComponent<BoxCollider>()->setHeight(-1); },
        [&] {
            object->getComponent<BoxCollider>()->setWidth(std::numeric_limits<float>::infinity());
        },
        [&] {
            object->getComponent<Collider>()->setOffset(
                {std::numeric_limits<float>::quiet_NaN(), 0});
        },
        [&] { circle->setRadius(0); },
        [&] { object->setScale({1, 0}); },
        [&] { object->setScale({-1, 1}); },
        [&] { object->setPosition({std::numeric_limits<float>::infinity(), 0}); },
        [&] { object->setRotation(std::numeric_limits<float>::quiet_NaN()); },
        [&] { object->getComponent<Rigidbody>()->setMass(0); },
        [&] { object->getComponent<Rigidbody>()->setFriction(-1); },
        [&] { object->getComponent<Rigidbody>()->setRestitution(1.1f); },
        [&] {
            object->getComponent<Rigidbody>()->setVelocity(
                {0, std::numeric_limits<float>::quiet_NaN()});
        }};
    for (const auto& operation : invalid) {
        bool failed = false;
        try {
            operation();
        } catch (const std::invalid_argument&) {
            failed = true;
        }
        require(failed, "Invalid shape/body/transform inputs must reject at their boundary");
    }
    object->getComponent<Rigidbody>()->setBodyType(STATIC)->setMass(0);
    require(object->getComponent<Rigidbody>()->getInverseMass() == 0,
            "Static bodies have intentional zero inverse mass");
}

void unchangedProperties() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 30)->addComponent<Rigidbody>();
    auto* box = object->getComponent<BoxCollider>();
    auto* body = object->getComponent<Rigidbody>();
    body->setGravity(false);
    runtime.simulateFrame(dt);
    body->setIsSleeping(true);
    runtime.simulateFrame(dt);
    require(!box->getIsQueuedForSync(), "Fixture must start with no queued geometry update");
    box->setWidth(20);
    box->setHeight(30);
    box->setOffset({0, 0});
    body->setMass(body->getMass())
        ->setFriction(body->getFriction())
        ->setRestitution(body->getRestitution())
        ->setGravity(body->getGravity());
    require(body->getIsSleeping(), "Unchanged properties must not wake a body");
    require(!box->getIsQueuedForSync(), "Unchanged collider properties must not queue geometry");
    const float originalInertia = body->getMomentOfInertia();
    box->setWidth(40);
    require(box->getIsQueuedForSync() && body->getMomentOfInertia() > originalInertia,
            "A changed box dimension queues geometry and refreshes body inertia");
    runtime.simulateFrame(dt);
    require(!box->getIsQueuedForSync(), "Changed box geometry settles at the next synchronization");
    box->setOffset({2, -3});
    require(box->getIsQueuedForSync(), "A changed finite offset queues collider geometry");
    runtime.simulateFrame(dt);
    body->setVelocity({10, 0});
    require(!body->getIsSleeping(), "Motion assignment still wakes a sleeping body");
    body->setBodyType(KINEMATIC)->setVelocity({3, 0})->setForce({2, 0})->setTorque(4);
    body->setBodyType(KINEMATIC);
    require(body->getVelocity() == Eigen::Vector2f(3, 0) &&
                body->getForce() == Eigen::Vector2f(2, 0) && body->getTorque() == 4.0f,
            "Repeating a body type must preserve motion and applied forces");
    auto* circleObject =
        runtime.createGameObject()->setPosition({1000, 0})->addComponent<CircleCollider>(5);
    auto* circle = circleObject->getComponent<CircleCollider>();
    runtime.simulateFrame(dt);
    require(!circle->getIsQueuedForSync(),
            "Circle fixture must start with no queued geometry update");
    circle->setRadius(5);
    circle->setOffset({0, 0});
    require(!circle->getIsQueuedForSync(), "Unchanged radius must not queue geometry");
    circle->setRadius(7);
    require(circle->getIsQueuedForSync(), "A changed circle radius queues geometry");
    runtime.simulateFrame(dt);
    circle->setOffset({1, 2});
    require(circle->getIsQueuedForSync(), "A changed finite circle offset queues geometry");
}

void retiredBodyDoesNotChangeReplacementBounds() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<BoxCollider>(20, 20)->addComponent<Rigidbody>(
            DYNAMIC, false);
    auto* box = object->getComponent<BoxCollider>();
    auto* original = object->getComponent<Rigidbody>();
    runtime.simulateFrame(dt);

    runtime.simulateFrameWithCustomCallback(dt, [&](double) {
        object->addComponent<Rigidbody>(DYNAMIC, false);
        original->setBodyType(STATIC);
        box->setWidth(24);
    });

    require(
        box->hasNonStaticRigidbody() && box->getFatMaxX() > box->getTightMaxX(),
        "Changing a retired body type must preserve the dynamic replacement's broadphase margin");
}

void largeCoordinateBoxClipping() {
    platformator::Runtime runtime(physicsOnly());
    const float big = 100000.0f;
    size_t contactCount = 0;
    float separations[2] = {0.0f, 0.0f};

    struct Observer : test_support::Behavior {
        size_t& contactCount;
        float* separations;

        Observer(size_t& c, float* s) : contactCount(c), separations(s) {}

        void onCollisionEnter(const Collision* collision, Collider*, double) override {
            contactCount = collision->getContactPoints().count;
            for (size_t i = 0; i < contactCount && i < 2; ++i) {
                separations[i] = collision->getContactPoints().points[i].separation;
            }
        }
    };

    runtime.createGameObject()
        ->setPosition({big, big})
        ->addComponent<BoxCollider>(20.0f, 20.0f)
        ->addComponent<Rigidbody>(STATIC, false);
    auto* top = runtime.createGameObject()
                    ->setPosition({big, big - 19.5f})
                    ->addComponent<BoxCollider>(20.0f, 20.0f)
                    ->addComponent<Rigidbody>(STATIC, false)
                    ->addComponent<ScriptComponent>();
    top->getComponent<ScriptComponent>()->addBehavior(new Observer(contactCount, separations));
    runtime.simulateFrame(dt);

    require(contactCount == 2,
            "Large-coordinate face-face box contact must preserve both contact points");
    for (size_t i = 0; i < 2; ++i) {
        require(std::abs(separations[i] - (-0.5f)) < 1e-3f,
                "Large-coordinate clipping separation must remain accurate");
    }
}

void changedShapeWakesBody(bool resize) {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<CircleCollider>(5)->addComponent<Rigidbody>(
            DYNAMIC, false);
    runtime.createGameObject()
        ->setPosition({12, 0})
        ->addComponent<CircleCollider>(5)
        ->addComponent<Rigidbody>(STATIC, false);
    auto* body = object->getComponent<Rigidbody>();
    body->setIsSleeping(true);
    runtime.simulateFrame(dt);

    auto* circle = object->getComponent<CircleCollider>();
    if (resize) {
        circle->setRadius(10);
    } else {
        circle->setOffset({5, 0});
    }
    runtime.simulateFrame(dt);
    require(!body->getIsSleeping(),
            "A sleeping collider edited into an obstacle must wake immediately");
    runtime.simulateFrame(dt);
    require(!body->getIsSleeping() && object->getX() < 0,
            "A sleeping collider edited into an obstacle must wake and resolve the overlap");
}

void impulseWakeUsesVelocityDelta() {
    platformator::Runtime runtime(physicsOnly());
    auto* object =
        runtime.createGameObject()->addComponent<CircleCollider>(2)->addComponent<Rigidbody>(
            DYNAMIC, false);
    auto* body = object->getComponent<Rigidbody>();
    body->setMass(1000.0f);
    body->setIsSleeping(true);
    body->addImpulse({1.0f, 0.0f});  // deltaV = 0.001 <= WAKE_LINEAR_EPSILON
    require(body->getIsSleeping() && body->getVelocity().isZero(0),
            "A heavy sleeping body must stay asleep with zero velocity on a sub-threshold impulse");
    body->addImpulse({10.0f, 0.0f});  // deltaV = 0.01 > WAKE_LINEAR_EPSILON
    require(!body->getIsSleeping(),
            "An impulse producing above-threshold velocity must wake a sleeping body");
}

void rigidbodyAttachRemoveUpdatesFatBounds() {
    platformator::Runtime runtime(physicsOnly());
    auto* object = runtime.createGameObject()->addComponent<BoxCollider>(20.0f, 20.0f);
    auto* box = object->getComponent<BoxCollider>();
    runtime.simulateFrame(dt);
    require(!box->hasNonStaticRigidbody() && box->getFatMinX() == box->getTightMinX() &&
                box->getFatMaxX() == box->getTightMaxX(),
            "A collider without a rigidbody must publish tight broadphase bounds");

    object->addComponent<Rigidbody>(DYNAMIC, false);
    object->getComponent<Rigidbody>()->setVelocity({200.0f, 0.0f});
    runtime.simulateFrame(dt);
    require(box->hasNonStaticRigidbody() && box->getFatMaxX() > box->getTightMaxX() &&
                box->getFatMinX() < box->getTightMinX(),
            "Attaching a dynamic rigidbody must expand broadphase fat bounds");

    object->removeComponent(RIGID_BODY);
    require(!box->hasNonStaticRigidbody() && box->getFatMinX() == box->getTightMinX() &&
                box->getFatMaxX() == box->getTightMaxX() &&
                box->getFatMinY() == box->getTightMinY() &&
                box->getFatMaxY() == box->getTightMaxY(),
            "Removing a dynamic rigidbody must shrink broadphase bounds back to tight bounds");
}
}  // namespace

void boxCornersEdgesAndDeferredEdits() {
    auto nearVec = [](const Eigen::Vector2f& a, const Eigen::Vector2f& b, float eps = 1e-3f) {
        return (a - b).cwiseAbs().maxCoeff() <= eps;
    };
    auto expectedCorners = [](const Eigen::Vector2f& pos, float rot, const Eigen::Vector2f& scale,
                              const Eigen::Vector2f& offset, float w, float h,
                              Eigen::Vector2f& outC, Eigen::Vector2f& outXAxis,
                              Eigen::Vector2f& outYAxis) -> std::array<Eigen::Vector2f, 4> {
        const float c = std::cos(rot);
        const float s = std::sin(rot);
        outXAxis = {c, s};
        outYAxis = {-s, c};
        const Eigen::Vector2f rotatedOff{offset.x() * c - offset.y() * s,
                                         offset.x() * s + offset.y() * c};
        outC = pos + rotatedOff;
        const float hw = w * scale.x() * 0.5f;
        const float hh = h * scale.y() * 0.5f;
        const float hxX = c * hw;
        const float hxY = s * hw;
        const float hyX = -s * hh;
        const float hyY = c * hh;
        return {
            Eigen::Vector2f(outC.x() - hxX - hyX, outC.y() - hxY - hyY),  // TL
            Eigen::Vector2f(outC.x() + hxX - hyX, outC.y() + hxY - hyY),  // TR
            Eigen::Vector2f(outC.x() + hxX + hyX, outC.y() + hxY + hyY),  // BR
            Eigen::Vector2f(outC.x() - hxX + hyX, outC.y() - hxY + hyY),  // BL
        };
    };
    auto verifyBoxPose = [&](const BoxCollider* box, const Eigen::Vector2f& pos, float rot,
                             const Eigen::Vector2f& scale, const Eigen::Vector2f& offset, float w,
                             float h, const char* label) {
        Eigen::Vector2f expC, expX, expY;
        const auto expV = expectedCorners(pos, rot, scale, offset, w, h, expC, expX, expY);
        const auto gotV = box->getVertices();
        for (size_t i = 0; i < 4; ++i) {
            require(nearVec(gotV[i], expV[i], 1e-3f),
                    std::string(label) + ": vertex " + std::to_string(i) + " mismatch");
        }
        struct FaceSpec {
            int axis;
            bool positive;
            size_t i1;
            size_t i2;
            EdgeNumber tag;
            Eigen::Vector2f tangent;
        };
        const std::array<FaceSpec, 4> faces = {{
            {0, true, 1, 2, EDGE4, expY},
            {0, false, 3, 0, EDGE2, -expY},
            {1, true, 2, 3, EDGE3, -expX},
            {1, false, 0, 1, EDGE1, expX},
        }};
        for (const auto& f : faces) {
            Eigen::Vector2f tangent = Eigen::Vector2f::Zero();
            const Edge e = box->getFaceEdge(f.axis, f.positive, &tangent);
            const Edge eNoTan = box->getFaceEdge(f.axis, f.positive);
            require(e.edgeNumber == f.tag && eNoTan.edgeNumber == f.tag,
                    std::string(label) + ": face edge tag mismatch");
            require(nearVec(e.v1, expV[f.i1]) && nearVec(e.v2, expV[f.i2]) &&
                        nearVec(eNoTan.v1, expV[f.i1]) && nearVec(eNoTan.v2, expV[f.i2]),
                    std::string(label) + ": face edge endpoints mismatch");
            require(nearVec(tangent, f.tangent, 1e-5f),
                    std::string(label) + ": face edge unit tangent mismatch");
        }
    };

    // 1. Arbitrary rotation, nonuniform scale, offset, and exact face edges / tangents.
    {
        platformator::Runtime runtime(physicsOnly());
        const Eigen::Vector2f pos{12.5f, -7.25f};
        const float rot = 0.73f;
        const Eigen::Vector2f scale{2.5f, 1.5f};
        const Eigen::Vector2f offset{3.0f, -2.0f};
        auto* obj = runtime.createGameObject()
                        ->setPosition(pos)
                        ->setRotation(rot)
                        ->setScale(scale)
                        ->addComponent<BoxCollider>(14.0f, 8.0f);
        auto* box = obj->getComponent<BoxCollider>();
        box->setOffset(offset);
        runtime.simulateFrame(dt);
        verifyBoxPose(box, pos, rot, scale, offset, 14.0f, 8.0f, "rotated/scaled/offset");

        // 2. Deferred shape edits must NOT leak into published vertices/edges before physics runs.
        const Eigen::Vector2f nextPos{20.0f, -3.0f};
        const float nextRot = -1.1f;
        const Eigen::Vector2f nextScale{1.2f, 3.0f};
        const Eigen::Vector2f nextOffset{-1.5f, 4.0f};
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            obj->setPosition(nextPos);
            obj->setRotation(nextRot);
            obj->setScale(nextScale);
            box->setOffset(nextOffset);
            box->setWidth(18.0f);
            box->setHeight(6.0f);
            verifyBoxPose(box, pos, rot, scale, offset, 14.0f, 8.0f, "deferred before commit");
        });
        verifyBoxPose(box, nextPos, nextRot, nextScale, nextOffset, 18.0f, 6.0f,
                      "deferred after commit");

        // 3. Rejected preparation must preserve previous published corners/edges until retry.
        bool rejected = false;
        try {
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                obj->setPosition({1e14f, 0.0f});
                obj->setRotation(0.25f);
                box->setWidth(30.0f);
            });
        } catch (const std::out_of_range&) {
            rejected = true;
        }
        require(rejected, "Out-of-range box edit must fail preparation");
        verifyBoxPose(box, nextPos, nextRot, nextScale, nextOffset, 18.0f, 6.0f,
                      "rejected batch preserves published pose");
        obj->setPosition({45.0f, 15.0f});
        runtime.simulateFrame(dt);
        verifyBoxPose(box, {45.0f, 15.0f}, 0.25f, nextScale, nextOffset, 30.0f, 6.0f,
                      "retry after rejected batch");
    }

    // 4. Large coordinates and repeated translation (no accumulated corner drift).
    {
        platformator::Runtime runtime(physicsOnly());
        const Eigen::Vector2f start{100000.0f, -80000.0f};
        auto* obj = runtime.createGameObject()
                        ->setPosition(start)
                        ->setRotation(0.42f)
                        ->setScale({1.5f, 2.0f})
                        ->addComponent<BoxCollider>(12.0f, 10.0f)
                        ->addComponent<Rigidbody>(DYNAMIC, false);
        auto* box = obj->getComponent<BoxCollider>();
        box->setOffset({2.0f, 1.0f});
        obj->getComponent<Rigidbody>()->setVelocity({120.0f, -60.0f});
        for (int step = 0; step < 120; ++step) {
            runtime.simulateFrame(dt);
        }
        verifyBoxPose(box, obj->getPosition(), obj->getRotation(), obj->getScale(), {2.0f, 1.0f},
                      12.0f, 10.0f, "large-coord repeated translation");
    }

    // 5. Real box-box contact reference edge and exact persistent contact feature keys.
    {
        platformator::Runtime runtime(physicsOnly());
        uint32_t contactCount = 0;
        std::array<Eigen::Vector2f, 2> contactPoints = {Eigen::Vector2f::Zero(),
                                                        Eigen::Vector2f::Zero()};
        std::array<uint32_t, 2> featureKeys = {0, 0};
        struct FeatureProbe final : test_support::Behavior {
            uint32_t& contactCount;
            std::array<Eigen::Vector2f, 2>& contactPoints;
            std::array<uint32_t, 2>& featureKeys;
            FeatureProbe(uint32_t& c, std::array<Eigen::Vector2f, 2>& p,
                         std::array<uint32_t, 2>& k)
                : contactCount(c), contactPoints(p), featureKeys(k) {}
            void onCollisionEnter(const Collision* collision, Collider*, double) override {
                const auto& m = collision->getContactPoints();
                contactCount = m.count;
                for (size_t i = 0; i < m.count && i < 2; ++i) {
                    contactPoints[i] = m.points[i].point.point;
                    featureKeys[i] = m.points[i].point.feature.key;
                }
            }
        };
        runtime.createGameObject()
            ->setPosition({0.0f, 0.0f})
            ->addComponent<BoxCollider>(20.0f, 20.0f)
            ->addComponent<Rigidbody>(STATIC, false);
        auto* right = runtime.createGameObject()
                          ->setPosition({19.5f, 0.0f})
                          ->addComponent<BoxCollider>(20.0f, 20.0f)
                          ->addComponent<Rigidbody>(STATIC, false)
                          ->addComponent<ScriptComponent>();
        right->getComponent<ScriptComponent>()->addBehavior(
            new FeatureProbe(contactCount, contactPoints, featureKeys));
        runtime.simulateFrame(dt);
        // Expected box-box X-axis contact (left ref, right inc): exact point-to-key pairs.
        const uint32_t expectedTopKey = makeContactFeature(NO_EDGE, NO_EDGE, EDGE3, EDGE2).key;
        const uint32_t expectedBottomKey = makeContactFeature(NO_EDGE, NO_EDGE, EDGE1, EDGE2).key;
        const Eigen::Vector2f expectedTopPoint{9.5f, 10.0f};
        const Eigen::Vector2f expectedBottomPoint{9.5f, -10.0f};
        const bool directOrder =
            nearVec(contactPoints[0], expectedTopPoint, 1e-5f) &&
            featureKeys[0] == expectedTopKey &&
            nearVec(contactPoints[1], expectedBottomPoint, 1e-5f) &&
            featureKeys[1] == expectedBottomKey;
        const bool swappedOrder =
            nearVec(contactPoints[0], expectedBottomPoint, 1e-5f) &&
            featureKeys[0] == expectedBottomKey &&
            nearVec(contactPoints[1], expectedTopPoint, 1e-5f) &&
            featureKeys[1] == expectedTopKey;
        require(contactCount == 2 && (directOrder || swappedOrder),
                "Box-box contact must match exact expected incident points and feature keys");
    }
}

void boxSubclassAndCircleScratchReuse() {
    struct CustomBox : BoxCollider {
        explicit CustomBox(float w, float h) : BoxCollider(nullptr, w, h) {}
        int extraTag = 42;
    };

    auto nearVec = [](const Eigen::Vector2f& a, const Eigen::Vector2f& b, float eps = 1e-4f) {
        return (a - b).cwiseAbs().maxCoeff() <= eps;
    };

    auto verifyBox = [&nearVec](const CustomBox* box, const GameObject* obj, float w, float h,
                                const Eigen::Vector2f& pos, float rot, const Eigen::Vector2f& scale,
                                const Eigen::Vector2f& offset) {
        const float c = std::cos(rot);
        const float s = std::sin(rot);
        const Eigen::Vector2f center =
            pos + Eigen::Vector2f(offset.x() * c - offset.y() * s, offset.x() * s + offset.y() * c);
        const float hw = w * scale.x() * 0.5f;
        const float hh = h * scale.y() * 0.5f;
        const float hxX = c * hw;
        const float hxY = s * hw;
        const float hyX = -s * hh;
        const float hyY = c * hh;
        const float ex = std::abs(hxX) + std::abs(hyX);
        const float ey = std::abs(hxY) + std::abs(hyY);
        const std::array<Eigen::Vector2f, 4> expectedVerts = {{
            {center.x() - hxX - hyX, center.y() - hxY - hyY},
            {center.x() + hxX - hyX, center.y() + hxY - hyY},
            {center.x() + hxX + hyX, center.y() + hxY + hyY},
            {center.x() - hxX + hyX, center.y() - hxY + hyY},
        }};
        require(box->extraTag == 42 && box->getColliderType() == ColliderType::BoxCollider,
                "BoxCollider subclass identity/tag must be preserved");
        require(box->getGameObject() == obj, "BoxCollider subclass must attach to GameObject");
        require(nearVec(box->getCachedWorldPosition(), center, 1e-4f),
                "BoxCollider subclass cachedWorldPosition mismatch");
        require(std::fabs(box->getPublishedHalfWidth() - hw) < 1e-5f &&
                    std::fabs(box->getPublishedHalfHeight() - hh) < 1e-5f,
                "BoxCollider subclass published half extents mismatch");
        require(nearVec(box->getPublishedXAxis(), {c, s}, 1e-5f),
                "BoxCollider subclass published xAxis mismatch");
        const auto& verts = box->getVertices();
        for (size_t i = 0; i < 4; ++i) {
            require(nearVec(verts[i], expectedVerts[i], 1e-4f),
                    "BoxCollider subclass published vertex mismatch");
        }
        require(std::fabs(box->getTightMinX() - (center.x() - ex)) < 1e-4f &&
                    std::fabs(box->getTightMaxX() - (center.x() + ex)) < 1e-4f &&
                    std::fabs(box->getTightMinY() - (center.y() - ey)) < 1e-4f &&
                    std::fabs(box->getTightMaxY() - (center.y() + ey)) < 1e-4f,
                "BoxCollider subclass tight bounds mismatch");
    };

    auto verifyCircle = [&nearVec](const CircleCollider* circle, float r,
                                   const Eigen::Vector2f& pos, float rot,
                                   const Eigen::Vector2f& scale, const Eigen::Vector2f& offset) {
        const float c = std::cos(rot);
        const float s = std::sin(rot);
        const Eigen::Vector2f center =
            pos + Eigen::Vector2f(offset.x() * c - offset.y() * s, offset.x() * s + offset.y() * c);
        const float sr = r * std::max(scale.x(), scale.y());
        require(circle->getColliderType() == ColliderType::CircleCollider,
                "CircleCollider tag mismatch");
        require(nearVec(circle->getCachedWorldPosition(), center, 1e-4f),
                "CircleCollider cachedWorldPosition mismatch");
        require(std::fabs(circle->getPublishedRadius() - sr) < 1e-5f &&
                    std::fabs(circle->getRadius() - sr) < 1e-5f,
                "CircleCollider scaled/published radius mismatch");
        require(std::fabs(circle->getTightMinX() - (center.x() - sr)) < 1e-4f &&
                    std::fabs(circle->getTightMaxX() - (center.x() + sr)) < 1e-4f &&
                    std::fabs(circle->getTightMinY() - (center.y() - sr)) < 1e-4f &&
                    std::fabs(circle->getTightMaxY() - (center.y() + sr)) < 1e-4f,
                "CircleCollider tight bounds mismatch");
    };

    // Verify detached getters before attaching.
    CircleCollider detachedCircle;
    detachedCircle.setRadius(3.5f);
    require(std::fabs(detachedCircle.getRadius() - 3.5f) < 1e-6f,
            "Detached CircleCollider::getRadius must return unscaled radius");

    platformator::Runtime runtime(physicsOnly());
    auto* boxObj = runtime.createGameObject();
    auto* box = new CustomBox(10.0f, 6.0f);
    box->setOffset({3.0f, -1.0f});
    boxObj->setPosition({12.0f, -8.0f})->setRotation(0.5f)->setScale({2.0f, 0.5f});
    boxObj->addComponent(static_cast<Component*>(box));

    auto* circleObj = runtime.createGameObject();
    circleObj->setPosition({-10.0f, 14.0f})->setRotation(0.9f)->setScale({1.5f, 3.0f});
    auto* circle = circleObj->addComponent<CircleCollider>(4.0f)->getComponent<CircleCollider>();
    circle->setOffset({2.0f, 1.0f});

    runtime.simulateFrame(dt);
    verifyBox(box, boxObj, 10.0f, 6.0f, {12.0f, -8.0f}, 0.5f, {2.0f, 0.5f}, {3.0f, -1.0f});
    verifyCircle(circle, 4.0f, {-10.0f, 14.0f}, 0.9f, {1.5f, 3.0f}, {2.0f, 1.0f});

    // Step 2: box only (fills scratch slot 0 with BoxFrame).
    boxObj->setPosition({20.0f, 5.0f})->setRotation(-0.4f)->setScale({3.0f, 0.75f});
    box->setOffset({-1.5f, 2.5f});
    runtime.simulateFrame(dt);
    verifyBox(box, boxObj, 10.0f, 6.0f, {20.0f, 5.0f}, -0.4f, {3.0f, 0.75f}, {-1.5f, 2.5f});
    verifyCircle(circle, 4.0f, {-10.0f, 14.0f}, 0.9f, {1.5f, 3.0f}, {2.0f, 1.0f});

    // Step 3: circle only (reuses scratch slot 0 with float radius).
    circleObj->setPosition({-5.0f, -12.0f})->setRotation(1.3f)->setScale({2.5f, 1.25f});
    circle->setOffset({-2.0f, 3.0f});
    runtime.simulateFrame(dt);
    verifyBox(box, boxObj, 10.0f, 6.0f, {20.0f, 5.0f}, -0.4f, {3.0f, 0.75f}, {-1.5f, 2.5f});
    verifyCircle(circle, 4.0f, {-5.0f, -12.0f}, 1.3f, {2.5f, 1.25f}, {-2.0f, 3.0f});

    // Step 4: circle then box (reuses slots 0 and 1 in reversed order).
    circleObj->setPosition({-18.0f, 7.0f})->setRotation(-0.7f)->setScale({0.75f, 2.25f});
    circle->setOffset({1.0f, -2.5f});
    boxObj->setPosition({35.0f, -14.0f})->setRotation(1.1f)->setScale({1.25f, 2.5f});
    box->setOffset({0.5f, -3.0f});
    runtime.simulateFrame(dt);
    verifyCircle(circle, 4.0f, {-18.0f, 7.0f}, -0.7f, {0.75f, 2.25f}, {1.0f, -2.5f});
    verifyBox(box, boxObj, 10.0f, 6.0f, {35.0f, -14.0f}, 1.1f, {1.25f, 2.5f}, {0.5f, -3.0f});

    // Step 5: box then circle (reuses slots 0 and 1 back in original order).
    boxObj->setPosition({-22.0f, -3.0f})->setRotation(0.25f)->setScale({2.0f, 1.0f});
    box->setOffset({2.0f, 0.5f});
    circleObj->setPosition({9.0f, 21.0f})->setRotation(0.4f)->setScale({3.5f, 1.5f});
    circle->setOffset({-0.5f, 1.5f});
    runtime.simulateFrame(dt);
    verifyBox(box, boxObj, 10.0f, 6.0f, {-22.0f, -3.0f}, 0.25f, {2.0f, 1.0f}, {2.0f, 0.5f});
    verifyCircle(circle, 4.0f, {9.0f, 21.0f}, 0.4f, {3.5f, 1.5f}, {-0.5f, 1.5f});
}

int main() {
    headlessEnvironment();
    try {
        collisionNormalsStartAtZero();
        circleBox({10.95f, 10.4f}, false);
        circleBox({10.5f, 10.5f}, true);
        circleBox({0, 0}, true);
        circleBox({10.5f, 0}, true);
        circleBox({0, 14}, true, 0.7853981634f);
        circleBox({-100, 0}, true, 0, {110, 0});
        circleCircle({3, 3}, false);
        circleCircle({2, 2}, true);
        circleCircle({4, 0}, true);
        circleCircle({0, 0}, true);
        roundedBoxGap();
        exactCornerToCornerContact();
        parameters();
        unchangedProperties();
        retiredBodyDoesNotChangeReplacementBounds();
        largeCoordinateBoxClipping();
        changedShapeWakesBody(true);
        changedShapeWakesBody(false);
        impulseWakeUsesVelocityDelta();
        rigidbodyAttachRemoveUpdatesFatBounds();
        boxCornersEdgesAndDeferredEdits();
        boxSubclassAndCircleScratchReuse();
        std::cout << "[PASS] geometry and numeric boundaries\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
