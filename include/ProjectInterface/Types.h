#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include <meojson/json.hpp>

#include "MaaFramework/MaaDef.h"
#include "ProjectInterface/Conf.h"

MAA_PROJECT_INTERFACE_NS_BEGIN

struct InterfaceData
{
    using Welcome = std::variant<std::string, std::vector<std::string>>;

    struct Controller
    {
        struct CustomConfig
        {
            std::string library;
            json::object config;

            MEO_JSONIZATION(library, MEO_OPT config);
        };

        struct IOSConfig
        {
            std::string udid;
            std::string connection;
            std::string screencap;
            json::object config;

            std::optional<MaaIOSConnectionMethod> connection_method() const
            {
                if (connection.empty() || connection == "Auto") {
                    return MaaIOSConnectionMethod_Auto;
                }
                if (connection == "USB") {
                    return MaaIOSConnectionMethod_USB;
                }
                if (connection == "WiFi") {
                    return MaaIOSConnectionMethod_WiFi;
                }
                return std::nullopt;
            }

            MEO_JSONIZATION(MEO_OPT udid, MEO_OPT connection, MEO_OPT screencap, MEO_OPT config);
        };

        struct Win32Config
        {
            std::string class_regex;
            std::string window_regex;
            std::string screencap;
            std::string mouse;
            std::string keyboard;
            bool deferred_binding = false;

            MEO_JSONIZATION(
                MEO_OPT class_regex,
                MEO_OPT window_regex,
                MEO_OPT screencap,
                MEO_OPT mouse,
                MEO_OPT keyboard,
                MEO_OPT deferred_binding);
        };

        struct MacOSConfig
        {
            std::string title_regex;
            std::string screencap;
            std::string input;

            MEO_JSONIZATION(MEO_OPT title_regex, MEO_OPT screencap, MEO_OPT input);
        };

        struct PlayCoverConfig
        {
            std::string address;
            std::string uuid;

            std::string_view resolved_uuid() const { return uuid.empty() ? std::string_view("maa.playcover") : std::string_view(uuid); }

            MEO_JSONIZATION(MEO_OPT address, MEO_OPT uuid);
        };

        struct GamepadConfig
        {
            std::string class_regex;
            std::string window_regex;
            std::string gamepad_type;
            std::string screencap;

            MEO_JSONIZATION(MEO_OPT class_regex, MEO_OPT window_regex, MEO_OPT gamepad_type, MEO_OPT screencap);
        };

        struct LinuxConfig
        {
            std::string screencap;
            std::string input;
            bool use_win32_vk_code = false;
            std::string pipewire_source = "Gamescope";
            std::string wlr_socket_path;

            MEO_JSONIZATION(MEO_OPT screencap, MEO_OPT input, MEO_OPT use_win32_vk_code, MEO_OPT pipewire_source, MEO_OPT wlr_socket_path);
        };

        enum class Type
        {
            Invalid,
            Adb,
            IOS,
            Win32,
            MacOS,
            PlayCover,
            Gamepad,
            Linux,
            Custom,
            Browser,
            HarmonyOS,
            Win32ChildSession,
        };

        std::string name;
        std::string label;
        std::string description;
        Type type = Type::Adb;
        std::optional<std::vector<std::string>> platforms;

        // 是否需要管理员权限（例如某些 Win32 输入方式需要更高权限）
        bool permission_required = false;

        // 分辨率设置，四者互斥
        std::optional<int> display_short_side;            // 默认720
        std::optional<int> display_long_side;
        std::optional<std::array<int, 2>> display_expand; // [width, height], Unity Canvas Scaler "Expand" 语义
        bool display_raw = false;

        // 附加资源路径，在 resource.path 加载完成后额外加载
        std::vector<std::string> attach_resource_path;

        // v2.3.0: 控制器级选项
        std::vector<std::string> option;

        json::object browser;
        IOSConfig ios;
        Win32Config win32;
        MacOSConfig macos;
        PlayCoverConfig playcover;
        GamepadConfig gamepad;
        LinuxConfig lnx;
        std::optional<CustomConfig> custom;

        MEO_JSONIZATION(
            name,
            MEO_OPT label,
            MEO_OPT description,
            type,
            MEO_OPT platforms,
            MEO_OPT permission_required,
            MEO_OPT display_short_side,
            MEO_OPT display_long_side,
            MEO_OPT display_expand,
            MEO_OPT display_raw,
            MEO_OPT attach_resource_path,
            MEO_OPT option,
            MEO_OPT browser,
            MEO_OPT ios,
            MEO_OPT win32,
            MEO_OPT macos,
            MEO_OPT playcover,
            MEO_OPT gamepad,
            MEO_OPT MEO_KEY("linux") lnx,
            MEO_OPT custom);
    };

    struct Resource
    {
        std::string name;
        std::string label;
        std::string description;
        std::vector<std::string> path;
        std::string hash;                    // v2.6.0: 期望的 resource.path 完整性校验值
        std::vector<std::string> controller; // 支持的控制器列表
        std::vector<std::string> option;     // v2.3.0: 资源级选项

        MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, path, MEO_OPT hash, MEO_OPT controller, MEO_OPT option);
    };

    struct Task
    {
        std::string name;
        std::string label;
        std::string description;
        std::string entry;
        bool default_check = false;
        json::object pipeline_override;
        std::vector<std::string> option;
        std::vector<std::string> resource;   // 支持的资源包列表
        std::vector<std::string> controller; // 支持的控制器列表
        std::vector<std::string> group;      // v2.4.0: 所属任务组

        MEO_JSONIZATION(
            name,
            MEO_OPT label,
            MEO_OPT description,
            entry,
            MEO_OPT default_check,
            MEO_OPT pipeline_override,
            MEO_OPT option,
            MEO_OPT resource,
            MEO_OPT controller,
            MEO_OPT group);
    };

    struct Option
    {
        enum class Type
        {
            Select,
            Input,
            Switch,
            Checkbox,
            Hotkey, // v2.8.0
        };

        struct Case
        {
            std::string name;
            std::string label;
            std::string description;
            json::object pipeline_override;
            std::vector<std::string> option; // 子选项

            MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, MEO_OPT pipeline_override, MEO_OPT option);
        };

        struct Input
        {
            enum class InputType
            {
                Text,
                File,
                Directory,
            };

            enum class PipelineType
            {
                String,
                Int,
                Bool,
            };

            std::string name;
            std::string label;
            std::string description;
            std::string default_;
            InputType input_type = InputType::Text;
            PipelineType pipeline_type = PipelineType::String;
            std::string verify;      // regex
            std::string pattern_msg; // 验证失败提示
            bool password = false;

            MEO_JSONIZATION(
                name,
                MEO_OPT label,
                MEO_OPT description,
                MEO_OPT MEO_KEY("default") default_,
                MEO_OPT input_type,
                MEO_OPT pipeline_type,
                MEO_OPT verify,
                MEO_OPT pattern_msg,
                MEO_OPT password);
        };

        struct Hotkey // v2.8.0
        {
            std::string name;
            std::string label;
            std::string description;
            std::string default_; // human-readable combo, e.g. "Ctrl+A"

            MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, MEO_OPT MEO_KEY("default") default_);
        };

        Type type = Type::Select;
        std::string label;
        std::string description;
        std::vector<std::string> controller; // v2.3.0: applicable controllers
        std::vector<std::string> resource;   // v2.3.0: applicable resources
        std::vector<Case> cases;
        std::vector<Input> inputs;
        std::vector<Hotkey> hotkeys;                                      // v2.8.0: for hotkey type
        json::object pipeline_override;                                   // for input/hotkey type
        std::variant<std::string, std::vector<std::string>> default_case; // string for select/switch, array for checkbox
        std::optional<size_t> min_count;                                  // v2.10.1: for checkbox
        std::optional<size_t> max_count;                                  // v2.10.1: for checkbox

        MEO_JSONIZATION(
            MEO_OPT type,
            MEO_OPT label,
            MEO_OPT description,
            MEO_OPT controller,
            MEO_OPT resource,
            MEO_OPT cases,
            MEO_OPT inputs,
            MEO_OPT hotkeys,
            MEO_OPT pipeline_override,
            MEO_OPT default_case,
            MEO_OPT min_count,
            MEO_OPT max_count);
    };

    struct Agent
    {
        std::string child_exec;
        std::vector<std::string> child_args;
        std::string identifier;

        MEO_JSONIZATION(child_exec, MEO_OPT child_args, MEO_OPT identifier);
    };

    struct Pretask
    {
        std::vector<std::string> resource;
        std::vector<std::string> controller;
        std::string exec;
        std::vector<std::string> args;
        std::string name;
        std::string label;
        std::string description;
        std::string icon;
        std::vector<std::string> option;

        MEO_JSONIZATION(
            MEO_OPT resource,
            MEO_OPT controller,
            exec,
            MEO_OPT args,
            MEO_OPT name,
            MEO_OPT label,
            MEO_OPT description,
            MEO_OPT icon,
            MEO_OPT option);
    };

    struct Group
    {
        std::string name;
        std::string label;
        std::string description;
        std::string icon;
        bool default_expand = true;

        MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, MEO_OPT icon, MEO_OPT default_expand);
    };

    struct Setting
    {
        std::string name;
        std::string label;
        std::string description;
        std::string icon;
        std::vector<std::string> option;
        bool default_expand = true;

        MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, MEO_OPT icon, MEO_OPT option, MEO_OPT default_expand);
    };

    struct Preset
    {
        struct PresetPretask
        {
            std::string name;
            bool enabled = true;
            json::object option;

            MEO_JSONIZATION(name, MEO_OPT enabled, MEO_OPT option);
        };

        struct PresetTask
        {
            std::string name;
            bool enabled = true;
            json::object option;

            MEO_JSONIZATION(name, MEO_OPT enabled, MEO_OPT option);
        };

        std::string name;
        std::string label;
        std::string description;
        std::string icon;
        std::vector<std::string> controller; // v2.10.4: applicable controllers
        std::optional<std::vector<PresetPretask>> pretask;
        std::vector<PresetTask> task;

        MEO_JSONIZATION(name, MEO_OPT label, MEO_OPT description, MEO_OPT icon, MEO_OPT controller, MEO_OPT pretask, task);
    };

    int interface_version = 2;
    std::unordered_map<std::string, std::string> languages; // 语言代码 -> 翻译文件路径
    std::string name;
    std::string label;
    std::string title;
    std::string version;
    std::optional<Welcome> welcome; // v2.10.2: string or ordered non-empty string array
    std::string description;
    std::string contact;
    std::string license;
    std::string github;
    std::string mirrorchyan_rid;
    std::optional<bool> mirrorchyan_multiplatform;

    std::vector<Controller> controller;
    std::vector<Resource> resource;
    std::vector<Task> task;
    std::unordered_map<std::string, Option> option;
    std::variant<Agent, std::vector<Agent>> agent;
    std::optional<std::variant<Pretask, std::vector<Pretask>>> pretask;

    std::vector<std::string> global_option; // v2.3.0
    std::vector<Group> group;               // v2.4.0
    std::vector<Preset> preset;             // v2.3.0
    std::vector<Setting> setting;           // v2.8.0
    std::vector<std::string> import_;

    MEO_JSONIZATION(
        interface_version,
        MEO_OPT languages,
        MEO_OPT name,
        MEO_OPT label,
        MEO_OPT title,
        MEO_OPT version,
        MEO_OPT welcome,
        MEO_OPT description,
        MEO_OPT contact,
        MEO_OPT license,
        MEO_OPT github,
        MEO_OPT mirrorchyan_rid,
        MEO_OPT mirrorchyan_multiplatform,
        controller,
        resource,
        MEO_OPT task,
        MEO_OPT option,
        MEO_OPT agent,
        MEO_OPT pretask,
        MEO_OPT global_option,
        MEO_OPT group,
        MEO_OPT preset,
        MEO_OPT setting,
        MEO_OPT MEO_KEY("import") import_);
};

struct ImportData
{
    std::vector<InterfaceData::Task> task;
    std::unordered_map<std::string, InterfaceData::Option> option;
    std::vector<std::string> global_option;
    std::vector<InterfaceData::Group> group;
    std::optional<std::variant<InterfaceData::Pretask, std::vector<InterfaceData::Pretask>>> pretask;
    std::vector<InterfaceData::Preset> preset;
    std::vector<InterfaceData::Setting> setting;

    MEO_JSONIZATION(MEO_OPT task, MEO_OPT option, MEO_OPT global_option, MEO_OPT group, MEO_OPT pretask, MEO_OPT preset, MEO_OPT setting);
};

struct Configuration
{
    struct Option;

    struct Pretask
    {
        std::string name;
        std::vector<Option> option;

        bool operator==(const Pretask&) const = default;

        MEO_JSONIZATION(name, MEO_OPT option);
    };

    struct Controller
    {
        std::string name;
        InterfaceData::Controller::Type type = InterfaceData::Controller::Type::Adb;

        bool operator==(const Controller&) const = default;

        MEO_JSONIZATION(name);
    };

    struct Win32Config
    {
        void* hwnd = nullptr;
        std::wstring class_name;
        std::wstring window_name;

        bool operator==(const Win32Config&) const = default;
    };

    struct MacOSConfig
    {
        uint32_t window_id = 0;
        std::string title;

        bool operator==(const MacOSConfig&) const = default;

        MEO_JSONIZATION(MEO_OPT window_id, MEO_OPT title);
    };

    struct AdbConfig
    {
        std::string name;
        std::string adb_path;
        std::string address;

        bool operator==(const AdbConfig&) const = default;

        MEO_JSONIZATION(name, adb_path, address);
    };

    struct HarmonyOSConfig
    {
        std::string hdc_path;
        std::string hdc_serial;

        bool valid() const { return !hdc_path.empty() && !hdc_serial.empty(); }

        bool operator==(const HarmonyOSConfig&) const = default;

        MEO_JSONIZATION(hdc_path, hdc_serial);
    };

    struct IOSConfig
    {
        std::string udid;

        bool operator==(const IOSConfig&) const = default;

        MEO_JSONIZATION(MEO_OPT udid);
    };

    struct PlayCoverConfig
    {
        std::string address;
        std::string uuid;

        bool operator==(const PlayCoverConfig&) const = default;

        MEO_JSONIZATION(MEO_OPT address, MEO_OPT uuid);
    };

    struct GamepadConfig
    {
        void* hwnd = nullptr;
        std::wstring class_name;
        std::wstring window_name;

        bool operator==(const GamepadConfig&) const = default;
    };

    struct LinuxConfig
    {
        std::string wlr_socket_path;
        std::string weston_socket_path;
        int uinput_screen_width = 0;
        int uinput_screen_height = 0;
        std::string eis_socket_path;

        bool operator==(const LinuxConfig&) const = default;

        MEO_JSONIZATION(
            MEO_OPT wlr_socket_path,
            MEO_OPT weston_socket_path,
            MEO_OPT uinput_screen_width,
            MEO_OPT uinput_screen_height,
            MEO_OPT eis_socket_path);
    };

    struct Option
    {
        std::string name;
        std::string value;                                   // for select/switch
        std::vector<std::string> values;                     // for checkbox
        std::unordered_map<std::string, std::string> inputs; // for input type
        // v2.8.0: for hotkey type; human-readable combo per hotkey field name
        std::unordered_map<std::string, std::string> hotkeys;

        bool operator==(const Option&) const = default;

        MEO_JSONIZATION(name, MEO_OPT value, MEO_OPT values, MEO_OPT inputs, MEO_OPT hotkeys);
    };

    struct Task
    {
        std::string name;
        std::vector<Option> option;

        bool operator==(const Task&) const = default;

        MEO_JSONIZATION(name, MEO_OPT option);
    };

    Controller controller;
    json::object browser;
    AdbConfig adb;
    HarmonyOSConfig harmonyos;
    IOSConfig ios;
    Win32Config win32;
    MacOSConfig macos;
    PlayCoverConfig playcover;
    GamepadConfig gamepad;
    LinuxConfig lnx;
    std::string resource;
    std::vector<Task> task;

    std::vector<Option> global_option;                       // v2.3.0
    std::vector<Option> resource_option;                     // v2.3.0
    std::vector<Option> controller_option;                   // v2.3.0
    std::vector<Pretask> pretask;
    std::optional<std::vector<std::string>> enabled_pretask; // v2.10.3: nullopt keeps legacy all-enabled behavior
    std::vector<std::string> last_welcome;                   // v2.10.2; empty means no snapshot
    std::vector<std::string> last_resolved_welcome;          // v2.10.2; empty means no snapshot

    MEO_JSONIZATION(
        controller,
        MEO_OPT browser,
        MEO_OPT adb,
        MEO_OPT harmonyos,
        MEO_OPT ios,
        MEO_OPT macos,
        MEO_OPT playcover,
        MEO_OPT MEO_KEY("linux") lnx,
        resource,
        task,
        MEO_OPT global_option,
        MEO_OPT resource_option,
        MEO_OPT controller_option,
        MEO_OPT pretask,
        MEO_OPT enabled_pretask,
        MEO_OPT last_welcome,
        MEO_OPT last_resolved_welcome);
};

struct RuntimeParam
{
    // 分辨率设置，四者互斥
    struct DisplayConfig
    {
        std::optional<int> short_side;            // 默认720
        std::optional<int> long_side;
        std::optional<std::array<int, 2>> expand; // [width, height], Unity Canvas Scaler "Expand" 语义
        bool raw = false;
    };

    struct AdbParam
    {
        std::string name;
        std::string adb_path;
        std::string address;
        MaaAdbScreencapMethod screencap = MaaAdbScreencapMethod_Default;
        MaaAdbInputMethod input = MaaAdbInputMethod_Default;
        std::string config = "{}";
        std::string agent_path;
    };

    struct CustomParam
    {
        std::string library;
        std::string config;
    };

    struct IOSParam
    {
        std::string udid;
        MaaIOSConnectionMethod connection = MaaIOSConnectionMethod_Auto;
        MaaIOSScreencapMethod screencap = MaaIOSScreencapMethod_Default;
        std::string config;
    };

    struct BrowserParam
    {
        std::string target_id;
        std::string user_data_dir;
        std::string endpoint;
        std::string url;
        std::string executable;
        MaaBrowserConnectionMode mode = MaaBrowserConnectionMode_Attach;
        MaaBrowserInputMethod input = MaaBrowserInputMethod_Default;
        bool headless = false;
        int width = 0;
        int height = 0;

        MaaBrowserConnection connection() const
        {
            return { mode, user_data_dir.c_str(), endpoint.c_str(), url.c_str(), executable.c_str(), headless, width, height };
        }
    };

    struct Win32ChildSessionParam
    {
    };

    struct Win32Param
    {
        void* hwnd = nullptr;
        MaaWin32ScreencapMethod screencap = MaaWin32ScreencapMethod_None;
        MaaWin32InputMethod mouse = MaaWin32InputMethod_None;
        MaaWin32InputMethod keyboard = MaaWin32InputMethod_None;
        bool deferred_binding = false;
    };

    struct MacOSParam
    {
        uint32_t window_id = 0;
        MaaMacOSScreencapMethod screencap = MaaMacOSScreencapMethod_None;
        MaaMacOSInputMethod input = MaaMacOSInputMethod_None;
    };

    struct PlayCoverParam
    {
        std::string address;
        std::string uuid;
    };

    struct GamepadParam
    {
        void* hwnd = nullptr;
        MaaGamepadType gamepad_type = MaaGamepadType_Xbox360;
        MaaWin32ScreencapMethod screencap = MaaWin32ScreencapMethod_None;
    };

    struct LinuxParam
    {
        MaaLinuxScreencapMethod screencap = MaaLinuxScreencapMethod_None;
        MaaLinuxInputMethod input = MaaLinuxInputMethod_None;
        std::string pipewire_source = "Gamescope";
        std::string wlr_socket_path;
        std::string weston_socket_path;
        int uinput_screen_width = 0;
        int uinput_screen_height = 0;
        std::string eis_socket_path;
        bool use_win32_vk_code = false;
    };

    struct Task
    {
        std::string name;
        std::string entry;
        json::value pipeline_override;
    };

    struct Agent
    {
        std::filesystem::path child_exec;
        std::vector<std::string> child_args;
        std::string identifier;
        std::filesystem::path cwd;
        std::unordered_map<std::string, std::string> env_vars; // v2.5.0: PI_* env vars
    };

    struct Pretask
    {
        std::string name;
        std::filesystem::path exec;
        std::vector<std::string> args;
        std::filesystem::path cwd;
    };

    std::variant<std::monostate, AdbParam, IOSParam, Win32Param, MacOSParam, PlayCoverParam, GamepadParam, LinuxParam, CustomParam>
        controller_param;
    std::vector<std::filesystem::path> resource_path;
    size_t primary_resource_count = 0; // resource.path 加载数量，加载完成后、附加资源前校验 hash
    std::string resource_hash;

    std::vector<Task> task;
    std::vector<Pretask> pretask;

    std::vector<Agent> agent;
    DisplayConfig display_config;

    // Keep the public controller_param alternatives stable for exhaustive visitors.
    std::variant<std::monostate, Configuration::HarmonyOSConfig, Win32ChildSessionParam, BrowserParam> extended_controller_param;
};

MAA_PROJECT_INTERFACE_NS_END
