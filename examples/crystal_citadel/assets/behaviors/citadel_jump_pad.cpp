#include "citadel_jump_pad.h"

#include "citadel_player.h"
#include "platformator/behaviorquery.h"
#include "platformator/collider.h"

namespace citadel {
void CitadelJumpPad::start() {
    audio = getGameObject()->getComponent<Audio>();
}

void CitadelJumpPad::onCollisionEnter(const Collision*, Collider* other, double) {
    if (other == nullptr) {
        return;
    }
    if (auto* player = getBehavior<CitadelPlayer>(other->getGameObject())) {
        player->bounce(bounceFactor);
        if (audio != nullptr && bounceSound) {
            audio->playAndForget(bounceSound);
        }
        if (bool(burstFxTemplate) || burstFxTemplate.hasFilePath()) {
            burstFxTemplate.instantiate(getGameObject()->getPosition() + Eigen::Vector2f(0.0f, -10.0f));
        }
    }
}
}  // namespace citadel
