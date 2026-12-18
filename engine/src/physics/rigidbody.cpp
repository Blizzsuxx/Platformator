#include "platformator/rigidbody.h"

#include <cassert>
#include <numbers>
#include <ranges>
#include <span>

#include "core/constants.h"
#include "core/inputvalidation.h"
#include "core/runtimeaccess.h"
#include "physics/physicsmanager.h"
#include "platformator/boxcollider.h"
#include "platformator/circlecollider.h"

Rigidbody::Rigidbody() : Rigidbody(nullptr, BodyType::DYNAMIC, true) {}

Rigidbody::Rigidbody(GameObject* gameObject) : Rigidbody(gameObject, BodyType::DYNAMIC, true) {}

Rigidbody::Rigidbody(GameObject* gameObject, BodyType bodyType, bool gravity)
    : Component(gameObject, ComponentType::RIGID_BODY),
      velocity(0.0f, 0.0f),
      angularVelocity(0.0f),
      inverseMass(1.0f),
      inverseMomentOfInertia(1.0f),
      friction(1.0f),
      restitution(0.0f),
      bodyType(bodyType),
      gravity(gravity),
      sleeping(false),
      force(0.0f, 0.0f),
      torque(0.0f),
      mass(1.0f),
      sleepTimer(0.0) {
    refreshMassProperties();
}

Rigidbody::~Rigidbody() {
    assert(activeBodyIndex == INVALID_INDEX && participationQueueIndex == INVALID_INDEX);
    assert(islandId == ColliderPair::INVALID_ISLAND_ID && islandBodyIndex == INVALID_INDEX);
}

static_assert(sizeof(Rigidbody) <= 152, "Rigidbody layout regressed past compact CL1/CL2 packing");

Component* Rigidbody::clone() const {
    auto cloned = std::make_unique<Rigidbody>();
    cloned->setBodyType(bodyType);
    cloned->setGravity(gravity);
    cloned->setVelocity(velocity);
    cloned->setForce(force);
    cloned->setMass(mass);
    cloned->setAngularVelocity(angularVelocity);
    cloned->setTorque(torque);
    cloned->setFriction(friction);
    cloned->setRestitution(restitution);
    return cloned.release();
}

void Rigidbody::refreshMassProperties() {
    inverseMass = bodyType == DYNAMIC ? 1.0f / mass : 0.0f;
    refreshMomentOfInertiaCache();
}

float Rigidbody::getMomentOfInertia() const {
    if (mass <= 0.0f) {
        return 0.0f;
    }

    GameObject* gameObject = getGameObject();
    if (gameObject == nullptr) {
        return 1.0f;
    }

    Collider* collider = gameObject->getComponent<Collider>();
    if (collider == nullptr) {
        return 1.0f;
    }

    switch (collider->getColliderType()) {
        case ColliderType::BoxCollider: {
            const auto* boxCollider = static_cast<const BoxCollider*>(collider);
            float width = boxCollider->getWidth();
            float height = boxCollider->getHeight();
            return mass * (width * width + height * height) / 12.0f;
        }
        case ColliderType::CircleCollider: {
            const auto* circleCollider = static_cast<const CircleCollider*>(collider);
            float radius = circleCollider->getRadius();
            return 0.5f * mass * radius * radius;
        }
        default:
            return 1.0f;
    }
}

void Rigidbody::refreshMomentOfInertiaCache() {
    const float inertia = getMomentOfInertia();
    inverseMomentOfInertia =
        (bodyType == BodyType::DYNAMIC && inertia > 0.0f) ? 1.0f / inertia : 0.0f;
}

bool Rigidbody::wakeOrIgnore(const Eigen::Vector2f& linear) {
    if (!sleeping) {
        return false;
    }
    if (linear.squaredNorm() <= WAKE_LINEAR_EPSILON_SQUARED) {
        return true;
    }
    wakeUp();
    return false;
}

bool Rigidbody::wakeOrIgnore(float angular) {
    if (!sleeping) {
        return false;
    }
    if (std::abs(angular) <= WAKE_ANGULAR_EPSILON) {
        return true;
    }
    wakeUp();
    return false;
}

// Setters
Rigidbody* Rigidbody::setVelocity(const Eigen::Vector2f& velocity) {
    platformator_detail::finite(velocity, "body.velocity");
    if (bodyType == BodyType::STATIC || wakeOrIgnore(velocity) || this->velocity == velocity) {
        return this;
    }
    const bool wasMoving = isMovingKinematic();
    this->velocity = velocity;
    if (wasMoving != isMovingKinematic()) {
        queueParticipationChange();
    }
    return this;
}

Rigidbody* Rigidbody::setForce(const Eigen::Vector2f& force) {
    platformator_detail::finite(force, "body.force");
    if (wakeOrIgnore(force)) {
        return this;
    }
    this->force = force;
    return this;
}

Rigidbody* Rigidbody::addForce(const Eigen::Vector2f& force) {
    platformator_detail::finite(force, "body.force");
    if (wakeOrIgnore(force)) {
        return this;
    }
    this->force += force;
    return this;
}

Rigidbody* Rigidbody::setMass(const float mass) {
    platformator_detail::nonnegative(mass, "body.mass");
    if (bodyType == DYNAMIC && mass == 0) {
        throw std::invalid_argument("Dynamic body mass must be positive");
    }
    if (this->mass == mass) {
        return this;
    }
    this->mass = mass;
    wakeUp();
    refreshMassProperties();
    return this;
}

Rigidbody* Rigidbody::setAngularVelocity(const float angularVelocity) {
    platformator_detail::finite(angularVelocity, "body.angularVelocity");
    if (bodyType == BodyType::STATIC || wakeOrIgnore(angularVelocity) ||
        this->angularVelocity == angularVelocity) {
        return this;
    }
    const bool wasMoving = isMovingKinematic();
    this->angularVelocity = angularVelocity;
    if (wasMoving != isMovingKinematic()) {
        queueParticipationChange();
    }
    return this;
}

Rigidbody* Rigidbody::setTorque(const float torque) {
    platformator_detail::finite(torque, "body.torque");
    if (wakeOrIgnore(torque)) {
        return this;
    }
    this->torque = torque;
    return this;
}

Rigidbody* Rigidbody::setFriction(const float friction) {
    platformator_detail::nonnegative(friction, "body.friction");
    if (this->friction == friction) {
        return this;
    }
    this->friction = friction;
    wakeUp();
    return this;
}

Rigidbody* Rigidbody::setRestitution(const float restitution) {
    platformator_detail::nonnegative(restitution, "body.restitution");
    if (restitution > 1) {
        throw std::invalid_argument("body.restitution must be <= 1");
    }
    if (this->restitution == restitution) {
        return this;
    }
    this->restitution = restitution;
    wakeUp();
    return this;
}

Rigidbody* Rigidbody::setBodyType(const BodyType bodyType) {
    if (this->bodyType == bodyType) {
        return this;
    }
    if (bodyType == DYNAMIC) {
        platformator_detail::positive(mass, "dynamic mass");
    }
    this->bodyType = bodyType;
    // Every type transition clears accumulated forces. Only static bodies lose velocity.
    force.setZero();
    torque = 0.0f;
    if (bodyType != DYNAMIC) {
        sleeping = false;
        sleepTimer = 0.0;
    }
    if (bodyType == STATIC) {
        velocity.setZero();
        angularVelocity = 0.0f;
    }
    refreshMassProperties();
    queueParticipationChange();
    if (auto* object = getGameObject()) {
        if (auto* collider = object->getComponent<Collider>();
            collider && collider->getAttachedRigidbody() == this) {
            collider->updateAttachedRigidbody(this);
        }
    }
    return this;
}

Rigidbody* Rigidbody::setGravity(const bool gravity) {
    if (this->gravity == gravity) {
        return this;
    }
    this->gravity = gravity;
    wakeUp();
    setSleepTimer(0.0);
    return this;
}

void Rigidbody::integrateForces(double timeDelta, const Eigen::Vector2f& gravityVector) {
    angularVelocity += torque * timeDelta * inverseMomentOfInertia;
    velocity +=
        timeDelta * (force * inverseMass + (gravity ? gravityVector : Eigen::Vector2f::Zero()));
}

uint8_t Rigidbody::integrateLocal(double timeDelta) {
    return integrateDelta(static_cast<float>(velocity.x() * timeDelta),
                          static_cast<float>(velocity.y() * timeDelta),
                          static_cast<float>(static_cast<double>(angularVelocity) * timeDelta));
}

uint8_t Rigidbody::integrateDelta(float dx, float dy, float dAngle) {
    force.setZero();
    torque = 0.0f;

    const bool translated = dx != 0.0f || dy != 0.0f;
    const bool rotated = dAngle != 0.0f;
    if (!translated && !rotated) {
        return 0;
    }
    auto* object = getGameObject();
    if (translated) {
        object->position.x() += dx;
        object->position.y() += dy;
    }
    if (rotated) {
        constexpr double twoPi = 2.0 * std::numbers::pi;
        const double nextRotation =
            static_cast<double>(object->rotation) + static_cast<double>(dAngle);
        object->rotation = static_cast<float>((nextRotation > -twoPi && nextRotation < twoPi)
                                                  ? nextRotation
                                                  : std::fmod(nextRotation, twoPi));
        object->sinRotation = std::sin(object->rotation);
        object->cosRotation = std::cos(object->rotation);
    }
    return (translated ? INTEGRATE_TRANSLATED : 0) | (rotated ? INTEGRATE_ROTATED : 0);
}

Rigidbody* Rigidbody::addImpulse(const Eigen::Vector2f& impulse) {
    platformator_detail::finite(impulse, "body.impulse");
    auto* object = getGameObject();
    if (bodyType != BodyType::DYNAMIC || object == nullptr || !object->getActive()) {
        return this;
    }

    this->setVelocity(this->getVelocity() + impulse * this->getInverseMass());
    return this;
}

Rigidbody* Rigidbody::setIsSleeping(bool sleeping) {
    if (sleeping && bodyType != BodyType::DYNAMIC) {
        return this;
    }
    if (this->sleeping == sleeping) {
        return this;
    }

    this->sleeping = sleeping;
    queueParticipationChange();

    if (sleeping) {
        velocity.setZero();
        force.setZero();
        angularVelocity = 0.0f;
        torque = 0.0f;
    }

    sleepTimer = 0.0;
    return this;
}

void Rigidbody::queueParticipationChange() {
    // Setters affecting active lists coalesce here. Awake dynamic solver impulses need no refresh.
    if (getIsRegisteredInPhysicsManager()) {
        platformator_detail::RuntimeAccess::physicsManager()->queueBodyParticipationChange(this);
    }
}

Rigidbody* Rigidbody::wakeUp() {
    return setIsSleeping(false);
}

Rigidbody* Rigidbody::setSleepTimer(double sleepTimer) {
    platformator_detail::nonnegative(sleepTimer, "body.sleepTimer");
    this->sleepTimer = sleepTimer;
    return this;
}

auto Rigidbody::supportContacts() const {
    std::span<ColliderPair* const> candidates;
    if (bodyType != STATIC && PhysicsManager::isActiveSolverBody(this)) {
        const auto* collider = getGameObject()->getComponent<Collider>();
        if (collider && collider->getAttachedRigidbody() == this &&
            collider->getIsRegisteredInPhysicsManager()) {
            candidates = collider->adjacentPairs;
        }
    }

    const auto supportsBody = [this](const ColliderPair* pair) {
        const auto* contact = pair->getCollision();
        if (!contact || pair->getObjectA()->isRetired() || pair->getObjectB()->isRetired()) {
            return false;
        }
        const auto response = contact->getResolutionType();
        if (response != Collision::DYNAMIC && response != Collision::KINEMATIC) {
            return false;
        }
        // The normal points from the reference collider toward the incident collider.
        const bool reference = contact->getReferenceObject()->getAttachedRigidbody() == this;
        const auto& normal = contact->getNormal();
        const auto* physics = platformator_detail::RuntimeAccess::physicsManager();
        return qualifiesAsSupportContact(reference ? -normal : normal,
                                         physics->getGravityVectorNormalized());
    };
    return candidates | std::views::filter(supportsBody);
}

bool Rigidbody::hasSupportContact() const {
    return !supportContacts().empty();
}

size_t Rigidbody::getSupportContactCount() const {
    return static_cast<size_t>(std::ranges::distance(supportContacts()));
}

bool Rigidbody::qualifiesAsSupportContact(const Eigen::Vector2f& contactDirectionNormal,
                                          const Eigen::Vector2f& gravityVectorNormal) const {
    if (bodyType == BodyType::STATIC) {
        return false;
    }

    return contactDirectionNormal.dot(-gravityVectorNormal) >= SUPPORT_NORMAL_THRESHOLD;
}
