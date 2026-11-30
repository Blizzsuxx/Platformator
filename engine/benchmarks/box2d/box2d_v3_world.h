#pragma once

#include <box2d/box2d.h>

#include <stdexcept>

namespace box2d_bench
{

class WorldV3
{
  public:
    explicit WorldV3(const b2WorldDef &def)
    {
        const b2Version version = b2GetVersion();
        if (version.major != 3 || version.minor != 2 || version.revision != 0)
            throw std::runtime_error("Expected Box2D v3.2.0");

        id = b2CreateWorld(&def);
        if (!b2World_IsValid(id))
            throw std::runtime_error("Could not create Box2D world");
        if (b2World_GetWorkerCount(id) != def.workerCount)
        {
            b2DestroyWorld(id);
            throw std::runtime_error("Box2D could not provide the requested worker count");
        }
    }

    ~WorldV3() { b2DestroyWorld(id); }
    WorldV3(const WorldV3 &) = delete;
    WorldV3 &operator=(const WorldV3 &) = delete;

    b2WorldId id;
};

} // namespace box2d_bench
