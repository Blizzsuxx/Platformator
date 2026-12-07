#include <platformator/runtime.h>

#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "game.h"

int main(int argc, char* argv[]) {
    try {
        if (argc == 2 &&
            (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
            std::cout << "Swarm Relay\n"
                         "Enter launches, WASD or arrows move, Space dashes, P pauses, R restarts, "
                         "Esc quits.\n"
                         "Options include --fullscreen, --window-width N, --window-height N, "
                         "--asset-root PATH, and --smoke-steps N.\n";
            return 0;
        }

        char widthFlag[] = "--window-width", heightFlag[] = "--window-height";
        char width[] = "1152", height[] = "648", aspectFlag[] = "--keep-aspect-ratio";
        std::vector<char*> args{argv[0], widthFlag, width, heightFlag, height, aspectFlag};
        args.insert(args.end(), argv + 1, argv + argc);
        auto options = parseRuntimeOptions(static_cast<int>(args.size()), args.data(), {});
        if (options.windowSettings.headless || options.editorSession ||
            !options.sceneFilePath.empty()) {
            throw std::invalid_argument(
                "Swarm Relay builds its own scene and requires a desktop renderer.");
        }

        options.windowSettings.clearColor = {10, 19, 34, 255};
        const bool smoke = options.smokeSteps != 0;
        options.windowSettings.hidden = smoke;
        if (smoke) {
            SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_DEFAULT);
            SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_DEFAULT);
            SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "software", SDL_HINT_DEFAULT);
        }

        platformator::Runtime runtime(options);
        SDL_SetWindowTitle(runtime.getWindowHandle(), "Swarm Relay");
        if (smoke) {
            SDL_SetRenderVSync(runtime.getRenderer(), 0);
        }
        swarm::buildGame(runtime, smoke);
        runtime.run();
    } catch (const std::exception& error) {
        std::cerr << "Swarm Relay: " << error.what() << '\n';
        return 1;
    }
}
