#include <SDL3/SDL_surface.h>
#include <oneapi/tbb/global_control.h>
#include <platformator/boxcollider.h>
#include <platformator/rigidbody.h>
#include <platformator/scriptcomponent.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/constants.h"
#include "render_culling_fixture.h"
#include "runtime_work_probe.h"
#include "test_support.h"

namespace {
using platformator_test::SpriteIdentity;
using render_culling_test::FixtureTexture;
using render_culling_test::RenderCullingFixture;
using render_culling_test::SpriteRecord;

struct LateEdit final : test_support::Behavior {
    bool armed = false;
    bool applied = false;

    void lateUpdate(double) override {
        if (!armed || applied) {
            return;
        }
        applied = true;
        auto* object = getGameObject();
        object->setPosition(object->getPosition() + Eigen::Vector2f{3.0f, -2.0f});
        object->setRotation(object->getRotation() + 0.31f);
        object->getComponent<Sprite>()->setWidth(23.0f);
        object->getComponent<Sprite>()->setHeight(18.0f);
        object->getComponent<Sprite>()->setFlip(SDL_FLIP_HORIZONTAL);
    }
};

struct RenderCapture {
    uint64_t imageHash = 14695981039346656037ull;
    int width = 0;
    int height = 0;

    static void beforePresent(SDL_Renderer* renderer, int width, int height, void* context) {
        auto* capture = static_cast<RenderCapture*>(context);
        capture->width = width;
        capture->height = height;
        SDL_Surface* raw = SDL_RenderReadPixels(renderer, nullptr);
        if (raw == nullptr) {
            throw std::runtime_error(std::string("Worker readback failed: ") + SDL_GetError());
        }
        SDL_Surface* pixels = raw;
        if (raw->format != SDL_PIXELFORMAT_RGBA32) {
            pixels = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
            SDL_DestroySurface(raw);
            if (pixels == nullptr) {
                throw std::runtime_error(std::string("Worker readback conversion failed: ") +
                                         SDL_GetError());
            }
        }
        if (pixels->w != width || pixels->h != height) {
            SDL_DestroySurface(pixels);
            throw std::runtime_error("Worker readback dimensions changed unexpectedly");
        }
        if (SDL_MUSTLOCK(pixels) && !SDL_LockSurface(pixels)) {
            SDL_DestroySurface(pixels);
            throw std::runtime_error(std::string("Worker readback lock failed: ") + SDL_GetError());
        }
        const auto* bytes = static_cast<const uint8_t*>(pixels->pixels);
        for (int row = 0; row < height; ++row) {
            for (int column = 0; column < width * 4; ++column) {
                capture->imageHash ^= bytes[static_cast<size_t>(row) * pixels->pitch + column];
                capture->imageHash *= 1099511628211ull;
            }
        }
        if (SDL_MUSTLOCK(pixels)) {
            SDL_UnlockSurface(pixels);
        }
        SDL_DestroySurface(pixels);
    }
};

struct BodyState {
    Eigen::Vector2f position;
    float rotation = 0.0f;
    std::optional<std::array<Eigen::Vector2f, 4>> colliderVertices;
};

struct Result {
    RenderCapture image;
    std::vector<SpriteIdentity> submissions;
    std::vector<BodyState> bodies;
    platformator_test::WorkCounters work;
    size_t callbackOffMainThread = 0;
};

struct IdentityContext {
    RenderCullingFixture* fixture = nullptr;
    std::thread::id owner;
    bool resolvedOffOwner = false;
};

bool resolveIdentity(const Sprite* sprite, SpriteIdentity& identity, void* context) {
    auto* observation = static_cast<IdentityContext*>(context);
    observation->resolvedOffOwner |= std::this_thread::get_id() != observation->owner;
    return observation->fixture->resolveIdentity(sprite, identity);
}

Result runWorkerFrame(size_t workers, bool enableCulling) {
    test_support::headlessEnvironment();
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    RenderCullingFixture fixture(320, 240, 320.0f, 240.0f, enableCulling);
    constexpr size_t population = 48;
    fixture.reserveSprites(population);
    std::vector<Rigidbody*> bodies;
    bodies.reserve(population);
    for (size_t index = 0; index < population; ++index) {
        const float x = index == 3 ? 100000000.0f : 35.0f + static_cast<float>(index) * 48.0f;
        auto& record = fixture.addSprite(
            index, 0, x, 70.0f + static_cast<float>(index % 4) * 42.0f, 16.0f, 14.0f,
            index % 2 == 0 ? FixtureTexture::BlackSquare : FixtureTexture::RedCircle);
        record.object->addComponent<BoxCollider>(18.0f, 16.0f);
        bodies.push_back(
            record.object->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>());
    }
    fixture.record(4).object->addComponent<ScriptComponent>();
    auto* lateEdit =
        fixture.record(4).object->getComponent<ScriptComponent>()->addBehavior(new LateEdit);
    auto* late = dynamic_cast<LateEdit*>(lateEdit);
    test_support::require(late != nullptr, "Could not attach the late-update render mutation");

    // Prepare the cache before physics starts publishing worker results.
    test_support::require(fixture.runtime().simulateAndRenderFrame(test_support::dt),
                          "Worker fixture warmup frame did not render");
    late->armed = true;
    for (size_t index = 0; index < population; ++index) {
        if (index == 1) {
            bodies[index]->setAngularVelocity(2.25f);  // Pure rotation.
        } else if (index == 3) {
            bodies[index]->setVelocity(
                {1.0f, 0.0f});  // Translation rounds away at this world coordinate.
            bodies[index]->setAngularVelocity(0.8f);
        } else {
            bodies[index]->setVelocity({8.0f + static_cast<float>(index % 5), 0.0f});
            if (index == 2) {
                bodies[index]->setAngularVelocity(-1.7f);  // Combined translation and rotation.
            }
        }
    }

    Result result;
    result.submissions.reserve(population);
    platformator_test::RenderObservation observation;
    IdentityContext identityContext{&fixture, std::this_thread::get_id(), false};
    observation.identityContext = &identityContext;
    observation.resolveIdentity = &resolveIdentity;
    observation.submissions = &result.submissions;
    observation.readbackContext = &result.image;
    observation.beforePresent = &RenderCapture::beforePresent;
    {
        platformator_test::ScopedRenderObservation scope(observation);
        platformator_test::work = {};
        test_support::require(fixture.renderFrame(test_support::dt),
                              "Worker physics frame did not render");
        result.work = platformator_test::work;
    }
    test_support::require(
        observation.unresolvedSprites == 0 && observation.submissionOverflows == 0,
        "Worker render trace lost a sprite identity or exceeded reserved capacity");
    result.callbackOffMainThread = identityContext.resolvedOffOwner ? 1 : 0;
    test_support::require(
        result.callbackOffMainThread == 0,
        "Render observer callbacks must run on the owning thread after worker publication");
    test_support::require(result.image.width == 320 && result.image.height == 240,
                          "Worker render did not capture the complete output");
    for (const SpriteRecord& record : fixture.records()) {
        if (record.object == nullptr) {
            continue;
        }
        BodyState state;
        state.position = record.object->getPosition();
        state.rotation = record.object->getRotation();
        if (const auto* collider = record.object->getComponent<BoxCollider>()) {
            state.colliderVertices = collider->getVertices();
        }
        result.bodies.push_back(state);
    }
    test_support::require(late->applied, "LateUpdate did not apply the same-step geometry edit");
    return result;
}

void compare(const Result& reference, const Result& actual, const std::string& name,
             bool compareSubmissions = true) {
    test_support::require(
        reference.image.width == actual.image.width &&
            reference.image.height == actual.image.height &&
            reference.image.imageHash == actual.image.imageHash,
        name + ": worker counts or cache strategy changed same-frame rendered pixels");
    if (compareSubmissions) {
        test_support::require(
            reference.submissions == actual.submissions,
            name + ": worker counts or cache strategy changed ordered submissions");
    }
    test_support::require(reference.bodies.size() == actual.bodies.size(),
                          name + ": body populations differ");
    for (size_t index = 0; index < reference.bodies.size(); ++index) {
        const auto& a = reference.bodies[index];
        const auto& b = actual.bodies[index];
        test_support::require(a.position == b.position && a.rotation == b.rotation,
                              name + ": worker count changed rigid-body position or rotation");
        test_support::require(a.colliderVertices.has_value() == b.colliderVertices.has_value(),
                              name + ": worker count changed collider presence");
        if (a.colliderVertices.has_value()) {
            for (size_t vertex = 0; vertex < a.colliderVertices->size(); ++vertex) {
                test_support::require(
                    (*a.colliderVertices)[vertex] == (*b.colliderVertices)[vertex],
                    name + ": worker count changed synchronized collider geometry");
            }
        }
    }
}

struct ParallelCleanResult {
    Result before;
    Result after;
    SpriteIdentity enteredId{};
    SpriteIdentity exitedId{};
};

// Runs >= BODY_INTEGRATION_PARALLEL_THRESHOLD bodies with NO LateEdit and NO camera change.
// After two zero-velocity warmup frames, SpriteRenderer::nextPass == Reuse, so any missed
// visibility invalidation leaves stale submissions and wrong rendered pixels.
ParallelCleanResult runParallelCleanFrame(size_t workers, bool enableCulling,
                                          bool fallbackInvalidates, bool zeroMovingSprites) {
    test_support::headlessEnvironment();
    tbb::global_control concurrency(tbb::global_control::max_allowed_parallelism, workers);
    RenderCullingFixture fixture(320, 240, 320.0f, 240.0f, enableCulling);
    constexpr size_t population = 320;
    static_assert(population >= BODY_INTEGRATION_PARALLEL_THRESHOLD,
                  "Parallel clean-cache test must exceed BODY_INTEGRATION_PARALLEL_THRESHOLD");
    fixture.reserveSprites(population);

    std::vector<Rigidbody*> dynBodies;
    std::vector<Rigidbody*> kinBodies;
    dynBodies.reserve(280);
    kinBodies.reserve(40);
    std::vector<GameObject*> staticAnchors;
    SpriteIdentity enteredId{};
    SpriteIdentity exitedId{};

    // First 12 dynamic bodies are isolated movers WITHOUT sprites.
    for (size_t i = 0; i < 12; ++i) {
        auto* obj = fixture.runtime().createGameObject()->setPosition(
            {-400.0f - static_cast<float>(i) * 40.0f, 60.0f});
        if (i % 3 != 0) {
            obj->addComponent<BoxCollider>(18.0f, 16.0f);
        }
        dynBodies.push_back(
            obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>());
    }

    size_t spriteSeq = 0;
    auto makeSpriteBody = [&](size_t z, float x, float y, FixtureTexture tex, bool parented,
                              bool withCollider, bool kinematic) -> Rigidbody* {
        GameObject* target = nullptr;
        if (parented) {
            auto* anchor = fixture.runtime().createGameObject()->setPosition({0.0f, 0.0f});
            staticAnchors.push_back(anchor);
            auto& rec = fixture.addSprite(spriteSeq++, z, x, y, 16.0f, 14.0f, tex);
            anchor->addChild(rec.object);
            target = rec.object;
        } else {
            auto& rec = fixture.addSprite(spriteSeq++, z, x, y, 16.0f, 14.0f, tex);
            target = rec.object;
        }
        if (withCollider) {
            target->addComponent<BoxCollider>(18.0f, 16.0f);
        }
        return target->addComponent<Rigidbody>(kinematic ? KINEMATIC : DYNAMIC, false)
            ->getComponent<Rigidbody>();
    };

    if (zeroMovingSprites) {
        // Place stationary visible sprites so Reuse cache is non-empty.
        auto& s0 = fixture.addSprite(spriteSeq++, 0, 80.0f, 80.0f, 20.0f, 20.0f,
                                     FixtureTexture::BlackSquare);
        s0.object->addComponent<BoxCollider>(20.0f, 20.0f);
        auto& s1 = fixture.addSprite(spriteSeq++, 1, 200.0f, 120.0f, 20.0f, 20.0f,
                                     FixtureTexture::RedCircle);
        s1.object->addComponent<BoxCollider>(20.0f, 20.0f);
        for (size_t i = 12; i < 280; ++i) {
            auto* obj = fixture.runtime().createGameObject()->setPosition(
                {500.0f + static_cast<float>(i) * 40.0f, 100.0f});
            obj->addComponent<BoxCollider>(18.0f, 16.0f);
            dynBodies.push_back(
                obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>());
        }
    } else if (fallbackInvalidates) {
        // Index 12: parented fallback sprite starting offscreen left (x=-20, w=16 -> max=-12).
        auto* entering =
            makeSpriteBody(2, -20.0f, 120.0f, FixtureTexture::RedCircle, true, true, false);
        enteredId = fixture.records().back().identity;
        dynBodies.push_back(entering);
        // Index 13: stationary visible anchor sprite so Reuse cache is non-empty.
        auto& anchorVis = fixture.addSprite(spriteSeq++, 0, 160.0f, 120.0f, 20.0f, 20.0f,
                                            FixtureTexture::BlackSquare);
        anchorVis.object->addComponent<BoxCollider>(20.0f, 20.0f);
        // Remaining dynamic isolated non-sprite movers (13..279).
        for (size_t i = 13; i < 280; ++i) {
            auto* obj = fixture.runtime().createGameObject()->setPosition(
                {500.0f + static_cast<float>(i) * 40.0f, 160.0f});
            if (i % 5 != 0) {
                obj->addComponent<BoxCollider>(18.0f, 16.0f);
            }
            dynBodies.push_back(
                obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>());
        }
    } else {
        // Index 12: isolated sprite starting offscreen left, entering viewport on step 3.
        auto* entering =
            makeSpriteBody(2, -20.0f, 100.0f, FixtureTexture::RedCircle, false, true, false);
        enteredId = fixture.records().back().identity;
        dynBodies.push_back(entering);
        // Index 13: isolated sprite starting onscreen left, exiting viewport on step 3.
        auto* exiting =
            makeSpriteBody(1, 4.0f, 140.0f, FixtureTexture::BlackSquare, false, true, false);
        exitedId = fixture.records().back().identity;
        dynBodies.push_back(exiting);
        // Remaining dynamic bodies: mix of visible/offscreen sprites and non-sprites.
        for (size_t i = 14; i < 280; ++i) {
            if (i < 24) {
                const bool visible = (i % 2 == 0);
                dynBodies.push_back(makeSpriteBody(
                    i, visible ? 40.0f + static_cast<float>(i - 14) * 20.0f : 600.0f + i * 32.0f,
                    60.0f, visible ? FixtureTexture::BlackSquare : FixtureTexture::RedCircle, false,
                    i % 4 != 0, false));
            } else {
                auto* obj = fixture.runtime().createGameObject()->setPosition(
                    {700.0f + static_cast<float>(i) * 40.0f, 120.0f});
                if (i % 6 != 0) {
                    obj->addComponent<BoxCollider>(18.0f, 16.0f);
                }
                dynBodies.push_back(
                    obj->addComponent<Rigidbody>(DYNAMIC, false)->getComponent<Rigidbody>());
            }
        }
    }

    // 40 kinematic isolated bodies (offscreen so they don't mask entering/exiting checks).
    for (size_t i = 0; i < 40; ++i) {
        auto* obj = fixture.runtime().createGameObject()->setPosition(
            {900.0f + static_cast<float>(i) * 40.0f, 200.0f});
        if (i < 30) {
            obj->addComponent<BoxCollider>(18.0f, 16.0f);
        }
        kinBodies.push_back(
            obj->addComponent<Rigidbody>(KINEMATIC, false)->getComponent<Rigidbody>());
    }
    (void)staticAnchors;

    auto captureFrame = [&]() -> Result {
        Result result;
        result.submissions.reserve(population);
        platformator_test::RenderObservation observation;
        IdentityContext identityContext{&fixture, std::this_thread::get_id(), false};
        observation.identityContext = &identityContext;
        observation.resolveIdentity = &resolveIdentity;
        observation.submissions = &result.submissions;
        observation.readbackContext = &result.image;
        observation.beforePresent = &RenderCapture::beforePresent;
        {
            platformator_test::ScopedRenderObservation scope(observation);
            platformator_test::work = {};
            test_support::require(fixture.renderFrame(test_support::dt),
                                  "Parallel clean-cache frame did not render");
            result.work = platformator_test::work;
        }
        test_support::require(
            observation.unresolvedSprites == 0 && observation.submissionOverflows == 0 &&
                !identityContext.resolvedOffOwner,
            "Parallel clean-cache render observation failed");
        for (const SpriteRecord& record : fixture.records()) {
            if (record.object == nullptr) {
                continue;
            }
            BodyState state;
            state.position = record.object->getPosition();
            state.rotation = record.object->getRotation();
            if (const auto* collider = record.object->getComponent<BoxCollider>()) {
                state.colliderVertices = collider->getVertices();
            }
            result.bodies.push_back(state);
        }
        return result;
    };

    // Frame 1 (Scan -> Record) and Frame 2 (Record -> Reuse), zero velocity.
    test_support::require(fixture.renderFrame(test_support::dt), "Warmup frame 1 failed");
    ParallelCleanResult out;
    out.enteredId = enteredId;
    out.exitedId = exitedId;
    out.before = captureFrame();

    // Now start movement across all 320 bodies with NO LateEdit and NO camera edits.
    for (size_t i = 0; i < 12; ++i) {
        if (i == 10) {
            dynBodies[i]->setAngularVelocity(2.0f);
        } else if (i == 11) {
            // Unchanged non-sprite before first sprite.
        } else {
            dynBodies[i]->setVelocity({120.0f, 0.0f});
        }
    }
    if (zeroMovingSprites) {
        for (size_t i = 12; i < dynBodies.size(); ++i) {
            dynBodies[i]->setVelocity({120.0f, 0.0f});
        }
    } else if (fallbackInvalidates) {
        dynBodies[12]->setVelocity({2400.0f, 0.0f});  // -20 -> 0 (enters viewport)
        for (size_t i = 13; i < dynBodies.size(); ++i) {
            if (i % 9 == 0) {
                dynBodies[i]->setAngularVelocity(1.25f);
            } else if (i % 13 == 0) {
                dynBodies[i]->setVelocity({120.0f, 0.0f});
                dynBodies[i]->setAngularVelocity(-1.25f);
            } else {
                dynBodies[i]->setVelocity({120.0f, 0.0f});
            }
        }
    } else {
        dynBodies[12]->setVelocity({2400.0f, 0.0f});   // -20 -> 0 (enters viewport)
        dynBodies[13]->setVelocity({-2400.0f, 0.0f});  // +4 -> -16 (exits viewport)
        for (size_t i = 14; i < dynBodies.size(); ++i) {
            if (i % 17 == 0) {
                continue;  // Unchanged body
            } else if (i % 9 == 0) {
                dynBodies[i]->setAngularVelocity(1.25f);
            } else if (i % 13 == 0) {
                dynBodies[i]->setVelocity({60.0f, 0.0f});
                dynBodies[i]->setAngularVelocity(-1.25f);
            } else {
                dynBodies[i]->setVelocity({60.0f, 0.0f});
            }
        }
    }
    for (size_t i = 0; i < kinBodies.size(); ++i) {
        if (i < 35) {
            kinBodies[i]->setVelocity({60.0f, 0.0f});
        } else {
            kinBodies[i]->setAngularVelocity(1.5f);
        }
    }

    out.after = captureFrame();
    test_support::require(
        out.after.work.movingBodies >= BODY_INTEGRATION_PARALLEL_THRESHOLD,
        "Parallel clean-cache test did not meet BODY_INTEGRATION_PARALLEL_THRESHOLD");
    return out;
}
}  // namespace

int main() {
#if !PLATFORMATOR_ENABLE_WORK_PROBES
    std::cout << "[SKIP] render_culling_worker_test requires PLATFORMATOR_ENABLE_WORK_PROBES=ON\n";
    return 77;
#else
    try {
        const size_t physicalWorkers = std::max<size_t>(2, std::thread::hardware_concurrency());
        const Result single = runWorkerFrame(1, true);
        const Result parallel = runWorkerFrame(physicalWorkers, true);
        const Result submitAll = runWorkerFrame(physicalWorkers, false);
        compare(single, parallel, "single versus multiworker cached-linear", true);
        compare(submitAll, parallel, "submit-all versus cached-linear multiworker", false);
        test_support::require(
            !submitAll.submissions.empty() && !parallel.submissions.empty() &&
                parallel.submissions.size() < submitAll.submissions.size(),
            "Worker cached-linear must cull offscreen sprites while matching submit-all pixels");

        const auto containsId = [](const std::vector<SpriteIdentity>& list, SpriteIdentity id) {
            return std::find(list.begin(), list.end(), id) != list.end();
        };

        // Isolated clean-cache invalidation on parallel batch (>= 256 bodies, no LateEdit).
        {
            const auto pSingle = runParallelCleanFrame(1, true, false, false);
            const auto pMulti = runParallelCleanFrame(physicalWorkers, true, false, false);
            const auto pSubmitAll = runParallelCleanFrame(physicalWorkers, false, false, false);
            compare(pSingle.after, pMulti.after, "parallel clean-cache 1 vs multiworker", true);
            compare(pSubmitAll.after, pMulti.after, "parallel clean-cache submit-all vs cached",
                    false);
            test_support::require(
                !containsId(pMulti.before.submissions, pMulti.enteredId) &&
                    containsId(pMulti.after.submissions, pMulti.enteredId),
                "Entering sprite was missed by clean-cache parallel publication");
            test_support::require(
                containsId(pMulti.before.submissions, pMulti.exitedId) &&
                    !containsId(pMulti.after.submissions, pMulti.exitedId),
                "Exiting sprite was not culled after clean-cache parallel invalidation");
            test_support::require(
                pMulti.after.image.imageHash != pMulti.before.image.imageHash,
                "Rendered pixels did not update when sprites entered/exited viewport");
            test_support::require(
                pMulti.after.submissions.size() < pSubmitAll.after.submissions.size(),
                "Parallel cached-linear did not cull offscreen sprites");
        }

        // Fallback (parented) sprite invalidation on parallel batch (>= 256 bodies, no LateEdit).
        {
            const auto fSingle = runParallelCleanFrame(1, true, true, false);
            const auto fMulti = runParallelCleanFrame(physicalWorkers, true, true, false);
            const auto fSubmitAll = runParallelCleanFrame(physicalWorkers, false, true, false);
            compare(fSingle.after, fMulti.after, "parallel fallback-inv 1 vs multiworker", true);
            compare(fSubmitAll.after, fMulti.after, "parallel fallback-inv submit-all vs cached",
                    false);
            test_support::require(
                !containsId(fMulti.before.submissions, fMulti.enteredId) &&
                    containsId(fMulti.after.submissions, fMulti.enteredId) &&
                    fMulti.after.image.imageHash != fMulti.before.image.imageHash,
                "Fallback parented sprite entering viewport was missed");
        }

        // Clean cache with zero moving registered sprites (320 moving non-sprites).
        {
            const auto zSingle = runParallelCleanFrame(1, true, false, true);
            const auto zMulti = runParallelCleanFrame(physicalWorkers, true, false, true);
            const auto zSubmitAll = runParallelCleanFrame(physicalWorkers, false, false, true);
            compare(zSingle.after, zMulti.after, "parallel zero-sprite 1 vs multiworker", true);
            compare(zSubmitAll.after, zMulti.after, "parallel zero-sprite submit-all vs cached",
                    false);
            test_support::require(
                zMulti.before.submissions == zMulti.after.submissions &&
                    zMulti.before.image.imageHash == zMulti.after.image.imageHash,
                "Zero moving sprites must preserve Reuse cache submissions and pixels");
        }

        std::cout
            << "[PASS] render_culling_worker_test workers=1/" << physicalWorkers
            << " same_frame_pixels=verified collider_geometry=verified late_update=verified"
            << " parallel_clean_cache=verified\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "[FAIL] render_culling_worker_test: " << exception.what() << '\n';
        return 1;
    }
#endif
}
