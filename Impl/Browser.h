#pragma once

#include "ProjectInterface/Types.h"

MAA_PROJECT_INTERFACE_NS_BEGIN

inline RuntimeParam::BrowserParam browser_params(const json::object& project, const json::object& local)
{
    RuntimeParam::BrowserParam result;
    const auto mode = project.get("connection", "Attach");
    result.input = project.get("input", "Mouse") == "Touch" ? MaaBrowserInputMethod_Touch : MaaBrowserInputMethod_Mouse;
    if (mode != "Endpoint") {
        result.user_data_dir = local.get("user_data_dir", "");
    }
    if (mode == "Launch") {
        result.mode = MaaBrowserConnectionMode_Launch;
        result.url = project.get("url", "");
        result.headless = project.get("headless", false);
        result.width = project.get("width", 0);
        result.height = project.get("height", 0);
        result.executable = local.get("executable", "");
    }
    else {
        if (mode == "Endpoint") {
            result.mode = MaaBrowserConnectionMode_Endpoint;
            result.endpoint = project.get("endpoint", local.get("endpoint", ""));
        }
        result.target_id = local.get("target_id", "");
    }
    return result;
}

MAA_PROJECT_INTERFACE_NS_END
