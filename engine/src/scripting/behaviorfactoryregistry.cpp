#include "scripting/behaviorfactoryregistry.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "platformator/behavior.h"

void BehaviorFactoryRegistry::registerFactory(const std::string& typeName,
                                              std::function<Behavior*()> factory) {
    if (!factory) {
        throw std::invalid_argument("Behavior factory for '" + typeName + "' must not be null");
    }
    registrations[typeName].factory = std::move(factory);
}

void BehaviorFactoryRegistry::registerDescriptorProvider(
    const std::string& typeName, platformator::ScriptDescriptorProvider provider) {
    if (provider != nullptr) {
        registrations[typeName].descriptorProviders.push_back(provider);
    }
}

void BehaviorFactoryRegistry::registerInspectionProvider(
    const std::string& typeName, platformator::ScriptInspectionProvider provider) {
    if (provider != nullptr) {
        registrations[typeName].inspectionProvider = provider;
    }
}

platformator::ScriptInspectionResult BehaviorFactoryRegistry::inspectFields(
    std::string_view typeName, const Behavior& instance,
    platformator::ScriptInspectionLimits limits) const {
    const auto entry = registrations.find(typeName);
    if (entry == registrations.end() || entry->second.inspectionProvider == nullptr) {
        return {};
    }
    return entry->second.inspectionProvider(instance,
                                            platformator::bounded_script_inspection_limits(limits));
}

Behavior* BehaviorFactoryRegistry::createBehavior(std::string_view typeName) const {
    const auto entry = registrations.find(typeName);
    return entry != registrations.end() && entry->second.factory ? entry->second.factory()
                                                                 : nullptr;
}

std::optional<platformator::ScriptDescriptor> BehaviorFactoryRegistry::findDescriptor(
    std::string_view typeName) const {
    const auto entry = registrations.find(typeName);
    if (entry == registrations.end() || !entry->second.factory) {
        return std::nullopt;
    }
    const auto& providers = entry->second.descriptorProviders;
    if (providers.empty()) {
        return platformator::ScriptDescriptor{std::string(typeName), false, {}};
    }
    auto descriptor = providers.front()();
    descriptor.name = std::string(typeName);
    descriptor.fieldSchemaAvailable = true;
    if (providers.size() > 1) {
        const auto expected = platformator::script_descriptor_json(descriptor);
        for (std::size_t index = 1; index < providers.size(); ++index) {
            auto duplicate = providers[index]();
            duplicate.name = descriptor.name;
            duplicate.fieldSchemaAvailable = true;
            if (platformator::script_descriptor_json(duplicate) != expected) {
                throw std::runtime_error("inconsistent behavior descriptors registered for '" +
                                         descriptor.name + "'");
            }
        }
    }
    return descriptor;
}

std::vector<platformator::ScriptDescriptor> BehaviorFactoryRegistry::registeredDescriptors() const {
    std::vector<std::string> names;
    names.reserve(registrations.size());
    for (const auto& [name, registration] : registrations) {
        if (registration.factory) {
            names.push_back(name);
        }
    }
    std::sort(names.begin(), names.end());

    std::vector<platformator::ScriptDescriptor> descriptors;
    descriptors.reserve(names.size());
    for (const auto& name : names) {
        if (auto descriptor = findDescriptor(name)) {
            descriptors.push_back(std::move(*descriptor));
        }
    }
    return descriptors;
}
