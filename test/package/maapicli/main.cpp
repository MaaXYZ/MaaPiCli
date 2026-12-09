#include "ProjectInterface/Parser.h"
#include <iostream>
#include <meojson/json.hpp>
#include <type_traits>
#include <variant>

using MAA_PROJECT_INTERFACE_NS::RuntimeParam;

// Downstream clients can exhaustively visit this variant and use its existing alternative indices.
using OriginalControllerParam = std::variant<
    std::monostate,
    RuntimeParam::AdbParam,
    RuntimeParam::IOSParam,
    RuntimeParam::Win32Param,
    RuntimeParam::MacOSParam,
    RuntimeParam::PlayCoverParam,
    RuntimeParam::GamepadParam,
    RuntimeParam::LinuxParam,
    RuntimeParam::CustomParam>;
static_assert(std::is_same_v<decltype(RuntimeParam::controller_param), OriginalControllerParam>);

int main()
{
    std::cerr << "package test: entering main\n";
    std::cerr.flush();

    auto value = json::parse("{}");
    if (!value) {
        std::cerr << "failed to parse test JSON\n";
        return 1;
    }

    std::cerr << "package test: parsed JSON\n";
    std::cerr.flush();

    if (MAA_PROJECT_INTERFACE_NS::Parser::parse_interface(*value)) {
        std::cerr << "an empty object must not be a valid interface\n";
        return 1;
    }

    std::cerr << "package test: rejected empty interface\n";
    std::cerr.flush();

    return 0;
}
