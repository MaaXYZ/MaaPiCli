#include "CLI/TextFile.h"
#include "CLI/interactor.h"

#include "MaaUtils/Platform.h"
#include "ProjectInterface/Configurator.h"
#include "ProjectInterface/Parser.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

#ifndef _WIN32
#if defined(__APPLE__)
#include <sys/acl.h>
#elif defined(__linux__)
#include <endian.h>
#include <linux/posix_acl_xattr.h>
#include <sys/xattr.h>
#endif
#include <unistd.h>
#endif

namespace
{
int failures = 0;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }
}

std::filesystem::path unique_temp_directory()
{
    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    auto path = std::filesystem::temp_directory_path() / ("maapicli-eof-" + unique);
    std::filesystem::remove_all(path);
    return path;
}

class StreamRedirector
{
public:
    explicit StreamRedirector(std::string input = { })
        : old_input_(std::cin.rdbuf(nullptr))
        , old_output_(std::cout.rdbuf(nullptr))
        , input_stream_(std::move(input))
    {
        std::cin.rdbuf(input_stream_.rdbuf());
        std::cout.rdbuf(output_stream_.rdbuf());
    }

    ~StreamRedirector()
    {
        std::cin.rdbuf(old_input_);
        std::cout.rdbuf(old_output_);
    }

    const std::stringstream& output() const { return output_stream_; }

private:
    std::streambuf* old_input_;
    std::streambuf* old_output_;
    std::stringstream input_stream_;
    std::stringstream output_stream_;
};

void test_custom_controller()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root_dir = unique_temp_directory();
    const auto project_dir = root_dir / "project";
    const auto user_dir = root_dir / "user";
    std::filesystem::create_directories(project_dir);
    std::ofstream(project_dir / "interface.json") << R"({
        "interface_version": 2,
        "controller": [{"name":"device","type":"Custom","custom":{"library":"controllers/device.so","config":{"port":"串口"}}}],
        "resource": [{"name":"default","path":["resource"]}],
        "task": [{"name":"run","entry":"Run","default_check":true}]
    })";
    {
        StreamRedirector redirector("8\n");
        Interactor interactor(user_dir);
        require(
            interactor.load(project_dir) && interactor.interact(),
            "a Custom controller should be selectable without loading its library");
        require(
            redirector.output().str().find("controllers/device.so") != std::string::npos,
            "the preview should show the selected library");
    }
    const auto original_cwd = std::filesystem::current_path();
    std::filesystem::current_path(root_dir);
    Configurator configurator;
    const bool loaded = configurator.load("project", user_dir);
    std::filesystem::current_path(original_cwd);
    require(loaded && configurator.check_configuration(), "the saved Custom controller should reload");
    const auto runtime = configurator.generate_runtime();
    const auto* custom = runtime ? std::get_if<RuntimeParam::CustomParam>(&runtime->controller_param) : nullptr;
    const auto library = custom ? MaaNS::path(custom->library) : std::filesystem::path { };
    require(
        library.is_absolute()
            && std::filesystem::weakly_canonical(library) == std::filesystem::weakly_canonical(project_dir / "controllers" / "device.so"),
        "the library must resolve against the loaded interface even after cwd changes");
    const auto options = custom ? json::parse(custom->config) : std::nullopt;
    require(options && options->get("port", std::string()) == "串口", "the factory should receive UTF-8 JSON configuration");
    auto project = json::open(project_dir / "interface.json").value();
#if defined(_WIN32)
    project["controller"][0]["platforms"] = json::array { "linux" };
#else
    project["controller"][0]["platforms"] = json::array { "windows" };
#endif
    std::ofstream(project_dir / "interface.json") << project.dumps();
    {
        StreamRedirector redirector("");
        Interactor interactor(user_dir);
        require(interactor.load(project_dir) && !interactor.run(), "a saved unavailable controller must stop the run");
        require(
            redirector.output().str().find("select another controller") != std::string::npos,
            "explain how to recover the configuration");
    }
    std::filesystem::remove_all(root_dir);
}

void test_project_targets()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    const auto user = root / "user";
    std::filesystem::create_directories(root);
    std::ofstream(root / "interface.json") << R"json({
        "interface_version": 2,
        "controller": [{"name":"win","type":"Win32","win32":{"window_regex":"^MaaPiCliMissingWindowForColdStartTest$"}}],
        "resource": [{"name":"default","path":["resource"]}],
        "task": [{"name":"start","entry":"Start","default_check":true}]
    })json";
    std::filesystem::create_directories(user / "config");
    const auto path = user / "config/maa_pi_config.json";
    std::ofstream(path) << R"({
        "controller":{"name":"win"}, "resource":"default", "task":[{"name":"start"}],
        "win32":{"bind_later":true, "child_session":true},
        "gamepad":{"gamepad_type":"DualShock4"},
        "adb":{"name":"test","adb_path":"adb","address":"device",
               "harmonyos":{"hdc_path":"hdc","serial":"test"},"modavd":{"path":"dir","console_port":5554}}
    })";
    Configurator configurator;
    require(configurator.load(root, user) && configurator.check_configuration(), "old target flags should not prevent loading");
    const auto runtime = configurator.generate_runtime();
    require(runtime && !Runner::run(*runtime), "Win32 cannot run without a selected window");
    {
        StreamRedirector streams;
        Interactor cli(user);
        require(cli.load(root) && !cli.run(), "direct mode must still resolve the project window");
        require(streams.output().str().find("Select Win32 target") == std::string::npos, "no local target menu");
    }
    int target = 0;
    configurator.configuration().win32.hwnd = &target;
    require(configurator.save(user) && configurator.save(user), "saving a selected window should succeed");
    const auto attached = configurator.generate_runtime();
    require(
        attached && std::get<RuntimeParam::Win32Param>(attached->controller_param).hwnd == &target,
        "saving should preserve the live HWND in memory");
    const auto saved = json::open(path);
    require(
        saved && !saved->contains("win32") && !saved->contains("gamepad") && !saved->at("adb").contains("modavd")
            && !saved->at("adb").contains("harmonyos") && saved->at("adb").get("address", std::string()) == "device",
        "saving must drop obsolete overrides and keep the ADB endpoint");
    Configurator restarted;
    require(restarted.load(root, user) && !restarted.configuration().win32.hwnd, "a fresh process should reselect the window");

    std::ofstream(root / "interface.json") << R"json({
        "interface_version": 2,
        "controller": [{"name":"win","type":"Win32","win32":{"screencap":"PrintWindow"}},
                       {"name":"front","type":"Win32","win32":{"screencap":"Foreground"}},
                       {"name":"back","type":"Win32","win32":{"screencap":"Background"}}],
        "resource": [{"name":"default","path":["resource"]}],
        "task": [{"name":"start","entry":"Start","default_check":true}]
    })json";
    require(restarted.load(root, user), "the explicit Win32 capture method should load");
    restarted.configuration().win32.hwnd = &target;
    const auto explicit_capture = restarted.generate_runtime();
    require(
        explicit_capture
            && std::get<RuntimeParam::Win32Param>(explicit_capture->controller_param).screencap == MaaWin32ScreencapMethod_PrintWindow,
        "an explicit capture method should stay selected when starting on a window");
    restarted.configuration().controller.name = "front";
    const auto front = restarted.generate_runtime();
    require(
        front && std::get<RuntimeParam::Win32Param>(front->controller_param).screencap == MaaWin32ScreencapMethod_Foreground,
        "honor Foreground");
    restarted.configuration().controller.name = "back";
    const auto back = restarted.generate_runtime();
    require(
        back && std::get<RuntimeParam::Win32Param>(back->controller_param).screencap == MaaWin32ScreencapMethod_Background,
        "honor Background");
    std::filesystem::remove_all(root);
}

void test_controller_declarations()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    auto project = json::parse(R"({
        "interface_version":2,
        "controller":[{"name":"cold","type":"Win32","win32":{"deferred_binding":true}},
                      {"name":"desktop","type":"Win32ChildSession"},
                      {"name":"hdc","type":"HarmonyOS"},
                      {"name":"web","type":"Browser","browser":{"connection":"Launch","url":"https://example.org","width":800,"height":600,"headless":true,"input":"Touch"}},
                      {"name":"existing","type":"Browser","browser":{"connection":"Endpoint","endpoint":"http://localhost:9222"}}],
        "agent":{"child_exec":"agent"},
        "resource":[{"name":"default","path":["resource"]}],"task":[{"name":"run","entry":"Run"}]})")
                       .value();
    for (auto key : { "class_regex", "window_regex" }) {
        auto invalid = project;
        invalid["controller"][0]["win32"][key] = "";
        require(!Parser::parse_interface(invalid), "even an empty regex conflicts with deferred binding");
    }
    auto invalid = project;
    invalid["controller"][3]["browser"].erase("width");
    require(!Parser::parse_interface(invalid), "Launch requires paired dimensions");
    invalid = project;
    invalid["controller"][3]["browser"]["url"] = "https://";
    require(!Parser::parse_interface(invalid), "Launch requires a host");
    invalid = project;
    invalid["controller"][4]["browser"]["endpoint"] = "ws://localhost:9222/devtools/page/1";
    require(!Parser::parse_interface(invalid), "Endpoint requires a browser endpoint, not a page websocket");
    invalid = project;
    invalid["controller"][3]["browser"]["executable"] = "chrome";
    require(!Parser::parse_interface(invalid), "The browser executable is local to the client");
    const auto root = unique_temp_directory();
    const auto user = root / "user";
    std::filesystem::create_directories(root);
    std::ofstream(root / "interface.json") << project;
    Configurator cli;
    require(cli.load(root, user), "load PI 2.13 controllers");
    auto& config = cli.configuration();
    config.resource = "default";
    config.task.emplace_back().name = "run";
    config.controller.name = "cold";
    config.win32.hwnd = &cli;
    const auto cold = cli.generate_runtime();
    auto* win = cold ? std::get_if<RuntimeParam::Win32Param>(&cold->controller_param) : nullptr;
    require(win && win->deferred_binding && !win->hwnd, "cold start ignores an old HWND");
    require(
        cold && !json::parse(cold->agent.at(0).env_vars.at("PI_CONTROLLER"))->at("win32").contains("class_regex"),
        "deferred binding must not serialize an initial filter");
    config.controller.name = "desktop";
    const auto desktop = cli.generate_runtime();
#ifdef _WIN32
    require(
        desktop && std::holds_alternative<RuntimeParam::Win32ChildSessionParam>(desktop->extended_controller_param),
        "child desktop needs no window");
#else
    require(!desktop, "child desktop is Windows only");
#endif
    config.controller.name = "hdc";
    config.harmonyos = Configuration::HarmonyOSConfig { "hdc", "" };
    require(!cli.generate_runtime(), "HDC serial is required");
    config.harmonyos.hdc_serial = "test-serial";
    require(cli.save(user), "save HDC selection");
    Configurator restored;
    require(restored.load(root, user), "reload HDC selection");
    auto hdc = restored.generate_runtime();
    require(
        hdc && std::get<Configuration::HarmonyOSConfig>(hdc->extended_controller_param).hdc_serial == "test-serial"
            && hdc->agent.at(0).env_vars.at("PI_CONTROLLER").find("hdc_serial") == std::string::npos,
        "HDC selection stays local");
    config.controller.name = "web";
    config.browser = { { "target_id", "old" }, { "url", "https://other.invalid" }, { "executable", "chrome" } };
    const auto launch = cli.generate_runtime();
    auto* browser = launch ? std::get_if<RuntimeParam::BrowserParam>(&launch->extended_controller_param) : nullptr;
    require(
        browser && browser->mode == MaaBrowserConnectionMode_Launch && browser->target_id.empty() && browser->url == "https://example.org"
            && browser->headless && browser->input == MaaBrowserInputMethod_Touch && browser->width == 800 && browser->height == 600
            && browser->executable == "chrome",
        "Launch combines project settings with local browser path");
    config.controller.name = "existing";
    config.browser = { { "endpoint", "http://other.invalid" }, { "target_id", "tab" } };
    const auto existing = cli.generate_runtime();
    browser = existing ? std::get_if<RuntimeParam::BrowserParam>(&existing->extended_controller_param) : nullptr;
    require(
        browser && browser->endpoint == "http://localhost:9222" && browser->target_id == "tab"
            && browser->input == MaaBrowserInputMethod_Mouse,
        "use the declared endpoint");
    std::filesystem::remove_all(root);
}

void test_browser_selection()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    const auto user = root / "user";
    const auto profile = MaaNS::path_to_utf8_string(root / "offline-profile");
    std::filesystem::create_directories(user / "config");
    std::ofstream(root / "interface.json") << R"({
        "interface_version":2,
        "controller":[{"name":"previous","type":"Adb"},{"name":"web","type":"Browser"}],
        "resource":[{"name":"default","path":["resource"]}],
        "task":[{"name":"run","entry":"Run"}],
        "pretask":{"exec":"/bin/sh","args":["-c","echo ready >> runs.txt"]}
    })";
    std::ofstream(user / "config/maa_pi_config.json") << R"({
        "controller":{"name":"previous"},"resource":"default","task":[{"name":"run"}]
    })";
    {
        // A failed switch followed by a successful resource selection must not save the failed controller.
        StreamRedirector streams("1\n2\n" + profile + "\n2\n8\n");
        Interactor interactor(user);
        require(interactor.load(root) && interactor.interact(), "failed page discovery should return to the menu");
    }
    Configurator restored;
    require(restored.load(root, user), "reload after a failed controller switch");
    auto& config = restored.configuration();
    require(config.controller.name == "previous" && config.browser.empty(), "keep the original controller if discovery failed");
#ifndef _WIN32
    config.controller.name = "web";
    config.browser = { { "user_data_dir", profile }, { "target_id", "saved" } };
    require(restored.save(user), "save an offline browser profile");
    {
        StreamRedirector streams;
        Interactor interactor(user);
        require(interactor.load(root) && !interactor.run(), "an offline profile cannot reconnect");
    }
    std::ifstream runs(root / "runs.txt");
    require(std::string(std::istreambuf_iterator<char>(runs), { }) == "ready\n", "run pretasks once before reconnecting to the browser");
    runs.close();
#endif
    std::filesystem::remove_all(root);
}

void test_gamepad()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    std::filesystem::create_directories(root);
    int target = 0;
    std::ofstream(root / "interface.json") << R"({
        "interface_version":2,
        "controller":[{"name":"pad","type":"Gamepad","gamepad":{"gamepad_type":"DS4","screencap":"PrintWindow"}},
                      {"name":"default-pad","type":"Gamepad"}],
        "resource":[{"name":"default","path":["resource"]}],"task":[{"name":"start","entry":"Start"}]})";
    Configurator pad;
    require(pad.load(root, root / "pad-user"), "load gamepad settings");
    auto& config = pad.configuration();
    config.resource = "default";
    config.task.emplace_back().name = "start";
    config.controller.name = "pad";
    config.gamepad.hwnd = &target;
    const auto selected = pad.generate_runtime();
    const auto* gamepad = selected ? std::get_if<RuntimeParam::GamepadParam>(&selected->controller_param) : nullptr;
    require(
        gamepad && gamepad->gamepad_type == MaaGamepadType_DualShock4 && !gamepad->hwnd
            && gamepad->screencap == MaaWin32ScreencapMethod_None,
        "respect DS4 and ignore capture without a window pattern");
    config.controller.name = "default-pad";
    const auto default_pad = pad.generate_runtime();
    require(
        default_pad && std::get<RuntimeParam::GamepadParam>(default_pad->controller_param).gamepad_type == MaaGamepadType_Xbox360,
        "use the PI default gamepad type");
    std::filesystem::remove_all(root);
}

void test_adb_device()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    const auto user = root / "user";
    std::filesystem::create_directories(root);
    std::ofstream(root / "interface.json") << R"({
        "interface_version":2,
        "welcome": ["First announcement", "Second announcement"],
        "controller":[{"name":"mobile","type":"Adb"}],
        "resource":[{"name":"default","path":["resource"]}],
        "task":[{"name":"key","entry":"PressKey","default_check":true}]
    })";
    {
        StreamRedirector streams("2\nadb\n127.0.0.1:5555\n8\n");
        Interactor cli(user);
        require(cli.load(root) && cli.interact(), "configure an ADB endpoint manually");
        const auto output = streams.output().str();
        const auto first = output.find("First announcement");
        const auto second = output.find("Second announcement");
        require(first < second && second < output.find("Select Android device"), "show announcements in order before device selection");
        require(output.find("First announcement", first + 1) == std::string::npos, "do not repeat first-run announcements");
        require(
            output.find("HarmonyOS") == std::string::npos && output.find("ModAVD") == std::string::npos,
            "only ADB discovery and manual endpoint selection should be offered");
    }
    Configurator configurator;
    require(configurator.load(root, user) && configurator.check_configuration(), "reload the ADB target");
    const auto runtime = configurator.generate_runtime();
    require(
        configurator.configuration().last_resolved_welcome == std::vector<std::string> { "First announcement", "Second announcement" },
        "save the first-run announcements");
    const auto* adb = runtime ? std::get_if<RuntimeParam::AdbParam>(&runtime->controller_param) : nullptr;
    require(
        adb && adb->adb_path == "adb" && adb->address == "127.0.0.1:5555" && adb->config == "{}" && adb->input == MaaAdbInputMethod_Default
            && adb->screencap == MaaAdbScreencapMethod_Default,
        "manual ADB selection only sets the endpoint");
    std::filesystem::remove_all(root);
}

bool wait_for_file(const std::filesystem::path& path, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!std::filesystem::exists(path) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::filesystem::exists(path);
}

void test_cancellation(const std::filesystem::path& library)
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    std::filesystem::create_directories(root / "resource/pipeline");
    std::ofstream(root / "resource/pipeline/input.json") << R"({
        "PressKey":{"recognition":"DirectHit","action":"ClickKey","key":4,"post_delay":10000,
            "focus":{"Node.PipelineNode.Cancelled":{"content":"cancelled-{name}","display":"toast"},
                     "Node.PipelineNode.Failed":{"content":"wrong-failure","display":"toast"}}},
        "NoTemplate":{"recognition":"DirectHit","action":"ClickKey","key":4,"post_delay":10000,
            "focus":{"Node.PipelineNode.Failed":{"content":"wrong-failure","display":"toast"}}},
        "Queued":{"recognition":"DirectHit","action":"ClickKey","key":3}
    })";
    RuntimeParam runtime;
    runtime.controller_param = RuntimeParam::CustomParam { MaaNS::path_to_utf8_string(library), "{}" };
    runtime.resource_path.emplace_back(root / "resource");
    runtime.primary_resource_count = 1;
    runtime.task = { { "key", "PressKey", json::object { } }, { "queued", "Queued", json::object { } } };
    const auto original = std::filesystem::current_path();
    std::filesystem::current_path(root);
    for (std::string_view phase : { "startup", "PressKey", "NoTemplate" }) {
        const bool startup = phase == "startup";
        if (startup) {
            std::ofstream("hold-connect").put('\n');
        }
        else {
            runtime.task.front().entry = phase;
        }
        RunCancellation cancellation;
        require(!cancellation.request(130), "an idle run must reject cancellation");
        bool accepted = false;
        std::thread interrupt([&] {
            if (wait_for_file(startup ? "connecting" : "last-key", std::chrono::seconds(8))) {
                accepted = !cancellation.request(0) && !cancellation.request(-2) && cancellation.request(130);
                cancellation.request(143);
            }
            std::ofstream("release-connect").put('\n');
        });
        StreamRedirector streams;
        const bool completed = Runner::run(runtime, &cancellation);
        interrupt.join();
        if (!startup) {
            const auto output = streams.output().str();
            require(
                (output.find("[focus:toast] cancelled-PressKey") != std::string::npos) == (phase == "PressKey")
                    && output.find("[focus:toast] wrong-failure") == std::string::npos,
                "match the node cancellation template only");
        }
        require(
            accepted && !completed && cancellation.exit_code() == 130,
            "cancel during connection or a task and keep the first exit code");
        require(
            std::filesystem::exists("last-key") != startup && !std::filesystem::exists("queued-key"),
            "cancellation must stop subsequent actions");
        require(std::filesystem::remove("released"), "cancellation must release the controller");
        std::filesystem::remove("last-key");
        std::filesystem::remove("hold-connect");
    }
    std::filesystem::current_path(original);
    std::filesystem::remove_all(root);
}

void test_macos_input_methods()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    std::filesystem::create_directories(root);
    std::ofstream(root / "interface.json") << R"({
        "interface_version": 2,
        "controller": [
            {"name":"native-ios","type":"MacOS","macos":{"input":"Gesture"}},
            {"name":"background","type":"MacOS","macos":{"input":"PostToPid"}},
            {"name":"foreground","type":"MacOS","macos":{"input":"GlobalEvent"}},
            {"name":"default-input","type":"MacOS"}
        ],
        "resource": [{"name":"default","path":["resource"]}],
        "task": [{"name":"run","entry":"Run"}]
    })";
    Configurator configurator;
    require(configurator.load(root, root / "user"), "macOS input methods should load from interface.json");
    auto& config = configurator.configuration();
    config.controller.type = InterfaceData::Controller::Type::MacOS;
    config.resource = "default";
    config.task.emplace_back().name = "run";

    struct InputCase
    {
        const char* controller;
        const char* local;
        MaaMacOSInputMethod method;
        const char* preview;
    };

    const InputCase cases[] = {
        { "native-ios", "GlobalEvent", MaaMacOSInputMethod_Gesture, "Gesture" },
        { "background", "Gesture", MaaMacOSInputMethod_PostToPid, "PostToPid" },
        { "foreground", "Gesture", MaaMacOSInputMethod_GlobalEvent, "GlobalEvent" },
        { "default-input", "Gesture", MaaMacOSInputMethod_GlobalEvent, "GlobalEvent" },
        { "default-input", "", MaaMacOSInputMethod_GlobalEvent, "GlobalEvent" },
        { "default-input", "unknown", MaaMacOSInputMethod_GlobalEvent, "GlobalEvent" },
    };
    for (const auto& [controller, local, method, preview] : cases) {
        config.controller.name = controller;
        const auto user = unique_temp_directory();
        auto saved = json::value(config);
        saved["macos"]["input"] = local;
        std::filesystem::create_directories(user / "config");
        std::ofstream(user / "config/maa_pi_config.json") << saved.to_string();
        Configurator restored;
        require(restored.load(root, user), "the saved macOS input preference should reload");
        const auto runtime = restored.generate_runtime();
        const auto* macos = runtime ? std::get_if<RuntimeParam::MacOSParam>(&runtime->controller_param) : nullptr;
        const std::string description = std::string(controller) + " with local input '" + local + "'";
        require(macos && macos->input == method, "the macOS runtime should resolve " + description);
        {
            StreamRedirector redirector;
            Interactor interactor(user);
            require(interactor.load(root), "the CLI should load " + description);
            interactor.print_config();
            require(
                redirector.output().str().find(std::string("Input: ") + preview + "\n") != std::string::npos,
                "the preview should match the runtime input method for " + description);
        }
        std::filesystem::remove_all(user);
    }
    std::filesystem::remove_all(root);
}

void test_linux_capture_methods()
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    const auto root = unique_temp_directory();
    std::filesystem::create_directories(root);
    const auto user = root / "user";
    const std::pair<const char*, MaaLinuxScreencapMethod> methods[] = {
        { "ExtImage", MaaLinuxScreencapMethod_ExtImage },
        { "Wlr", MaaLinuxScreencapMethod_Wlr },
    };
    for (const auto& [name, method] : methods) {
        std::ofstream(root / "interface.json") << R"({"interface_version":2,
            "controller":[{"name":"device","type":"Linux","linux":{"screencap":")"
                                               << name << R"(","input":"UInput","wlr_socket_path":"wayland-1"}}],
            "resource":[{"name":"default","path":["resource"]}],"task":[{"name":"run","entry":"Run"}]})";
        Configurator configurator;
        require(configurator.load(root, user), "the new Linux capture method should parse");
        auto& config = configurator.configuration();
        config.controller.name = "device";
        config.resource = "default";
        config.task.emplace_back().name = "run";
        const auto runtime = configurator.generate_runtime();
        const auto* lnx = runtime ? std::get_if<RuntimeParam::LinuxParam>(&runtime->controller_param) : nullptr;
        require(
            lnx && lnx->screencap == method && lnx->wlr_socket_path == "wayland-1",
            "the runtime should use the declared capture method and socket");
        config.lnx.wlr_socket_path = "wayland-2";
        const auto overridden = configurator.generate_runtime();
        require(
            overridden && std::get<RuntimeParam::LinuxParam>(overridden->controller_param).wlr_socket_path == "wayland-1",
            "a saved socket must not override the project");
    }
    std::ofstream(root / "interface.json") << R"({"interface_version":2,
        "controller":[{"name":"device","type":"Linux","linux":{"screencap":"Weston","input":"Wlr"}}],
        "resource":[{"name":"default","path":["resource"]}],"task":[{"name":"run","entry":"Run"}]})";
    Configurator weston;
    require(weston.load(root, user), "Weston shares its socket with Wlr input");
    auto& config = weston.configuration();
    config.controller.name = "device";
    config.resource = "default";
    config.task.emplace_back().name = "run";
    config.lnx.wlr_socket_path = "wrong";
    require(!weston.generate_runtime(), "require a local Weston socket");
    config.lnx.weston_socket_path = "wayland-2";
    require(weston.save(user), "save Weston selection");
    Configurator restored;
    require(restored.load(root, user), "reload Weston selection");
    auto run = restored.generate_runtime();
    auto* linux_param = run ? std::get_if<RuntimeParam::LinuxParam>(&run->controller_param) : nullptr;
    require(
        linux_param && linux_param->screencap == MaaLinuxScreencapMethod_Weston && linux_param->weston_socket_path == "wayland-2"
            && linux_param->wlr_socket_path.empty(),
        "use only the selected Weston socket");
    std::filesystem::remove_all(root);
}

void test_preset_controller_filter(const std::filesystem::path& fixture_dir)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto data = Parser::parse_interface(fixture_dir / "interface.json");
    require(
        data && data->preset.size() == 3 && data->preset.back().controller == std::vector<std::string> { "default-controller" },
        "imported presets should retain controller restrictions");

    const auto original_cwd = std::filesystem::current_path();
    for (const auto& controller : { "default-controller", "other-controller" }) {
        const auto root_dir = unique_temp_directory();
        const auto user_dir = root_dir / "user";
        const auto changed_cwd = root_dir / "changed-cwd";
        std::filesystem::create_directories(user_dir / "config");
        std::filesystem::create_directories(changed_cwd);
        const bool is_default = std::string_view(controller) == "default-controller";
        Configuration config;
        config.controller.name = controller;
        config.resource = "default-resource";
        config.task.emplace_back().name = is_default ? "original-task" : "preset-task";
        config.last_welcome = { "stale announcement" };
        config.last_resolved_welcome = config.last_welcome;
        {
            std::ofstream stream(user_dir / "config/maa_pi_config.json");
            stream << config.to_json().dumps();
        }

        {
            StreamRedirector redirector("8\n1\n9\n");
            std::filesystem::current_path(root_dir);
            Interactor interactor("user");
            require(interactor.load(fixture_dir), "controller-filtered preset fixture should load");
            std::filesystem::current_path(changed_cwd);
            require(interactor.interact(), "a visible preset should apply successfully");
            std::filesystem::current_path(original_cwd);
            const auto output = redirector.output().str();
            require(output.find(is_default ? "other-only" : "default-only") == std::string::npos, "inapplicable presets should be hidden");
            require(output.find(is_default ? "default-only" : "other-only") != std::string::npos, "applicable presets should be visible");
            require(output.find("unrestricted") != std::string::npos, "presets without controller restrictions should remain visible");
        }

        const auto saved = Parser::parse_config(user_dir / "config/maa_pi_config.json");
        const auto expected_task = is_default ? "preset-task" : "original-task";
        require(
            saved && saved->task.size() == 1 && saved->task.front().name == expected_task,
            "preset numbering should refer to the filtered list");
        require(
            saved && saved->last_welcome.empty() && saved->last_resolved_welcome.empty(),
            "welcome snapshots should update in the loaded user directory after cwd changes");
        require(!std::filesystem::exists(changed_cwd / "user"), "saving should not create a user directory relative to the changed cwd");
        std::filesystem::remove_all(root_dir);
    }

    const auto user_dir = unique_temp_directory();
    std::filesystem::create_directories(user_dir / "config");
    Configuration config;
    config.controller.name = "default-controller";
    config.resource = "default-resource";
    {
        std::ofstream stream(user_dir / "config/maa_pi_config.json");
        stream << config.to_json().dumps();
    }
    {
        StreamRedirector redirector("8\n");
        Interactor interactor(user_dir);
        require(interactor.load(fixture_dir / "no_match"), "a fixture with no applicable presets should load");
        require(interactor.interact(), "exit should retain its original index when no presets apply");
        require(redirector.output().str().find("Apply preset") == std::string::npos, "the menu should hide unavailable preset actions");
    }
    std::filesystem::remove_all(user_dir);
}

void test_path_inputs_and_agent_environment(const std::filesystem::path& fixture_dir)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto user_dir = unique_temp_directory() / std::filesystem::path(u8"user 数据");
    std::filesystem::create_directories(user_dir / "config");
    Configuration config;
    config.controller.name = "default-controller";
    config.resource = "default-resource";
    {
        std::ofstream stream(user_dir / "config/maa_pi_config.json");
        stream << config.to_json().dumps();
    }

    const std::string file = "C:\\future folder\\配置.json";
    const auto directory = MAA_NS::path_to_utf8_string(user_dir / "future folder");
    {
        StreamRedirector redirector("3\n3\ninvalid.txt\n" + file + "\n" + directory + "\n\n\n\n9\n");
        Interactor interactor(user_dir);
        require(interactor.load(fixture_dir), "file and directory inputs should load without native dialogs");
        require(interactor.interact(), "manual path inputs should save successfully");
        const auto output = redirector.output().str();
        require(
            output.find("file path") != std::string::npos && output.find("directory path") != std::string::npos,
            "path inputs should show hints");
        require(output.find("Expected JSON file") != std::string::npos, "path inputs should retain regular expression validation");
    }

    Configurator reloaded;
    const auto original_cwd = std::filesystem::current_path();
    std::filesystem::current_path(user_dir.parent_path());
    const bool loaded = reloaded.load(fixture_dir, user_dir.filename());
    std::filesystem::current_path(original_cwd);
    require(loaded, "saved paths and a relative user directory should load");
    require(reloaded.configuration().task.size() == 1, "manual path input should add one task");
    if (!reloaded.configuration().task.empty() && !reloaded.configuration().task.front().option.empty()) {
        const auto& inputs = reloaded.configuration().task.front().option.front().inputs;
        require(inputs.at("file") == file && inputs.at("directory") == directory, "saved path strings should remain unchanged");
    }

    std::filesystem::current_path(fixture_dir);
    const auto runtime = reloaded.generate_runtime();
    std::filesystem::current_path(original_cwd);
    require(runtime.has_value(), "path inputs should generate a runtime without requiring paths to exist");
    if (runtime) {
        require(runtime->task.front().pipeline_override.as_array().size() == 2, "escaped path inputs should produce a pipeline override");
        if (runtime->task.front().pipeline_override.as_array().size() == 2) {
            const auto& node = runtime->task.front().pipeline_override.as_array().at(1).at("PathNode");
            require(
                node.at("file") == file && node.at("directory") == directory,
                "pipeline substitution should preserve native path separators");
            require(node.at("embedded") == "prefix:" + file, "embedded path placeholders should remain valid JSON");
            require(node.at("note") == "keep \"quoted\" text", "text input quotes should remain valid JSON");
            require(node.at("count") == 42 && node.at("enabled") == true, "input controls should retain pipeline type conversions");
        }

        require(runtime->agent.size() == 2, "all declared agents should be generated");
        for (const auto& agent : runtime->agent) {
            const auto directory_env = agent.env_vars.find("PI_USER_DATA_DIR");
            const auto directory_path =
                directory_env == agent.env_vars.end() ? std::filesystem::path { } : MAA_NS::path(directory_env->second);
            require(
                directory_path.is_absolute() && std::filesystem::equivalent(directory_path, user_dir),
                "each agent should receive the absolute user directory captured at load, independent of its resource cwd");
            require(agent.env_vars.at("PI_INTERFACE_VERSION") == "v2.13.0", "agents should receive the updated PI capability version");
        }
    }
    std::filesystem::remove_all(user_dir.parent_path());
}

void test_text_content_link_replacement()
{
    const auto root = unique_temp_directory();
    const auto resource = root / "resource";
    const auto outside = root / "outside";
    std::filesystem::create_directories(resource / "docs");
    std::filesystem::create_directories(outside);
    std::ofstream(resource / "docs/text.txt") << "safe text\n";
    std::ofstream(outside / "text.txt") << "outside secret";
    const auto resolved = std::filesystem::canonical(resource / "docs/text.txt");
    require(MaaPiCliText::read_canonical_file(resolved) == "safe text\n", "the checked file handle should return normal text");

    // Simulate replacement after canonicalization/boundary validation, before opening.
    std::filesystem::rename(resource / "docs/text.txt", resource / "docs/original.txt");
    std::error_code ec;
    std::filesystem::create_symlink(outside / "text.txt", resource / "docs/text.txt", ec);
    if (ec) {
#ifdef _WIN32
        std::cerr << "SKIPPED: replacement symlink fixtures: " << ec.message() << '\n';
#else
        require(false, "replacement symlink fixture should be created: " + ec.message());
#endif
        std::filesystem::remove_all(root);
        return;
    }
    require(!MaaPiCliText::read_canonical_file(resolved), "a file replaced by a symlink after validation must not be read");
    std::filesystem::remove(resource / "docs/text.txt");
    std::filesystem::rename(resource / "docs/original.txt", resource / "docs/text.txt");

    std::filesystem::rename(resource / "docs", resource / "original-docs");
    std::filesystem::create_directory_symlink(outside, resource / "docs");
    require(!MaaPiCliText::read_canonical_file(resolved), "a parent directory replaced after validation must not be followed");
    std::filesystem::remove(resource / "docs");
    std::filesystem::rename(resource / "original-docs", resource / "docs");

    std::filesystem::rename(resource, root / "original-resource");
    std::filesystem::create_directories(outside / "docs");
    std::ofstream(outside / "docs/text.txt") << "outside root secret";
    std::filesystem::create_directory_symlink(outside, resource);
    require(!MaaPiCliText::read_canonical_file(resolved), "a resource root replaced after validation must not be followed");
    std::filesystem::remove_all(root);
}

void test_text_content_path_boundaries()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto root = unique_temp_directory();
    const auto resource_dir = root / "resource";
    const auto user_dir = root / "user";
    std::filesystem::create_directories(resource_dir / "docs");
    std::filesystem::create_directories(root / "resource-other");
    std::filesystem::create_directories(user_dir / "config");
    const std::string safe_content = "Text inside the resource directory";
    const std::string secret_content = "SECRET outside the resource directory";
    std::ofstream(resource_dir / "docs/text.txt") << safe_content;
    std::ofstream(root / "secret.txt") << secret_content;
    std::ofstream(root / "resource-other/secret.txt") << secret_content;

    std::vector<std::string> declared {
        "docs/text.txt",
        "docs/../docs/text.txt",
        "../secret.txt",
        "../resource-other/secret.txt",
        MAA_NS::path_to_utf8_string(root / "secret.txt"),
        MAA_NS::path_to_utf8_string(resource_dir / "docs/text.txt"),
        std::string("docs/text.txt\0ignored", 21),
        "docs",
        "missing.txt",
        "Plain welcome text",
        std::string(300, 'x'),
        "https://example.com/welcome.txt",
        "file://" + MAA_NS::path_to_utf8_string(root / "secret.txt"),
    };
    auto expected = declared;
    expected[0] = safe_content;
    expected[1] = safe_content;

    const auto add_symlink_case = [&](const auto& target, const std::string& name, bool directory, const std::string& resolved) {
        std::error_code ec;
        if (directory) {
            std::filesystem::create_directory_symlink(target, resource_dir / name, ec);
        }
        else {
            std::filesystem::create_symlink(target, resource_dir / name, ec);
        }
        if (ec) {
#ifdef _WIN32
            std::cerr << "SKIPPED: symlink case " << name << ": " << ec.message() << '\n';
#else
            require(false, "symlink fixture should be created: " + name + ": " + ec.message());
#endif
            return;
        }
        declared.emplace_back(name + (directory ? "/secret.txt" : ""));
        expected.emplace_back(resolved.empty() ? declared.back() : resolved);
    };
    add_symlink_case(root / "secret.txt", "outside-link", false, "");
    add_symlink_case(root / "resource-other", "outside-directory", true, "");
    add_symlink_case(resource_dir / "docs/text.txt", "inside-link", false, safe_content);
    add_symlink_case(root / "missing.txt", "dangling-link", false, "");

    auto interface = json::parse(R"json({
        "interface_version": 2,
        "controller": [ { "name": "adb-controller", "type": "Adb" } ],
        "resource": [ { "name": "default-resource", "path": [] } ],
        "description": "../secret.txt"
    })json")
                         .value();
    json::array welcome;
    for (const auto& text : declared) {
        welcome.emplace_back(text);
    }
    interface["welcome"] = std::move(welcome);
    std::ofstream(resource_dir / "interface.json") << interface.dumps();
    Configuration config;
    config.controller.name = "adb-controller";
    config.resource = "default-resource";
    std::ofstream(user_dir / "config/maa_pi_config.json") << config.to_json().dumps();

    {
        StreamRedirector redirector;
        Interactor interactor(user_dir);
        require(interactor.load(resource_dir), "text path boundary fixture should load");
        require(interactor.interact(), "text path boundary fixture should exit on EOF");
        const auto output = redirector.output().str();
        require(output.find(secret_content) == std::string::npos, "welcome and description must not disclose files outside resources");
        require(output.find("Description: ../secret.txt") != std::string::npos, "an unsafe description should remain literal text");
    }
    const auto saved = Parser::parse_config(user_dir / "config/maa_pi_config.json");
    require(saved && saved->last_welcome == declared, "declared welcome paths should remain unchanged");
    require(saved && saved->last_resolved_welcome == expected, "only regular files reached by safe relative paths should be read");
    std::filesystem::remove_all(root);
}

#if defined(__APPLE__)
constexpr auto kTestAclType = ACL_TYPE_EXTENDED;

std::optional<std::string> configuration_acl_data(const std::filesystem::path& path)
{
    const auto acl = ::acl_get_file(path.c_str(), kTestAclType);
    if (acl == nullptr) {
        return std::nullopt;
    }

    char* text = ::acl_to_text(acl, nullptr);
    const std::optional<std::string> result = text ? std::optional<std::string>(text) : std::nullopt;
    ::acl_free(text);
    ::acl_free(acl);
    return result;
}

bool install_configuration_acl(const std::filesystem::path& path)
{
    acl_t acl = ::acl_init(1);
    if (acl == nullptr) {
        return false;
    }

    acl_entry_t entry = nullptr;
    acl_permset_t permissions = nullptr;
    uid_t uid = ::geteuid();
    const bool installed = ::acl_create_entry(&acl, &entry) == 0 && ::acl_set_tag_type(entry, ACL_EXTENDED_ALLOW) == 0
                           && ::acl_set_qualifier(entry, &uid) == 0 && ::acl_get_permset(entry, &permissions) == 0
                           && ::acl_clear_perms(permissions) == 0 && ::acl_add_perm(permissions, ACL_READ_DATA) == 0
                           && ::acl_valid(acl) == 0 && ::acl_set_file(path.c_str(), kTestAclType, acl) == 0;
    ::acl_free(acl);
    return installed;
}
#elif defined(__linux__)
constexpr char kPosixAclXattr[] = "system.posix_acl_access";
constexpr char kPosixDefaultAclXattr[] = "system.posix_acl_default";
constexpr uint16_t kAclUserObj = 0x01;
constexpr uint16_t kAclUser = 0x02;
constexpr uint16_t kAclGroupObj = 0x04;
constexpr uint16_t kAclMask = 0x10;
constexpr uint16_t kAclOther = 0x20;
constexpr uint16_t kAclRead = 0x04;
constexpr uint16_t kAclWrite = 0x02;
constexpr uint32_t kAclUndefinedId = 0xffffffff;

void append_le16(std::string& data, uint16_t value)
{
    const auto encoded = htole16(value);
    data.append(reinterpret_cast<const char*>(&encoded), sizeof(encoded));
}

void append_le32(std::string& data, uint32_t value)
{
    const auto encoded = htole32(value);
    data.append(reinterpret_cast<const char*>(&encoded), sizeof(encoded));
}

void append_acl_entry(std::string& data, uint16_t tag, uint16_t permissions, uint32_t qualifier)
{
    append_le16(data, tag);
    append_le16(data, permissions);
    append_le32(data, qualifier);
}

std::optional<std::string> configuration_acl_data(const std::filesystem::path& path)
{
    const auto size = ::getxattr(path.c_str(), kPosixAclXattr, nullptr, 0);
    if (size < 0) {
        return std::nullopt;
    }

    std::string data(static_cast<size_t>(size), '\0');
    const auto actual_size = ::getxattr(path.c_str(), kPosixAclXattr, data.data(), data.size());
    if (actual_size < 0 || actual_size != static_cast<ssize_t>(data.size())) {
        return std::nullopt;
    }
    return data;
}

bool install_configuration_acl(const std::filesystem::path& path)
{
    std::string acl;
    append_le32(acl, POSIX_ACL_XATTR_VERSION);
    append_acl_entry(acl, kAclUserObj, kAclRead | kAclWrite, kAclUndefinedId);
    append_acl_entry(acl, kAclUser, kAclRead, ::geteuid());
    append_acl_entry(acl, kAclGroupObj, 0, kAclUndefinedId);
    append_acl_entry(acl, kAclMask, kAclRead, kAclUndefinedId);
    append_acl_entry(acl, kAclOther, 0, kAclUndefinedId);

    return ::setxattr(path.c_str(), kPosixAclXattr, acl.data(), acl.size(), 0) == 0;
}

bool install_default_configuration_acl(const std::filesystem::path& directory)
{
    std::string acl;
    append_le32(acl, POSIX_ACL_XATTR_VERSION);
    append_acl_entry(acl, kAclUserObj, kAclRead | kAclWrite, kAclUndefinedId);
    append_acl_entry(acl, kAclUser, kAclRead, ::geteuid());
    append_acl_entry(acl, kAclGroupObj, 0, kAclUndefinedId);
    append_acl_entry(acl, kAclMask, kAclRead, kAclUndefinedId);
    append_acl_entry(acl, kAclOther, 0, kAclUndefinedId);

    return ::setxattr(directory.c_str(), kPosixDefaultAclXattr, acl.data(), acl.size(), 0) == 0;
}

bool remove_configuration_acl(const std::filesystem::path& path)
{
    return ::removexattr(path.c_str(), kPosixAclXattr) == 0;
}
#endif
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "--cancellation") {
        test_cancellation(std::filesystem::path(argv[2]));
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--text-content-only") {
        test_text_content_path_boundaries();
        test_text_content_link_replacement();
        return failures == 0 ? 0 : 1;
    }

    const std::filesystem::path fixture_dir = MAAPICLI_TEST_FIXTURE_DIR;
    test_custom_controller();
    test_project_targets();
    test_controller_declarations();
    test_browser_selection();
    test_gamepad();
    test_adb_device();
    test_macos_input_methods();
    test_linux_capture_methods();
    test_preset_controller_filter(fixture_dir.parent_path() / "pi_extensions");
    test_path_inputs_and_agent_environment(fixture_dir.parent_path() / "pi_extensions");
    test_text_content_path_boundaries();
    test_text_content_link_replacement();

    const auto interface = MAA_PROJECT_INTERFACE_NS::Parser::parse_interface(fixture_dir / "interface.json");
    require(interface.has_value() && interface->controller.size() == 2, "the EOF fixture should contain two controllers");

    const auto user_dir = unique_temp_directory();

    {
        StreamRedirector redirector;

        Interactor interactor(user_dir);
        require(interactor.load(fixture_dir), "the EOF interface fixture should load");
        const bool completed = interactor.interact();
        if (!completed) {
            std::cerr << redirector.output().str();
        }
        require(completed, "EOF during first-time setup should exit successfully");
    }

    require(
        !std::filesystem::exists(user_dir / "config/maa_pi_config.json"),
        "EOF during first-time setup should not create a configuration");

    std::filesystem::remove_all(user_dir);

    for (const uint32_t window_id : { 0u, std::numeric_limits<uint32_t>::max() }) {
        const auto resource_dir = unique_temp_directory();
        const auto macos_user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(macos_user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "macos-controller", "type": "MacOS", "macos":{"title_regex":"^MaaPiCliNoSuchWindow$"} } ],
    "resource": [ { "name": "default-resource", "path": [ "resource" ] } ],
    "task": [ { "name": "main-task", "entry": "MainTask" } ],
    "pretask": { "name": "prepare-window", "exec": "/bin/sh", "args": [ "-c", "echo run >> pretask-runs.txt" ] }
}
)json";
        }
        {
            std::ofstream config_stream(macos_user_dir / "config/maa_pi_config.json");
            config_stream << R"json({
    "controller": { "name": "macos-controller" },
    "resource": "default-resource",
    "task": [ { "name": "main-task" } ],
    "macos": { "window_id": )json"
                          << window_id << R"json(, "title": ")json" << (window_id == 0 ? "" : "stale-window") << R"json(" }
})json";
        }

        std::ifstream original_stream(macos_user_dir / "config/maa_pi_config.json");
        const std::string original_config { std::istreambuf_iterator<char>(original_stream), std::istreambuf_iterator<char>() };
        original_stream.close();

        {
            StreamRedirector redirector;
            Interactor interactor(macos_user_dir);
            require(interactor.load(resource_dir), "the macOS window fixture should load");
            require(!interactor.run(), "an unresolved macOS window should not start a controller");
            const bool prompted = redirector.output().str().find("Title regex:") != std::string::npos;
            require(!prompted, "a missing or stale macOS window must use the project regex");
        }

        std::ifstream saved_stream(macos_user_dir / "config/maa_pi_config.json");
        const std::string saved_config { std::istreambuf_iterator<char>(saved_stream), std::istreambuf_iterator<char>() };
        saved_stream.close();
        require(saved_config == original_config, "failed window selection should not save a stale window ID");

        std::ifstream pretask_stream(resource_dir / "pretask-runs.txt");
        const std::string pretask_runs { std::istreambuf_iterator<char>(pretask_stream), std::istreambuf_iterator<char>() };
        pretask_stream.close();
#if defined(__APPLE__)
        require(pretask_runs == "run\n", "macOS pretasks should run once before window selection");
#else
        require(pretask_runs.empty(), "an unsupported macOS controller should not run pretasks");
#endif

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(macos_user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [ { "name": "default-resource", "path": [ "resource" ] } ],
    "global_option": [ "runtime-parent", "runtime-second", "inactive-global-option" ],
    "option": {
        "runtime-parent": {
            "type": "select",
            "default_case": "on",
            "cases": [ { "name": "on", "option": [ "runtime-child" ] } ]
        },
        "runtime-child": {
            "type": "input",
            "inputs": [
                { "name": "child-value", "default": "child-default" },
                { "name": "child-secret", "default": "child-secret", "password": true }
            ]
        },
        "runtime-second": { "type": "input", "inputs": [ { "name": "second-value", "default": "second-default" } ] },
        "inactive-global-option": { "type": "input", "controller": [ "Win32" ] },
        "stale-resource-option": { "type": "input" },
        "stale-runtime-child": { "type": "input" }
    }
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json(
{
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [],
    "resource_option": [ { "name": "stale-resource-option" } ],
    "global_option": [
        { "name": "runtime-parent", "value": "on" },
        { "name": "runtime-child", "inputs": { "child-value": "old-value" } },
        { "name": "runtime-second" },
        { "name": "inactive-global-option" },
        { "name": "stale-runtime-child" }
    ]
}
)json";
        }

        {
            StreamRedirector redirector;
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the runtime completion fixture should load");
            // A taskless interface intentionally fails runtime generation after ensure_runtime_options saves the config.
            require(!interactor.run(), "taskless runtime generation should fail after completing options");
        }

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config" / "maa_pi_config.json");
        require(saved_config.has_value(), "the completed runtime configuration should be saved");
        if (saved_config) {
            const auto names_of = [](const auto& options) {
                std::vector<std::string> names;
                names.reserve(options.size());
                for (const auto& option : options) {
                    names.emplace_back(option.name);
                }
                return names;
            };
            require(
                names_of(saved_config->global_option) == std::vector<std::string> { "runtime-parent", "runtime-child", "runtime-second" },
                "a missing nested runtime option should be completed without changing sibling order");
            const auto& saved_child_inputs = saved_config->global_option.at(1).inputs;
            require(
                saved_child_inputs.at("child-value") == "old-value" && saved_child_inputs.contains("child-secret")
                    && saved_child_inputs.at("child-secret") != "child-secret",
                "existing Input values should be preserved while missing password defaults are stored encrypted");
            require(
                saved_config->global_option.at(2).inputs
                    == std::unordered_map<std::string, std::string> { { "second-value", "second-default" } },
                "missing standalone Input options should use declared defaults during automatic completion");

            MAA_PROJECT_INTERFACE_NS::Configurator reloaded;
            require(reloaded.load(resource_dir, user_dir), "the configuration with automatic Input defaults should reload");
            require(
                reloaded.configuration().global_option.at(1).inputs
                    == std::unordered_map<std::string, std::string> { { "child-value", "old-value" }, { "child-secret", "child-secret" } },
                "missing Input fields should use declared defaults during automatic completion");
            require(saved_config->resource_option.empty(), "an empty runtime option declaration list should be cleaned");
        }

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [
        { "name": "default-resource", "path": [ "resource" ] },
        { "name": "other-resource", "path": [ "resource" ] }
    ],
    "task": [
        { "name": "active-task", "entry": "ActiveTask", "option": [ "active-option" ] },
        { "name": "other-controller-task", "entry": "OtherController", "controller": [ "other-controller" ] },
        { "name": "other-resource-task", "entry": "OtherResource", "resource": [ "other-resource" ] }
    ],
    "option": {
        "active-option": { "type": "input" },
        "inactive-option": { "type": "input" }
    }
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json(
{
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [
        { "name": "active-task", "option": [ { "name": "active-option" } ] },
        { "name": "other-controller-task" },
        { "name": "other-resource-task" }
    ]
}
)json";
        }

        MAA_PROJECT_INTERFACE_NS::Configurator configurator;
        require(configurator.load(resource_dir, user_dir), "the runtime task filtering fixture should load");
        require(configurator.check_configuration(), "the runtime task filtering configuration should be valid");
        const auto runtime = configurator.generate_runtime();
        require(runtime.has_value(), "the runtime task filtering configuration should generate");
        if (runtime) {
            require(
                runtime->task.size() == 1 && runtime->task.front().name == "active-task",
                "tasks from other controller or resource contexts should not generate");
        }

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [ { "name": "default-resource", "path": [] } ],
    "task": [
        { "name": "direct-task", "entry": "DirectTask", "option": [ "direct-option", "later-option" ] },
        { "name": "inactive-task", "entry": "InactiveTask", "controller": [ "other-controller" ], "option": [ "inactive-option" ] }
    ],
    "option": {
        "direct-option": {
            "type": "select",
            "default_case": "on",
            "cases": [ { "name": "on", "option": [ "direct-child" ] }, { "name": "off" } ]
        }
        ,
        "direct-child": { "type": "input" },
        "later-option": { "type": "input" },
        "inactive-option": { "type": "input" }
    }
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json(
{
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [
        {
            "name": "direct-task",
            "option": [ { "name": "direct-option", "value": "on" }, { "name": "later-option" } ]
        },
        {
            "name": "inactive-task"
        }
    ]
}
)json";
        }

        {
            StreamRedirector redirector;
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the direct task completion fixture should load");
            // Runtime generation can still fail without a real resource; option completion must happen first without input.
            require(!interactor.run(), "direct execution after task completion should fail without a real runtime");
        }

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config" / "maa_pi_config.json");
        require(saved_config.has_value(), "the direct-task configuration should be saved");
        require(
            saved_config && saved_config->task.size() == 2 && saved_config->task.front().option.size() == 3
                && saved_config->task.front().option.at(0).value == "on" && saved_config->task.front().option.at(1).name == "direct-child"
                && saved_config->task.front().option.at(2).name == "later-option",
            "a missing direct-task subtree should be completed automatically in declaration order");
        require(
            saved_config && saved_config->task.size() == 2 && saved_config->task.at(1).name == "inactive-task"
                && saved_config->task.at(1).option.empty(),
            "task option completion should preserve inactive tasks without generating their options");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [
        { "name": "initial-resource", "path": [ "resource" ] },
        { "name": "target-resource", "path": [ "resource" ] }
    ],
    "task": [{ "name": "later-active-task", "entry": "LaterActive", "resource": [ "target-resource" ], "option": [ "later-active-option" ] }],
    "option": {
        "later-active-option": {
            "type": "select",
            "default_case": "on",
            "cases": [ { "name": "on", "option": [ "later-active-child" ] }, { "name": "off" } ]
        },
        "later-active-child": { "type": "input" }
    }
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json(
{
    "controller": { "name": "adb-controller" },
    "resource": "initial-resource",
    "task": [
        {
            "name": "later-active-task",
            "option": [ { "name": "later-active-option", "value": "stale" } ]
        }
    ]
}
)json";
        }

        {
            StreamRedirector redirector("2\n2\n7\n\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the stale inactive task fixture should load");
            require(interactor.interact(), "switching resources should recover a stale inactive task option");
        }

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config" / "maa_pi_config.json");
        require(saved_config.has_value(), "the recovered task configuration should be saved");
        require(
            saved_config && saved_config->task.size() == 1 && saved_config->task.front().option.size() == 2
                && saved_config->task.front().option.at(0).value == "on"
                && saved_config->task.front().option.at(1).name == "later-active-child",
            "a stale task option should be recreated automatically after activation");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [ { "name": "default-resource", "path": [ "resource" ] } ],
    "welcome": "Welcome update"
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [],
    "last_welcome": [ "old-welcome" ],
    "last_resolved_welcome": [ "Old welcome" ]
}
)json";
        }

        {
            StreamRedirector redirector("8\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the welcome fixture should load");
            require(interactor.interact(), "exiting after a welcome update should succeed");
            require(redirector.output().str().find("Welcome update") != std::string::npos, "a changed welcome should be shown");
        }

        auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config/maa_pi_config.json");
        require(saved_config.has_value(), "a shown welcome should be persisted immediately");
        require(
            saved_config && saved_config->last_welcome == std::vector<std::string> { "Welcome update" }
                && saved_config->last_resolved_welcome == std::vector<std::string> { "Welcome update" },
            "welcome snapshots should match the shown announcement");

        {
            StreamRedirector redirector("8\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the persisted welcome fixture should reload");
            require(interactor.interact(), "exiting after an unchanged welcome should succeed");
            require(redirector.output().str().find("Welcome update") == std::string::npos, "an unchanged welcome should not be shown");
        }

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "ios", "type": "IOS" }, { "name": "pad", "type": "Gamepad" } ],
    "resource": [
        { "name": "default-resource", "path": [ "resource" ] },
        { "name": "other-resource", "path": [ "resource" ] }
    ],
    "task": [ { "name": "local-task", "entry": "LocalTask" } ],
    "welcome": "Welcome update"
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json({
    "controller": { "name": "ios" },
    "resource": "default-resource",
    "task": [],
    "last_welcome": [ "old-welcome" ],
    "last_resolved_welcome": [ "Old welcome" ]
}
)json";
        }

        MAA_PROJECT_INTERFACE_NS::Configurator first;
        MAA_PROJECT_INTERFACE_NS::Configurator second;
        require(first.load(resource_dir, user_dir), "the first concurrent-save fixture should load");
        require(second.load(resource_dir, user_dir) && second.check_configuration(), "the second concurrent-save fixture should load");
        first.configuration().controller.name = "pad";

        first.configuration().resource = "other-resource";
        require(first.save(user_dir), "the first local configuration edit should save");

        second.configuration().task.emplace_back(MAA_PROJECT_INTERFACE_NS::Configuration::Task { .name = "local-task" });
        require(second.save(user_dir), "the second local configuration edit should save");
        require(
            second.configuration().controller.name == "pad"
                && second.configuration().controller.type == MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::Type::Gamepad,
            "resolving the previous iOS type must not overwrite a concurrent controller selection");

        const auto changed = second.update_welcome_snapshots(user_dir, { "Welcome update" }, { "Welcome update" });
        require(changed.has_value() && *changed, "the changed welcome snapshot should save");

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config/maa_pi_config.json");
        require(
            saved_config && saved_config->resource == "other-resource" && saved_config->task.size() == 1
                && saved_config->task.front().name == "local-task",
            "independent local edits should be preserved together");
        require(
            saved_config && saved_config->last_welcome == std::vector<std::string> { "Welcome update" }
                && saved_config->last_resolved_welcome == std::vector<std::string> { "Welcome update" },
            "updating welcome snapshots should preserve newer configuration settings");
        require(
            !std::filesystem::exists(user_dir / "config/maa_pi_config.json.tmp"),
            "successful configuration writes should not leave a temporary file");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

#ifndef _WIN32
    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [
        { "name": "default-resource", "path": [ "resource" ] },
        { "name": "other-resource", "path": [ "resource" ] }
    ]
}
)json";
        }

        const auto config_path = user_dir / "config/maa_pi_config.json";
        {
            std::ofstream config_stream(config_path);
            config_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": []
}
)json";
        }
        std::filesystem::permissions(
            config_path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read);

        MAA_PROJECT_INTERFACE_NS::Configurator configurator;
        require(configurator.load(resource_dir, user_dir), "the restricted configuration fixture should load");
        configurator.configuration().resource = "other-resource";
        require(configurator.save(user_dir), "the restricted configuration fixture should save");

        const auto saved_permissions = std::filesystem::status(config_path).permissions();
        require(
            saved_permissions
                == (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read),
            "saving a configuration should preserve its existing permissions");
        require(!std::filesystem::exists(config_path.string() + ".tmp"), "a permission-preserving save should clean its temporary file");

#if defined(__APPLE__) || defined(__linux__)
        const bool acl_installed = install_configuration_acl(config_path);
        const auto original_acl = acl_installed ? configuration_acl_data(config_path) : std::nullopt;

        if (original_acl.has_value()) {
            MAA_PROJECT_INTERFACE_NS::Configurator acl_configurator;
            require(acl_configurator.load(resource_dir, user_dir), "the ACL configuration fixture should reload");
            acl_configurator.configuration().resource = "default-resource";
            require(acl_configurator.save(user_dir), "the ACL configuration fixture should save");

            const auto saved_acl = configuration_acl_data(config_path);
            require(saved_acl.has_value() && *saved_acl == *original_acl, "saving a configuration should preserve its existing ACL");
            require(!std::filesystem::exists(config_path.string() + ".tmp"), "an ACL-preserving save should clean its temporary file");
        }
#if defined(__linux__)
        if (remove_configuration_acl(config_path) && install_default_configuration_acl(config_path.parent_path())
            && !configuration_acl_data(config_path).has_value()) {
            MAA_PROJECT_INTERFACE_NS::Configurator inherited_acl_configurator;
            require(inherited_acl_configurator.load(resource_dir, user_dir), "the inherited ACL configuration fixture should reload");
            inherited_acl_configurator.configuration().resource = "default-resource";
            require(inherited_acl_configurator.save(user_dir), "the inherited ACL configuration fixture should save");
            require(
                !configuration_acl_data(config_path).has_value(),
                "saving a configuration without an ACL should remove an inherited ACL");
        }
#endif
#endif

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [
        { "name": "default-resource", "path": [ "resource" ] },
        { "name": "other-resource", "path": [ "resource" ] }
    ]
}
)json";
        }

        const auto linked_config_path = user_dir / "config/maa_pi_config.json";
        const auto target_config_path = user_dir / "config/linked-config.json";
        {
            std::ofstream target_stream(target_config_path);
            target_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": []
}
)json";
        }
        std::filesystem::create_symlink("linked-config.json", linked_config_path);

        MAA_PROJECT_INTERFACE_NS::Configurator configurator;
        require(configurator.load(resource_dir, user_dir), "the symlinked configuration fixture should load");
        configurator.configuration().resource = "other-resource";
        require(configurator.save(user_dir), "the symlinked configuration fixture should save");

        require(
            std::filesystem::is_symlink(std::filesystem::symlink_status(linked_config_path)),
            "saving should preserve a configuration symlink");
        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(linked_config_path);
        require(saved_config && saved_config->resource == "other-resource", "a symlinked configuration target should be updated");
        require(
            !std::filesystem::exists(target_config_path.string() + ".tmp"),
            "a symlinked configuration save should clean its temporary file");

        const auto nested_directory = user_dir / "config/profiles";
        const auto nested_config_path = nested_directory / "nested-config.json";
        std::filesystem::create_directories(nested_directory);
        {
            std::ofstream nested_stream(nested_config_path);
            nested_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": []
}
)json";
        }
        std::filesystem::remove(linked_config_path);
        std::filesystem::create_symlink("profiles/nested-config.json", linked_config_path);

        MAA_PROJECT_INTERFACE_NS::Configurator nested_configurator;
        require(nested_configurator.load(resource_dir, user_dir), "the nested symlink configuration fixture should load");
        nested_configurator.configuration().resource = "other-resource";
        require(nested_configurator.save(user_dir), "the nested symlink configuration fixture should save");
        require(
            std::filesystem::is_symlink(std::filesystem::symlink_status(linked_config_path)),
            "saving should preserve a nested configuration symlink");
        const auto saved_nested_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(nested_config_path);
        require(
            saved_nested_config && saved_nested_config->resource == "other-resource",
            "a nested configuration target should be updated in place");
        require(
            !std::filesystem::exists(nested_config_path.string() + ".tmp"),
            "a nested configuration save should clean its temporary file");

        const auto external_config_path = user_dir / "linked-config.json";
        {
            std::ofstream external_stream(external_config_path);
            external_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": []
}
)json";
        }
        std::filesystem::remove(linked_config_path);
        std::filesystem::create_symlink(std::filesystem::path("..") / "linked-config.json", linked_config_path);

        MAA_PROJECT_INTERFACE_NS::Configurator rejected_configurator;
        require(rejected_configurator.load(resource_dir, user_dir), "the external symlink configuration fixture should load");
        rejected_configurator.configuration().resource = "other-resource";
        require(!rejected_configurator.save(user_dir), "saving should reject a configuration symlink outside the configuration directory");
        const auto external_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(external_config_path);
        require(
            external_config && external_config->resource == "default-resource",
            "a rejected configuration symlink should not replace its external target");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto shared_user_dir = unique_temp_directory();
        const auto first_user_dir = unique_temp_directory();
        const auto second_user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(shared_user_dir / "config");
        std::filesystem::create_directories(first_user_dir);
        std::filesystem::create_directories(second_user_dir);
        std::filesystem::create_directory_symlink(shared_user_dir / "config", first_user_dir / "config");
        std::filesystem::create_directory_symlink(shared_user_dir / "config", second_user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [
        { "name": "default-resource", "path": [ "resource" ] },
        { "name": "other-resource", "path": [ "resource" ] }
    ],
    "task": [ { "name": "local-task", "entry": "LocalTask" } ],
    "welcome": "Welcome update"
}
)json";
        }

        const auto shared_config_path = shared_user_dir / "config/maa_pi_config.json";
        {
            std::ofstream config_stream(shared_config_path);
            config_stream << R"json({
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [],
    "last_welcome": [ "old-welcome" ],
    "last_resolved_welcome": [ "Old welcome" ]
}
)json";
        }

        MAA_PROJECT_INTERFACE_NS::Configurator first;
        MAA_PROJECT_INTERFACE_NS::Configurator second;
        require(first.load(resource_dir, first_user_dir), "the first aliased configuration fixture should load");
        require(second.load(resource_dir, second_user_dir), "the second aliased configuration fixture should load");

        first.configuration().resource = "other-resource";
        require(first.save(first_user_dir), "the first aliased local configuration edit should save");

        second.configuration().task.emplace_back(MAA_PROJECT_INTERFACE_NS::Configuration::Task { .name = "local-task" });
        require(second.save(second_user_dir), "the second aliased local configuration edit should save");
        const auto changed = second.update_welcome_snapshots(second_user_dir, { "Welcome update" }, { "Welcome update" });
        require(changed.has_value() && *changed, "the changed aliased welcome snapshot should save");

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(shared_config_path);
        require(
            saved_config && saved_config->resource == "other-resource" && saved_config->task.size() == 1
                && saved_config->task.front().name == "local-task",
            "aliased configuration edits should preserve each other");
        require(
            saved_config && saved_config->last_welcome == std::vector<std::string> { "Welcome update" }
                && saved_config->last_resolved_welcome == std::vector<std::string> { "Welcome update" },
            "aliased welcome snapshots should preserve newer configuration settings");
        require(
            std::filesystem::exists(shared_user_dir / "config/.maa_pi_config.lock")
                && std::filesystem::is_symlink(std::filesystem::symlink_status(first_user_dir / "config"))
                && std::filesystem::is_symlink(std::filesystem::symlink_status(second_user_dir / "config")),
            "aliased configuration saves should share one canonical lock");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(shared_user_dir);
        std::filesystem::remove_all(first_user_dir);
        std::filesystem::remove_all(second_user_dir);
    }
#endif

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json({
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [ { "name": "default-resource", "path": [ "resource" ] } ]
}
)json";
        }

        {
            std::ofstream user_path_stream(user_dir);
            user_path_stream << "not a directory";
        }

        MAA_PROJECT_INTERFACE_NS::Configurator configurator;
        require(configurator.load(resource_dir, user_dir), "a first-time configuration should load despite an invalid user directory");
        configurator.configuration().resource = "default-resource";

        bool saved = true;
        bool threw = false;
        try {
            saved = configurator.save(user_dir);
        }
        catch (const std::exception&) {
            threw = true;
        }
        require(!saved && !threw, "an inaccessible user directory should fail configuration saving without throwing");

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove(user_dir);
    }

    {
        using namespace MAA_PROJECT_INTERFACE_NS;
        const auto resource_dir = unique_temp_directory();
        const auto ios_user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        {
            std::ofstream stream(resource_dir / "interface.json");
            stream << R"json({
                "interface_version": 2,
                "controller": [{"name": "ios", "type": "IOS", "ios": {
                    "udid": "test-iphone", "connection": "WiFi", "screencap": "Stream",
                    "config": {"server_port": 17424, "wifi_address": "10.0.0.1"}
                }}],
                "resource": [{"name": "default", "path": ["resource"]}],
                "task": [{"name": "capture", "entry": "Capture"}]
            })json";
        }
        Configurator configurator;
        require(configurator.load(resource_dir, ios_user_dir), "iOS project configuration should load");
        auto& configuration = configurator.configuration();
        configuration.controller.name = "ios";
        configuration.resource = "default";
        configuration.task.push_back({ "capture", { } });
        require(configurator.check_configuration(), "iOS controller should be selected by name");
        configuration.ios.udid = "stale-phone";
        const auto runtime = configurator.generate_runtime();
        const auto* ios = runtime ? std::get_if<RuntimeParam::IOSParam>(&runtime->controller_param) : nullptr;
        require(
            ios && ios->udid == "test-iphone" && ios->connection == MaaIOSConnectionMethod_WiFi,
            "iOS runtime should use project device defaults");
        require(ios && ios->screencap == MaaIOSScreencapMethod_Stream, "use the project capture method");
        require(ios && ios->config.find("17424") != std::string::npos, "iOS server configuration should reach the runtime");
        std::filesystem::create_directories(ios_user_dir / "config");
        auto legacy = json::value(configuration);
        legacy["ios"]["connection"] = "USB";
        legacy["ios"]["screencap"] = "ScreenshotService";
        legacy["ios"]["config"] = json::object { { "server_port", 12345 } };
        std::ofstream(ios_user_dir / "config/maa_pi_config.json") << legacy.to_string();
        {
            StreamRedirector redirector("1\n1\n8\n");
            Interactor cli(ios_user_dir);
            require(cli.load(resource_dir) && cli.interact(), "use the project iOS target without further prompts");
            const auto output = redirector.output().str();
            require(
                output.find("UDID: test-iphone") != std::string::npos && output.find("Connection: WiFi") != std::string::npos
                    && output.find("Screencap: Stream") != std::string::npos && output.find("Choose connection method") == std::string::npos
                    && output.find("Choose device action") == std::string::npos,
                "preview the declared iOS settings");
            const auto last_preview = output.rfind("### Current configuration ###");
            require(
                last_preview != std::string::npos && output.find("UDID: test-iphone", last_preview) != std::string::npos,
                "repeated saves must preserve the iOS controller type in the preview");
        }
        Configurator restored;
        require(restored.load(resource_dir, ios_user_dir), "reload iOS configuration");
        const auto restored_runtime = restored.generate_runtime();
        const auto* active = restored_runtime ? std::get_if<RuntimeParam::IOSParam>(&restored_runtime->controller_param) : nullptr;
        require(
            active && active->connection == MaaIOSConnectionMethod_WiFi && active->screencap == MaaIOSScreencapMethod_Stream
                && active->config.find("17424") != std::string::npos,
            "old iOS settings cannot change the controller");

        std::filesystem::create_directories(resource_dir);
        {
            std::ofstream stream(resource_dir / "interface.json");
            stream << R"json({
                "interface_version": 2,
                "controller": [
                    {"name": "ios", "type": "IOS"},
                    {"name": "second", "type": "IOS", "ios": {
                        "udid": "phone-b", "connection": "USB", "screencap": "ScreenshotService",
                        "config": {"server_port": 17425}
                    }}
                ],
                "resource": [{"name": "default", "path": ["resource"]}],
                "task": [{"name": "capture", "entry": "Capture"}]
            })json";
        }
        {
            StreamRedirector redirector("1\n2\n8\n");
            Interactor interactor(ios_user_dir);
            require(interactor.load(resource_dir) && interactor.interact(), "switching iOS controllers should complete");
        }
        Configurator switched;
        require(switched.load(resource_dir, ios_user_dir), "reload the second controller");
        const auto second = switched.generate_runtime();
        const auto* phone = second ? std::get_if<RuntimeParam::IOSParam>(&second->controller_param) : nullptr;
        require(
            phone && phone->udid == "phone-b" && phone->connection == MaaIOSConnectionMethod_USB
                && phone->screencap == MaaIOSScreencapMethod_ScreenshotService && phone->config.find("17425") != std::string::npos,
            "new controller must use its own device and settings");
        switched.configuration().controller.name = "ios";
        switched.configuration().ios.udid = "selected-phone";
        const auto automatic = switched.generate_runtime();
        const auto* selected = automatic ? std::get_if<RuntimeParam::IOSParam>(&automatic->controller_param) : nullptr;
        require(
            selected && selected->udid == "selected-phone" && selected->connection == MaaIOSConnectionMethod_Auto
                && selected->screencap == MaaIOSScreencapMethod_Default,
            "allow selecting a device when PI omits the UDID");
        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(ios_user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");

        {
            std::ofstream interface_stream(resource_dir / "interface.json");
            interface_stream << R"json(
{
    "interface_version": 2,
    "controller": [ { "name": "adb-controller", "type": "Adb" } ],
    "resource": [ { "name": "default-resource", "path": [ "resource" ] } ],
    "task": [
        {
            "name": "editable-task",
            "entry": "EditableTask",
            "option": [ "mode", "flag", "enabled", "standalone" ]
        }
    ],
    "option": {
        "mode": {
            "type": "select",
            "default_case": "off",
            "cases": [ { "name": "on", "option": [ "nested-parent" ] }, { "name": "off" } ]
        },
        "nested-parent": {
            "type": "select",
            "default_case": "off",
            "cases": [ { "name": "on", "option": [ "nested-a", "nested-b" ] }, { "name": "off" } ]
        },
        "nested-a": {
            "type": "input",
            "inputs": [ { "name": "value", "default": "a-default" } ]
        },
        "nested-b": {
            "type": "input",
            "inputs": [ { "name": "value", "default": "b-default" } ]
        },
        "flag": {
            "type": "checkbox",
            "default_case": [ "alpha" ],
            "min_count": 1,
            "max_count": 2,
            "cases": [ { "name": "alpha" }, { "name": "beta" } ]
        },
        "enabled": {
            "type": "switch",
            "default_case": "No",
            "cases": [ { "name": "Yes" }, { "name": "No" } ]
        },
        "standalone": {
            "type": "input",
            "inputs": [ { "name": "value", "default": "standalone-default" } ]
        }
    }
}
)json";
        }

        {
            std::ofstream config_stream(user_dir / "config" / "maa_pi_config.json");
            config_stream << R"json(
{
    "controller": { "name": "adb-controller" },
    "resource": "default-resource",
    "task": [
        {
            "name": "editable-task",
            "option": [
                { "name": "mode", "value": "on" },
                { "name": "nested-parent", "value": "on" },
                { "name": "nested-a", "inputs": { "value": "old-a" } },
                { "name": "nested-b", "inputs": { "value": "old-b" } },
                { "name": "flag", "values": [ "beta" ] },
                { "name": "enabled", "value": "Yes" },
                { "name": "standalone", "inputs": { "value": "old-standalone" } }
            ]
        }
    ]
}
)json";
        }

        {
            StreamRedirector redirector("4\n1\n1\n\n\n\n\n3\n\n5\n\n6\n\n7\n\n0\n0\n8\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the editable task fixture should load");
            const bool completed = interactor.interact();
            if (!completed) {
                std::cerr << redirector.output().str();
            }
            require(completed, "editing task options should complete");
        }

        const auto saved_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config" / "maa_pi_config.json");
        require(saved_config.has_value(), "the edited task configuration should be saved");
        if (saved_config && saved_config->task.size() == 1) {
            const auto& options = saved_config->task.front().option;
            std::vector<std::string> names;
            names.reserve(options.size());
            for (const auto& option : options) {
                names.emplace_back(option.name);
            }
            require(
                names == std::vector<std::string> { "mode", "nested-parent", "nested-a", "nested-b", "flag", "enabled", "standalone" },
                "editing nested options should preserve sibling options and their order");

            if (options.size() == 7) {
                require(options.at(0).value == "on", "editing a select with Enter should retain its configured value");
                require(options.at(1).value == "on", "editing a nested select with Enter should retain its configured value");
                require(
                    options.at(2).inputs.at("value") == "old-a" && options.at(3).inputs.at("value") == "old-b",
                    "editing a nested Input with Enter should retain its configured value");
                require(
                    options.at(4).values == std::vector<std::string> { "beta" },
                    "editing a checkbox with Enter should retain its configured selection");
                require(options.at(5).value == "Yes", "editing a switch with Enter should retain its configured value");
                require(
                    options.at(6).inputs.at("value") == "old-standalone",
                    "editing a standalone Input should retain its configured value");
            }
        }

        {
            StreamRedirector redirector("4\n1\n2\n2\n0\n0\n8\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir), "the edited task fixture should reload");
            const bool completed = interactor.interact();
            if (!completed) {
                std::cerr << redirector.output().str();
            }
            require(completed, "switching an edited option branch should complete");
        }

        const auto branch_changed_config = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config" / "maa_pi_config.json");
        require(branch_changed_config.has_value(), "the branch-changed task configuration should be saved");
        if (branch_changed_config && branch_changed_config->task.size() == 1) {
            const auto& options = branch_changed_config->task.front().option;
            std::vector<std::string> names;
            names.reserve(options.size());
            for (const auto& option : options) {
                names.emplace_back(option.name);
            }
            require(
                names == std::vector<std::string> { "mode", "nested-parent", "flag", "enabled", "standalone" },
                "switching a parent option should replace its subtree without removing later siblings");

            if (options.size() == 5) {
                require(options.at(0).value == "on", "switching a nested parent should not change its active parent");
                require(options.at(1).value == "off", "switching a nested parent should store the new branch");
                require(
                    options.at(2).values == std::vector<std::string> { "beta" } && options.at(3).value == "Yes"
                        && options.at(4).inputs.at("value") == "old-standalone",
                    "switching a parent option should retain later configured options");
            }
        }

        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    {
        const auto resource_dir = unique_temp_directory();
        const auto user_dir = unique_temp_directory();
        std::filesystem::create_directories(resource_dir);
        std::filesystem::create_directories(user_dir / "config");
        {
            std::ofstream out(resource_dir / "interface.json");
            out << R"json({
                "interface_version": 2,
                "controller": [{"name":"controller","type":"Adb"}],
                "resource": [{"name":"resource","path":["resource"]}],
                "task": [{"name":"task","entry":"Main","option":["parent","new-option"]}],
                "option": {
                    "parent":{"type":"select","default_case":"on","cases":[{"name":"on","option":["shortcut"]}]},
                    "shortcut":{"type":"hotkey","hotkeys":[{"name":"combo","default":"Ctrl+E"}]},
                    "new-option":{"type":"input","inputs":[{"name":"value","default":"default"}]}
                }
            })json";
        }
        {
            std::ofstream out(user_dir / "config/maa_pi_config.json");
            out << R"json({"controller":{"name":"controller"},"resource":"resource","task":[{"name":"task","option":[
                {"name":"parent","value":"on"},{"name":"shortcut","hotkeys":{"combo":"Ctrl+F"}}
            ]}]})json";
        }
        {
            // Configure the newly declared option, keep the parent and hotkey, then edit the new value and encounter EOF.
            StreamRedirector redirector("4\n1\nconfigured\n1\n\n\n2\n\n3\nupdated\n");
            Interactor interactor(user_dir);
            require(interactor.load(resource_dir) && interactor.interact(), "editing and input interruption should complete");
            require(redirector.output().str().find("combo=Ctrl+F") != std::string::npos, "the edit list should display saved hotkeys");
        }
        const auto saved = MAA_PROJECT_INTERFACE_NS::Parser::parse_config(user_dir / "config/maa_pi_config.json");
        require(
            saved && saved->task.size() == 1 && saved->task.front().option.size() == 3,
            "missing options should be configured and saved");
        if (saved && saved->task.size() == 1 && saved->task.front().option.size() == 3) {
            const auto& options = saved->task.front().option;
            require(options[1].hotkeys.at("combo") == "Ctrl+F", "editing a parent or hotkey should preserve the saved hotkey");
            require(options[2].inputs.at("value") == "updated", "a completed edit should survive a subsequent EOF");
        }
        std::filesystem::remove_all(resource_dir);
        std::filesystem::remove_all(user_dir);
    }

    if (failures != 0) {
        std::cerr << failures << " interactor test assertion(s) failed\n";
        return 1;
    }

    std::cout << "MaaPiCli interactor tests passed\n";
    return 0;
}
