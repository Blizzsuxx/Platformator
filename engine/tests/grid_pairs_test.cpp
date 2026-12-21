#include <platformator/boxcollider.h>

#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "benchmark/broadphaseworkload.h"
#include "core/runtimeaccess.h"
#include "physics/broadphase/gridcell.h"
#include "physics/physicsmanager.h"
#include "test_support.h"

namespace {
using namespace test_support;

void checkCellFlushThresholds() {
    std::vector<GridCellPendingOps> cells(16);
    for (auto& cell : cells) {
        cell.collidersToAdd.resize(1);
    }
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Sixteen lightly updated cells should still run serially");

    cells.resize(4);
    cells[0].collidersToAdd.resize(20);
    cells[1].collidersToRemove.resize(20);
    cells[2].collidersToSync.resize(20);
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Four cells with 63 queued operations should run serially");
    cells[3].collidersToSync.resize(1);
    require(GridCellPendingOps::hasParallelWork(cells),
            "Four cells with 64 additions, removals and syncs qualify for parallel dispatch");

    cells.resize(3);
    cells[0].collidersToAdd.resize(64);
    require(!GridCellPendingOps::hasParallelWork(cells),
            "Three cells are insufficient regardless of operation count");
}

void checkGridPairs(std::string_view scene) {
    // A partial cluster, two replacements per step and a full pass through all slots.
    const broad_workload::Layout layout(scene, 209);
    platformator::Runtime runtime(physicsOnly());
    const auto& grid = platformator_detail::RuntimeAccess::physicsManager()->getGrid();
    std::vector<broad_workload::Body> boxes(layout.count);
    std::vector<BoxCollider*> colliders(layout.count);
    auto create = [&](const broad_workload::Body& box) {
        // Without a rigidbody the grid uses tight bounds, even for the circle layout.
        auto* object = runtime.createGameObject()
                           ->setPosition({box.x, box.y})
                           ->addComponent<BoxCollider>(box.width, box.height);
        auto* collider = object->getComponent<BoxCollider>();
        collider->setIsTrigger(true);
        return collider;
    };
    for (size_t i = 0; i < layout.count; ++i) {
        colliders[i] = create(layout.body(i, 0));
    }
    runtime.simulateFrame(dt);

    bool sawPairs = false, sawEmpty = false;
    for (size_t step = 0; step < 109; ++step) {
        runtime.simulateFrameWithCustomCallback(dt, [&](double) {
            for (size_t i = 0; i < layout.count; ++i) {
                boxes[i] = layout.body(i, step + 1);
                colliders[i]->getGameObject()->setPosition({boxes[i].x, boxes[i].y});
            }
            for (size_t j = 0; j < layout.replacements; ++j) {
                const size_t i = layout.replacement(step, j);
                runtime.destroyGameObject(colliders[i]->getGameObject());
                colliders[i] = create(boxes[i]);
            }
        });

        const auto context = std::string(scene) + " step " + std::to_string(step);
        size_t expected = 0;
        for (size_t i = 0; i < boxes.size(); ++i) {
            const auto& a = boxes[i];
            for (size_t j = 0; j < i; ++j) {
                const auto& b = boxes[j];
                if (2 * std::abs(a.x - b.x) <= a.width + b.width &&
                    2 * std::abs(a.y - b.y) <= a.height + b.height) {
                    ++expected;
                    require(grid.containsCandidatePair(colliders[i], colliders[j]),
                            context + " missing overlapping pair");
                }
            }
        }
        require(grid.getCandidatePairCount() == expected, context + " unexpected candidate count");
        sawPairs |= expected != 0;
        sawEmpty |= expected == 0;
    }
    require(sawEmpty && sawPairs == (scene == broad_workload::clusters),
            "Only the clustered layout should alternate between overlaps and empty frames");
}
}  // namespace

int main() {
    headlessEnvironment();
    try {
        checkCellFlushThresholds();
        for (auto scene : {broad_workload::lanes, broad_workload::clusters, broad_workload::sizes,
                           broad_workload::churn}) {
            checkGridPairs(scene);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
