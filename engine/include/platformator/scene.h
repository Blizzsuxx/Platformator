#pragma once

#include <string>
#include <vector>
#include <filesystem>

#include "platformator/gameobject.h"

class Scene
{
    friend class GameManager;

  public:
    explicit Scene(std::string filepath);
    ~Scene();

    std::string filePath;

    // Loads synchronously on the idle runtime owner thread and returns borrowed roots.
    // Use Runtime::requestLoadScene() from callbacks.
    std::vector<GameObject *> loadScene();
    std::filesystem::path resolvedFilePath() const;
    void saveScene(const std::vector<GameObject *> &gameObjects) const;

  private:
    std::filesystem::path writeScene(const std::vector<GameObject *> &gameObjects) const;
};
