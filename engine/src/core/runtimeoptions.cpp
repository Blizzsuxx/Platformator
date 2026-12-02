#include "platformator/runtimeoptions.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <stdexcept>

namespace
{
    template <typename IntT>
    IntT parsePositive(const std::string &value, const std::string &errorMessage)
    {
        IntT parsedValue = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), parsedValue);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || parsedValue <= 0)
        {
            throw std::runtime_error(errorMessage);
        }

        return parsedValue;
    }

    int parsePositiveInteger(const std::string &value, const std::string &argumentName)
    {
        return parsePositive<int>(value, argumentName + " must be greater than zero.");
    }

    std::string requireArgumentValue(int argc, char *args[], int &index, const std::string &argumentName)
    {
        if (index + 1 >= argc)
        {
            throw std::runtime_error("Missing value for " + argumentName + ".");
        }

        index++;
        return args[index];
    }

    void parseUniqueSessionDescriptor(int argc, char *args[], int &index, const std::string &argumentName,
                                      std::optional<std::uintptr_t> &target)
    {
        if (target)
            throw std::runtime_error(argumentName + " may be specified only once.");
        const std::string value = requireArgumentValue(argc, args, index, argumentName);
        const auto parsedValue =
            parsePositive<std::uint64_t>(value, argumentName + " must be a positive native descriptor value.");
        if (parsedValue > std::numeric_limits<std::uintptr_t>::max())
            throw std::runtime_error(argumentName + " must be a positive native descriptor value.");
        target = static_cast<std::uintptr_t>(parsedValue);
    }

    struct EditorSessionArguments
    {
        bool requested = false;
        std::optional<std::uintptr_t> commandReadHandle;
        std::optional<std::uintptr_t> eventWriteHandle;
        std::optional<std::uintptr_t> frameMappingHandle;

        bool parse(int argc, char *args[], int &index, const std::string &argument)
        {
            if (argument == "--editor-session-v1")
            {
                if (requested)
                    throw std::runtime_error("--editor-session-v1 may be specified only once.");
                requested = true;
            }
            else if (argument == "--editor-session-command-fd")
                parseUniqueSessionDescriptor(argc, args, index, argument, commandReadHandle);
            else if (argument == "--editor-session-event-fd")
                parseUniqueSessionDescriptor(argc, args, index, argument, eventWriteHandle);
            else if (argument == "--editor-session-frame-fd")
                parseUniqueSessionDescriptor(argc, args, index, argument, frameMappingHandle);
            else
                return false;
            return true;
        }

        std::optional<EditorSessionLaunchOptions> validate(const RuntimeOptions &options) const
        {
            if (!requested && !commandReadHandle && !eventWriteHandle && !frameMappingHandle)
                return std::nullopt;
            if (!requested || !commandReadHandle || !eventWriteHandle || !frameMappingHandle)
                throw std::runtime_error("editor-session v1 requires its command, event, and frame descriptors.");
            constexpr EditorSessionLaunchOptions expected{};
            if (*commandReadHandle != expected.commandReadHandle || *eventWriteHandle != expected.eventWriteHandle ||
                *frameMappingHandle != expected.frameMappingHandle)
                throw std::runtime_error("editor-session v1 descriptors must be mapped to child descriptors 3, 4, and 5.");
            if (options.smokeSteps != 0 || options.windowSettings.headless)
                throw std::runtime_error("editor-session v1 cannot be combined with smoke or headless runtime modes.");
            return EditorSessionLaunchOptions{*commandReadHandle, *eventWriteHandle, *frameMappingHandle};
        }
    };

    std::string normalizeArgumentValue(std::string value)
    {
        value.erase(value.begin(), std::find_if(value.begin(), value.end(),
                                                [](unsigned char character)
                                                { return !std::isspace(character); }));

        value.erase(
            std::find_if(value.rbegin(), value.rend(), [](unsigned char character)
                         { return !std::isspace(character); })
                .base(),
            value.end());

        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char character)
                       { return static_cast<char>(std::tolower(character)); });

        return value;
    }

    void applyDebugDrawToken(DebugSettings &debugSettings, const std::string &token)
    {
        if (token == "colliders")
        {
            debugSettings.showColliders = true;
            return;
        }

        if (token == "points")
        {
            debugSettings.showCollisionPoints = true;
            return;
        }

        if (token == "normals")
        {
            debugSettings.showCollisionNormals = true;
            return;
        }

        if (token == "collisions")
        {
            debugSettings.showCollisionPoints = true;
            debugSettings.showCollisionNormals = true;
            return;
        }

        if (token == "gridcells")
        {
            debugSettings.showGridCells = true;
            return;
        }

        if (token == "fps")
        {
            debugSettings.showFps = true;
            return;
        }

        throw std::runtime_error("Unknown debug draw category: " + token);
    }

    DebugSettings parseDebugDrawSettings(const std::string &value)
    {
        const std::string normalizedValue = normalizeArgumentValue(value);
        if (normalizedValue == "none" || normalizedValue == "default")
        {
            return {};
        }

        DebugSettings debugSettings{};
        if (normalizedValue == "all")
        {
            debugSettings.showColliders = true;
            debugSettings.showCollisionPoints = true;
            debugSettings.showCollisionNormals = true;
            debugSettings.showGridCells = true;
            debugSettings.showFps = true;
            return debugSettings;
        }

        size_t tokenStart = 0;

        while (tokenStart <= value.size())
        {
            const size_t tokenEnd = value.find(',', tokenStart);
            const size_t tokenLength =
                tokenEnd == std::string::npos ? std::string::npos : tokenEnd - tokenStart;
            const std::string token = normalizeArgumentValue(value.substr(tokenStart, tokenLength));
            if (token.empty())
            {
                throw std::runtime_error("Debug draw categories cannot be empty.");
            }

            applyDebugDrawToken(debugSettings, token);

            if (tokenEnd == std::string::npos)
            {
                break;
            }

            tokenStart = tokenEnd + 1;
        }

        return debugSettings;
    }
} // namespace

RuntimeOptions parseRuntimeOptions(int argc, char *args[], const std::string &defaultScenePath)
{
    RuntimeOptions runtimeOptions{defaultScenePath, {}, {}};
    bool scenePathSpecified = false;
    EditorSessionArguments editorSession;

    if (argc > 1 && args == nullptr)
    {
        throw std::invalid_argument("Runtime argument array cannot be null when argc > 1.");
    }

    for (int index = 1; index < argc; index++)
    {
        if (args[index] == nullptr)
        {
            throw std::invalid_argument("Runtime argument entries cannot be null.");
        }
        const std::string argument = args[index];

        if (argument == "--scene")
        {
            runtimeOptions.sceneFilePath = requireArgumentValue(argc, args, index, argument);
            scenePathSpecified = true;
            continue;
        }

        if (argument == "--asset-root")
        {
            runtimeOptions.assetRoot = requireArgumentValue(argc, args, index, argument);
            continue;
        }
        if (editorSession.parse(argc, args, index, argument))
            continue;
        if (argument == "--smoke-steps")
        {
            runtimeOptions.smokeSteps = parsePositive<std::uint64_t>(
                requireArgumentValue(argc, args, index, argument), "--smoke-steps must be a positive integer");
            continue;
        }
        if (argument == "--headless")
        {
            runtimeOptions.windowSettings.headless = true;
            continue;
        }

        if (argument == "--no-render-culling")
        {
            runtimeOptions.windowSettings.enableRenderCulling = false;
            continue;
        }

        if (argument == "--window-width")
        {
            runtimeOptions.windowSettings.width =
                parsePositiveInteger(requireArgumentValue(argc, args, index, argument), argument);
            continue;
        }

        if (argument == "--window-height")
        {
            runtimeOptions.windowSettings.height =
                parsePositiveInteger(requireArgumentValue(argc, args, index, argument), argument);
            continue;
        }

        if (argument == "--fullscreen")
        {
            runtimeOptions.windowSettings.fullscreen = true;
            continue;
        }

        if (argument == "--maximized")
        {
            runtimeOptions.windowSettings.maximizeOnStartup = true;
            continue;
        }

        if (argument == "--keep-aspect-ratio")
        {
            runtimeOptions.windowSettings.keepAspectRatio = true;
            continue;
        }

        if (argument == "--debug-draw")
        {
            const bool startPaused = runtimeOptions.debugSettings.startPaused;
            runtimeOptions.debugSettings = parseDebugDrawSettings(requireArgumentValue(argc, args, index, argument));
            runtimeOptions.debugSettings.startPaused = startPaused;
            continue;
        }

        if (argument == "--start-paused")
        {
            runtimeOptions.debugSettings.startPaused = true;
            continue;
        }

        if (!argument.starts_with('-') && !scenePathSpecified)
        {
            runtimeOptions.sceneFilePath = argument;
            scenePathSpecified = true;
            continue;
        }

        throw std::runtime_error("Unknown runtime argument: " + argument);
    }

    runtimeOptions.editorSession = editorSession.validate(runtimeOptions);
    return runtimeOptions;
}
