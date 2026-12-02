#pragma once

#include <string>

#include "platformator/debugsettings.h"

namespace platformator_detail
{
DebugSettings parseDebugDrawSettings(const std::string &value);
}
