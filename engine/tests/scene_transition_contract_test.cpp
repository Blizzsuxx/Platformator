#include <platformator/boxcollider.h>
#include <platformator/objectreference.h>
#include <platformator/rigidbody.h>
#include <platformator/scene.h>
#include <platformator/scriptcomponent.h>
#include <platformator/scriptregistration.h>
#include <platformator/sprite.h>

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
}  // namespace

int main() {
    headlessEnvironment();
    const auto a = std::filesystem::absolute("transition-a.scene");
    const auto b = std::filesystem::absolute("transition-b.scene");
    try {
        platformator::registerScriptFactory("LoadedStart",
                                            []() -> ::Behavior* { return new LoadedStart(); });
        writeScene(a, "old");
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
                    ->addComponent<Sprite>(static_cast<TextureWrapper*>(nullptr), 16.0f, 16.0f)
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
