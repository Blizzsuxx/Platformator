#pragma once

#include <json.hpp>
#include <memory>

#include "platformator/referenceresolver.h"

class Component;
class Animator;
void deserialize(const nlohmann::json&, Animator&, platformator::ReferenceResolver&);
void deserialize(const nlohmann::json&, platformator_detail::AnimationClipResource&,
                 platformator::ReferenceResolver&);

namespace platformator_detail {
std::unique_ptr<Component> deserializeComponent(const nlohmann::json&,
                                                platformator::ReferenceResolver&);
}
