#pragma once

#include <string_view>

#include "MaaFramework/MaaDef.h"

namespace MaaPiCliMacOSInput
{
struct Method
{
    std::string_view name;
    MaaMacOSInputMethod value;
};

inline constexpr Method kMethods[] = {
    { "GlobalEvent", MaaMacOSInputMethod_GlobalEvent },
    { "PostToPid", MaaMacOSInputMethod_PostToPid },
    { "Gesture", MaaMacOSInputMethod_Gesture },
};

inline constexpr const Method* find(std::string_view name)
{
    for (const auto& method : kMethods) {
        if (method.name == name) {
            return &method;
        }
    }
    return nullptr;
}

inline constexpr const Method& resolve(std::string_view project)
{
    const auto* method = find(project);
    return method ? *method : kMethods[0];
}
}
