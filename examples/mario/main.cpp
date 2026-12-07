#include "assets/behaviors/mario_game.h"
#include "platformator/runner.h"

int main(int argc, char* args[]) {
    return platformator::run(argc, args, "assets/scenes/level1.scene");
}
