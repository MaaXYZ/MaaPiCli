#include "MaaFramework/MaaAPI.h"
#include "MaaPlugin/MaaCustomControllerPlugin.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

uint32_t GetApiVersion()
{
    return MAA_CUSTOM_CONTROLLER_PLUGIN_API_VERSION;
}

MaaBool CreateCustomController(const char*, MaaCustomControllerPluginInstance* instance)
{
    static const auto callbacks = [] {
        MaaCustomControllerCallbacks table { };
        table.connect = [](void*) -> MaaBool {
            std::ofstream("connecting").put('\n');
            if (std::filesystem::exists("hold-connect")) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (!std::filesystem::exists("release-connect") && std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
            return true;
        };
        table.request_uuid = [](void*, MaaStringBuffer* out) -> MaaBool {
            return MaaStringBufferSet(out, "test");
        };
        table.get_features = [](void*) -> MaaControllerFeature {
            return MaaControllerFeature_None;
        };
        table.screencap = [](void*, MaaImageBuffer* out) -> MaaBool {
            static uint8_t pixels[2][2][3] { };
            return MaaImageBufferSetRawData(out, pixels, 2, 2, 16);
        };
        table.click_key = [](int32_t key, void*) -> MaaBool {
            std::ofstream(key == 4 ? "last-key" : "queued-key").put('\n');
            return true;
        };
        return table;
    }();
    instance->callbacks = &callbacks;
    instance->callbacks_size = sizeof(callbacks);
    return true;
}

void ReleaseCustomController(void*)
{
    std::ofstream("released").put('\n');
}
