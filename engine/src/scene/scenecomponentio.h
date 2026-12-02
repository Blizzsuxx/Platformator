#pragma once

#include <memory>

#include <json.hpp>
#include "platformator/referenceresolver.h"

class Component;
class Animator;
struct AnimationClip;
void deserialize(const nlohmann::json &, Animator &, platformator::ReferenceResolver &);
void deserialize(const nlohmann::json &, AnimationClip &, platformator::ReferenceResolver &);

namespace platformator_detail
{
std::unique_ptr<Component> deserializeComponent(const nlohmann::json &, platformator::ReferenceResolver &);
}
