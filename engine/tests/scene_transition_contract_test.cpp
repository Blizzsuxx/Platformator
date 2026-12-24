#include <platformator/boxcollider.h>
#include <platformator/circlecollider.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>
#include <platformator/sprite.h>

#include <algorithm>
#include <array>
#include <iostream>

#include "test_support.h"

using namespace test_support;

namespace {
struct LoadedStart : test_support::Behavior {
    ObjectReference<GameObject> target;
    inline static int resolutions = 0, starts = 0, updates = 0;
    inline static std::vector<std::string> trace;

    void deserialize(const nlohmann::json& json) override {
        json.at("target").get_to(target);
    }

    void resolveReferences(platformator::ReferenceResolver& resolver) override {
        ++resolutions;
        trace.push_back("resolve");
        require(target.resolve(resolver) == getGameObject(),
                "Resolution must find the behavior's owner");
        require(target.resolve(resolver) == getGameObject(),
                "Resolution must also find the owner by its bound handle");
    }

    void start() override {
        require(target.get() == getGameObject(), "References must resolve before start");
        trace.push_back("start");
        ++starts;
    }

    void update(double) override {
        trace.push_back("update");
        ++updates;
    }
};

struct ExitRequest : test_support::Behavior {
    ExitRequest(std::string path, int& calls) : path(std::move(path)), calls(calls) {}

    void onCollisionExit(Collider* other, double) override {
        require(other->getGameObject()->getName() == "victim",
                "Exit must retain the retired collider allocation");
        getRuntime().requestLoadScene(path);
        ++calls;
    }

    std::string path;
    int& calls;
};

struct MixedTriggerProbe : test_support::Behavior {
    inline static std::vector<std::string> trace;
    inline static bool mutateOpposite = false;

    std::string getTypeName() const override {
        return "MixedTriggerProbe";
    }

    void serialize(nlohmann::json& j) const override {
        j = {{"type", getTypeName()}};
    }

    void onCollisionEnter(const Collision*, Collider* other, double) override {
        const std::string receiver = getGameObject()->getName();
        const std::string peer = other->getGameObject()->getName();
        trace.push_back(receiver + "<-" + peer);
        if (!mutateOpposite || trace.size() != 1) {
            return;
        }
        const bool circleFired = receiver.rfind("circle", 0) == 0;
        const char* oppA = circleFired ? "boxA" : "circleA";
        const char* oppB = circleFired ? "boxB" : "circleB";
        if (auto* a = getRuntime().getGameObject(oppA)) {
            a->setActive(false);
        }
        if (auto* b = getRuntime().getGameObject(oppB)) {
            b->setActive(false);
        }
    }
};

void runMixedTriggerCallbackContract() {
    platformator::registerScriptFactory(
        "MixedTriggerProbe", []() -> ::Behavior* { return new MixedTriggerProbe(); });
    const auto mixedPath = std::filesystem::absolute("transition-mixed-triggers.scene");
    {
        platformator::Runtime saver(physicsOnly());
        auto addTrigger = [&](const char* name, float x, bool circle) {
            auto* obj = saver.createGameObject()
                            ->setName(name)
                            ->setPosition({x, 0.0f})
                            ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            auto* body = obj->getComponent<Rigidbody>();
            require(body != nullptr, "Mixed-shape fixture must attach Rigidbody");
            body->setFriction(0.0f)->setRestitution(0.0f);
            if (circle) {
                obj->addComponent<CircleCollider>(5.0f);
            } else {
                obj->addComponent<BoxCollider>(10.0f, 10.0f);
            }
            auto* collider = obj->getComponent<Collider>();
            require(collider != nullptr, "Mixed-shape fixture must attach Collider");
            collider->setIsTrigger(true);
            auto* script = obj->addComponent<ScriptComponent>()->getComponent<ScriptComponent>();
            require(script != nullptr, "Mixed-shape fixture must attach ScriptComponent");
            script->addBehavior(new MixedTriggerProbe());
        };
        // Serialize circles before boxes as two spatially disjoint overlapping pairs.
        addTrigger("circleA", 0.0f, true);
        addTrigger("circleB", 4.0f, true);
        addTrigger("boxA", 100.0f, false);
        addTrigger("boxB", 104.0f, false);
        saver.saveScene(mixedPath.string());
    }

    using Flags = std::array<bool, 4>;
    using HistoryResult = std::pair<std::vector<std::string>, Flags>;
    const std::vector<std::string> expectedFreshPassive = {
        "circleA<-circleB", "circleB<-circleA", "boxA<-boxB", "boxB<-boxA"};
    const std::vector<std::string> expectedCirclesOnly = {"circleA<-circleB", "circleB<-circleA"};
    const std::vector<std::string> expectedBoxesOnly = {"boxA<-boxB", "boxB<-boxA"};
    auto sorted = [](std::vector<std::string> values) {
        std::sort(values.begin(), values.end());
        return values;
    };
    const auto expectedPassiveMultiset = sorted(expectedFreshPassive);
    const Flags allActive = {true, true, true, true};
    const Flags circlesOnlyActive = {true, true, false, false};
    const Flags boxesOnlyActive = {false, false, true, true};

    auto runHistory = [&](int loads, bool mutate) -> HistoryResult {
        platformator::Runtime rt(physicsOnly());
        for (int i = 0; i < loads; ++i) {
            rt.loadScene(mixedPath.string());
        }
        MixedTriggerProbe::trace.clear();
        MixedTriggerProbe::mutateOpposite = mutate;
        rt.simulateFrame(dt);
        constexpr std::array<const char*, 4> names = {"circleA", "circleB", "boxA", "boxB"};
        Flags active{};
        for (size_t i = 0; i < names.size(); ++i) {
            auto* obj = rt.getGameObject(names[i]);
            require(obj != nullptr, std::string("Loaded scene missing ") + names[i]);
            active[i] = obj->getActive();
        }
        return {MixedTriggerProbe::trace, active};
    };

    // Fresh load (1) and first replacement R1 (2, staged before S teardown) must preserve
    // serialized circles-before-boxes dispatch order and exact four-endpoint active states.
    for (int loads : {1, 2}) {
        const auto [passiveTrace, passiveFlags] = runHistory(loads, false);
        require(passiveTrace == expectedFreshPassive,
                "Fresh/R1 mixed-shape load must preserve serialized passive callback order");
        require(passiveFlags == allActive,
                "Fresh/R1 passive mixed-shape load must keep all four endpoints active");

        const auto [mutTrace, mutFlags] = runHistory(loads, true);
        require(mutTrace == expectedCirclesOnly,
                "Fresh/R1 mutating mixed-shape load must dispatch only the winning circle pair");
        require(mutFlags == circlesOnlyActive,
                "Fresh/R1 mutating mixed-shape load must disable both opposite box endpoints");
    }

    // Second replacement R2 (3, reuses retired slots): allow free-list winner/intra-pair order,
    // but enforce exact directed callback multiset, all-four-flag exclusion, prefix consistency,
    // and cross-runtime determinism.
    const auto passRun1 = runHistory(3, false);
    const auto passRun2 = runHistory(3, false);
    require(passRun1 == passRun2,
            "Repeated passive R2 replacement histories must be deterministic across runtimes");
    require(passRun1.second == allActive,
            "Passive R2 mixed-shape load must keep all four endpoints active");
    require(sorted(passRun1.first) == expectedPassiveMultiset,
            "Passive R2 callbacks must deliver each directed pair callback exactly once");

    const auto mutRun1 = runHistory(3, true);
    const auto mutRun2 = runHistory(3, true);
    require(mutRun1 == mutRun2,
            "Repeated mutating R2 replacement histories must be deterministic across runtimes");
    require(mutRun1.second == circlesOnlyActive || mutRun1.second == boxesOnlyActive,
            "Mutating R2 must keep both winning endpoints active and disable both losing endpoints");
    const auto& winnerForward =
        mutRun1.second == circlesOnlyActive ? expectedCirclesOnly : expectedBoxesOnly;
    const std::vector<std::string> winnerReverse = {winnerForward[1], winnerForward[0]};
    require(mutRun1.first == winnerForward || mutRun1.first == winnerReverse,
            "Mutating R2 trace must match the surviving active pair");
    require(std::equal(mutRun1.first.begin(), mutRun1.first.end(), passRun1.first.begin()),
            "Mutating R2 winner must match the leading pair of passive R2 dispatch");

    MixedTriggerProbe::mutateOpposite = false;
    std::filesystem::remove(mixedPath);
}
}  // namespace

int main() {
    headlessEnvironment();
    const auto a = std::filesystem::absolute("transition-a.scene");
    const auto b = std::filesystem::absolute("transition-b.scene");
    try {
        platformator::registerScriptFactory("LoadedStart",
                                            []() -> ::Behavior* { return new LoadedStart(); });
        writeScene(a, "old");
        runMixedTriggerCallbackContract();
        writeScene(b, "new");
        platformator::Runtime runtime;
        const auto roots = Scene(a.string()).loadScene();
        require(std::find(roots.begin(), roots.end(), runtime.getGameObject("old")) != roots.end(),
                "Synchronous scene loading must return the incoming roots");
        ObjectReference<GameObject> old(runtime.getGameObject("old"));
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            bool rejected = false;
            try {
                Scene(b.string()).loadScene();
            } catch (const std::logic_error&) {
                rejected = true;
            }
            require(rejected && old, "Root-returning scene load must reject a callback invocation");
        });
        require(old && !runtime.getGameObject("new"),
                "Rejected load must not queue a scene transition");
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            runtime.loadScene("superseded-file-must-not-be-opened.scene");
            runtime.requestLoadScene(b.string());
            require(old && old->getName() == "old",
                    "Scene requests must not retire the running callback's scene");
        });
        require(!old && !runtime.getGameObject("old") && runtime.getGameObject("new"),
                "Load must replace the scene");
        require(runtime.getObjectById(0) == runtime.getGameObject("new"),
                "Repeated file IDs must resolve only in the new scene");
        bool failed = false;
        try {
            runtime.loadScene("missing-idle.scene");
        } catch (const std::exception&) {
            failed = true;
        }
        require(failed && runtime.getGameObject("new"),
                "Failed idle preparation must preserve the current scene");
        failed = false;
        bool returned = false;
        try {
            runtime.simulateFrameWithCustomCallback(dt, [&](double) {
                runtime.requestLoadScene("missing-deferred.scene");
                returned = true;
            });
        } catch (const std::exception&) {
            failed = true;
        }
        require(returned && failed && runtime.getGameObject("new"),
                "Deferred errors belong to the host boundary");
        runtime.requestClearScene();
        runtime.simulateFrame(dt);
        require(runtime.getAllGameObjects().empty() && !runtime.getMainCamera(),
                "Clear must leave an empty scene without a camera");
        failed = false;
        try {
            runtime.saveScene();
        } catch (const std::logic_error&) {
            failed = true;
        }
        require(failed, "Clear must remove the default save path");
        runtime.simulateAndRenderFrame(dt);
        runtime.requestLoadScene(a.string());
        runtime.requestLoadScene(b.string());
        auto* ephemeral =
            runtime.createGameObject()->setName("ephemeral")->addComponent<BoxCollider>(10, 10);
        ephemeral->setActive(false)->setActive(true);
        require(runtime.getGameObject("ephemeral") == ephemeral && !runtime.getGameObject("new"),
                "Idle local mutations must not prematurely consume a queued scene transition");
        runtime.simulateFrame(dt);
        require(runtime.getGameObject("new") && !runtime.getGameObject("old") &&
                    !runtime.getGameObject("ephemeral"),
                "Queued idle requests must use last-wins replacement at the step commit boundary");
        nlohmann::json document;
        {
            std::ifstream file(b);
            file >> document;
        }
        document[0]["components"].push_back(
            {{"id", 1},
             {"type", SCRIPT},
             {"behaviors", {{{"type", "LoadedStart"}, {"target", 0}}}}});
        {
            std::ofstream file(b);
            file << document;
        }
        runtime.simulateFrameWithCustomCallback(
            dt, [&](double) { runtime.requestLoadScene(b.string()); });
        auto* loaded = runtime.getGameObject("new")
                           ->getComponent<ScriptComponent>()
                           ->getBehavior<LoadedStart>();
        require(LoadedStart::resolutions == 1 && LoadedStart::starts == 0 &&
                    LoadedStart::updates == 0 &&
                    loaded->target.get() == runtime.getGameObject("new"),
                "Scene preparation must bind references before the behavior starts");
        runtime.simulateFrame(dt);
        require(LoadedStart::starts == 1 && LoadedStart::updates == 1,
                "Published scripts start before dispatch next step");
        require(LoadedStart::trace == std::vector<std::string>{"resolve", "start", "update"},
                "Loaded behaviors must resolve during preparation and start on the next step");
        runtime.simulateFrame(dt);
        require(LoadedStart::resolutions == 1 && LoadedStart::starts == 1,
                "Ordinary steps must not repeat initialization");
        runtime.getGameObject("new")->setActive(false);
        runtime.getGameObject("new")->setActive(true);
        runtime.simulateFrame(dt);
        require(LoadedStart::resolutions == 1 && LoadedStart::starts == 1,
                "Reactivation must not repeat initialization");

        document[0]["active"] = false;
        {
            std::ofstream file(b);
            file << document;
        }
        runtime.loadScene(b.string());
        loaded = runtime.getGameObject("new")
                     ->getComponent<ScriptComponent>()
                     ->getBehavior<LoadedStart>();
        require(
            LoadedStart::resolutions == 2 && loaded->target.get() == runtime.getGameObject("new"),
            "Inactive behaviors must also bind references during preparation");
        runtime.simulateFrame(dt);
        require(LoadedStart::resolutions == 2 && LoadedStart::starts == 1,
                "Inactive loaded behaviors remain pending start");
        runtime.getGameObject("new")->setActive(true);
        runtime.simulateFrame(dt);
        require(LoadedStart::resolutions == 2 && LoadedStart::starts == 2,
                "First activation starts the behavior with its existing binding");

        auto* created = runtime.createGameObject()->addComponent<ScriptComponent>();
        auto* createdBehavior = new LoadedStart();
        createdBehavior->target.set(created);
        created->getComponent<ScriptComponent>()->addBehavior(createdBehavior);
        LoadedStart::trace.clear();
        runtime.simulateFrame(dt);
        require(LoadedStart::resolutions == 3 && LoadedStart::starts == 3 &&
                    LoadedStart::trace.size() >= 2 && LoadedStart::trace[0] == "resolve" &&
                    LoadedStart::trace[1] == "start",
                "Programmatic behaviors use the same resolve-then-start path");
        int exits = 0;
        auto* survivor = runtime.createGameObject()
                             ->setName("survivor")
                             ->addComponent<BoxCollider>(20, 20)
                             ->addComponent<ScriptComponent>();
        survivor->getComponent<ScriptComponent>()->addBehavior(new ExitRequest(a.string(), exits));
        auto* victim =
            runtime.createGameObject()->setName("victim")->addComponent<BoxCollider>(20, 20);
        runtime.simulateFrame(dt);

        struct RetireOnUpdate : test_support::Behavior {
            void update(double) override {
                getGameObject()->destroy();
            }
        };

        // Retire after physics so the Exit runs inside the failed scene commit's cleanup.
        victim->addComponent<ScriptComponent>()->getComponent<ScriptComponent>()->addBehavior(
            new RetireOnUpdate);
        failed = false;
        try {
            runtime.simulateFrameWithCustomCallback(
                dt, [&](double) { runtime.requestLoadScene("missing-while-retiring.scene"); });
        } catch (const std::exception&) {
            failed = true;
        }
        require(failed && exits == 1 && runtime.getGameObject("survivor") == survivor &&
                    runtime.getGameObject("new"),
                "Failed preparation must still drain ordinary retirements; exit requests cannot "
                "recursively commit");
        runtime.simulateFrame(dt);
        require(runtime.getGameObject("old") && !runtime.getGameObject("survivor"),
                "Retirement exit requests commit on the following step");

        auto* observer = runtime.createGameObject()
                             ->setName("observer")
                             ->addComponent<BoxCollider>(20, 20)
                             ->addComponent<ScriptComponent>();
        observer->getComponent<ScriptComponent>()->addBehavior(new ExitRequest(b.string(), exits));
        auto* inactive =
            runtime.createGameObject()->setName("victim")->addComponent<BoxCollider>(20, 20);
        runtime.simulateFrame(dt);
        inactive->setActive(false);
        require(exits == 2 && runtime.getGameObject("observer") == observer &&
                    runtime.getGameObject("old"),
                "An idle collision-exit callback must leave its scene request queued");
        runtime.simulateFrame(dt);
        require(runtime.getGameObject("new") && !runtime.getGameObject("observer"),
                "An idle collision-exit request must commit on the following simulation step");

        // Regression test: mutating Sprite/Collider/Rigidbody inside onDestroy during bulk scene
        // teardown must not access cleared render culling state or enqueue dangling pointers into
        // physics/grid queues.
        {
            struct TeardownMutator : test_support::Behavior {
                int& destroys;

                explicit TeardownMutator(int& destroys) : destroys(destroys) {}

                void onDestroy() override {
                    ++destroys;
                    if (auto* sprite = getGameObject()->getComponent<Sprite>()) {
                        sprite->setWidth(48.0f);
                        sprite->setZOrder(5);
                    }
                    if (auto* collider = getGameObject()->getComponent<BoxCollider>()) {
                        collider->setOffset({4.0f, 5.0f});
                        collider->setIsTrigger(true);
                        collider->setCollisionGroup(2);
                    }
                    if (auto* body = getGameObject()->getComponent<Rigidbody>()) {
                        body->wakeUp();
                        body->setVelocity({10.0f, -5.0f});
                    }
                }
            };

            int teardownDestroys = 0;
            auto* doomed =
                runtime.createGameObject()
                    ->setName("doomed")
                    ->addComponent<Sprite>(Texture{}, 16.0f, 16.0f)
                    ->addComponent<BoxCollider>(16.0f, 16.0f)
                    ->addComponent<Rigidbody>(BodyType::DYNAMIC, false)
                    ->addComponent<ScriptComponent>();
            doomed->getComponent<ScriptComponent>()->addBehavior(
                new TeardownMutator(teardownDestroys));
            runtime.simulateFrame(dt);
            runtime.clearScene();
            require(teardownDestroys == 1, "Bulk scene clear must deliver onDestroy safely");
            auto* fresh = runtime.createGameObject()
                              ->setName("fresh")
                              ->addComponent<BoxCollider>(16.0f, 16.0f)
                              ->addComponent<Rigidbody>(BodyType::DYNAMIC, false);
            runtime.simulateFrame(dt);
            require(
                runtime.getGameObject("fresh") == fresh,
                "Post-teardown step must run cleanly without dangling physics/grid queue entries");
        }

        // Pending requests do not outlive their runtime, including an invalid path.
        runtime.requestLoadScene("must-not-load-during-shutdown.scene");
        std::filesystem::remove(a);
        std::filesystem::remove(b);
        std::cout << "[PASS] scene_transition_contract\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
