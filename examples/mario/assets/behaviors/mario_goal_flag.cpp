#include "mario_goal_flag.h"

#include "mario_game.h"

namespace mario {
MarioGoalFlag::MarioGoalFlag() : waveAnimset(), winSound() {}

void MarioGoalFlag::start() {
    animator = getGameObject()->getComponent<Animator>();
    audio = getGameObject()->getComponent<Audio>();
    animator->play(waveAnimset);
}

bool MarioGoalFlag::reach() {
    audio->play(winSound);
    MarioGame::getInstance().winLevel();
    return true;
}
}  // namespace mario