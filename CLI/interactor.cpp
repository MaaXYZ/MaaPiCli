#include "interactor.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <unordered_set>

#include <boost/regex.hpp>

#if defined(_WIN32)
#include "MaaUtils/SafeWindows.hpp"
#include <shellapi.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

#include "Browser.h"
#include "HotkeyMap.h"
#include "MaaFramework/Utility/MaaBuffer.h"
#include "MaaToolkit/AdbDevice/MaaToolkitAdbDevice.h"
#include "MaaToolkit/BrowserPage/MaaToolkitBrowserPage.h"
#include "MaaToolkit/DesktopWindow/MaaToolkitDesktopWindow.h"
#include "MaaToolkit/HarmonyOSDevice/MaaToolkitHarmonyOSDevice.h"
#include "MaaToolkit/IOSDevice/MaaToolkitIOSDevice.h"
#include "MaaUtils/Encoding.h"
#include "MaaUtils/Logger.h"
#include "MaaUtils/Platform.h"
#include "MacOSInput.h"
#include "ProjectInterface/Parser.h"
#include "ProjectInterface/Runner.h"
#include "TerminalText.h"
#include "TextFile.h"
#include "input.h"

#if defined(__APPLE__)
static constexpr bool kPlayCoverSupported = true;
#else
static constexpr bool kPlayCoverSupported = false;
#endif

#if defined(_WIN32)
static constexpr bool kGamepadSupported = true;
#else
static constexpr bool kGamepadSupported = false;
#endif

#if defined(__linux__)
static constexpr bool kLinuxSupported = true;
#else
static constexpr bool kLinuxSupported = false;
#endif

bool needs_wayland_socket(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::LinuxConfig& config)
{
    return config.screencap == "Weston" || config.screencap.empty() || config.screencap == "Wlr" || config.screencap == "ExtImage"
           || config.input.empty() || config.input == "Wlr";
}

std::string normalize_linux_input_method(const std::string& method)
{
    static const std::unordered_set<std::string> known_methods = { "Wlr", "UInput", "Libei" };
    return method.empty() || !known_methods.contains(method) ? "Wlr" : method;
}

std::optional<std::string> read_hidden_line()
{
#ifdef _WIN32
    const HANDLE console =
        CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (console == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    DWORD original_mode = 0;
    if (!GetConsoleMode(console, &original_mode)) {
        CloseHandle(console);
        return std::nullopt;
    }

    std::wstring buffer(4096, L'\0');
    DWORD read = 0;
    CONSOLE_READCONSOLE_CONTROL control { .nLength = sizeof(control), .nInitialChars = 0, .dwCtrlWakeupMask = 0, .dwControlKeyState = 0 };
    const BOOL success = SetConsoleMode(console, original_mode & ~ENABLE_ECHO_INPUT)
                         && ReadConsoleW(console, buffer.data(), static_cast<DWORD>(buffer.size()), &read, &control);
    SetConsoleMode(console, original_mode);
    CloseHandle(console);
    if (!success) {
        return std::nullopt;
    }

    buffer.resize(read);
    while (!buffer.empty() && (buffer.back() == L'\r' || buffer.back() == L'\n')) {
        buffer.pop_back();
    }
    return MAA_NS::from_u16(buffer);
#else
    termios original { };
    if (tcgetattr(STDIN_FILENO, &original) != 0) {
        return std::nullopt;
    }

    termios hidden = original;
    hidden.c_lflag &= ~ECHO;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &hidden) != 0) {
        return std::nullopt;
    }

    std::string line;
    std::getline(std::cin, line);
    tcsetattr(STDIN_FILENO, TCSANOW, &original);
    if (!std::cin) {
        return std::nullopt;
    }
    return line;
#endif
}

void clear_screen()
{
#ifdef _WIN32
    std::ignore = system("cls");
#else
    std::ignore = system("clear");
#endif
}

namespace
{
#if defined(_WIN32)
// Windows path limit: MAX_PATH (260) is insufficient for long paths; use a larger buffer.
// Modern Windows supports paths up to 32,767 characters with proper configuration.
constexpr DWORD kMaxPathBuffer = 32768;

// ShellExecuteW return value threshold: values > 32 indicate success, <= 32 indicate error codes.
// See: https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shellexecutew
constexpr intptr_t kShellExecuteSuccessThreshold = 32;

bool is_running_as_admin()
{
    BOOL is_member = FALSE;

    // CheckTokenMembership(nullptr, ...) checks the current effective token (UAC-aware).
    BYTE sid_buffer[SECURITY_MAX_SID_SIZE] = { };
    DWORD sid_size = sizeof(sid_buffer);
    PSID admin_sid = sid_buffer;

    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid, &sid_size)) {
        return false;
    }
    if (!CheckTokenMembership(nullptr, admin_sid, &is_member)) {
        return false;
    }
    return is_member == TRUE;
}

std::optional<std::wstring> get_current_exe_path()
{
    std::wstring buf;
    buf.resize(kMaxPathBuffer);
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0 || len >= buf.size()) {
        return std::nullopt;
    }
    buf.resize(len);
    return buf;
}

bool restart_self_as_admin()
{
    auto exe = get_current_exe_path();
    if (!exe) {
        return false;
    }

    // Preserve original command-line arguments (excluding argv[0], the executable path)
    std::wstring combined_params;
    int argc = 0;
    LPWSTR cmd_line = GetCommandLineW();
    LPWSTR* argv = nullptr;

    if (cmd_line != nullptr) {
        argv = CommandLineToArgvW(cmd_line, &argc);
    }

    if (argv != nullptr && argc > 1) {
        for (int i = 1; i < argc; ++i) {
            if (!combined_params.empty()) {
                combined_params.push_back(L' ');
            }
            combined_params.append(argv[i]);
        }
        LocalFree(argv);
    }

    const wchar_t* lpParameters = combined_params.empty() ? nullptr : combined_params.c_str();

    const auto ret = reinterpret_cast<intptr_t>(ShellExecuteW(nullptr, L"runas", exe->c_str(), lpParameters, nullptr, SW_SHOWNORMAL));
    return ret > kShellExecuteSuccessThreshold;
}
#endif

const MAA_PROJECT_INTERFACE_NS::Configuration::Option*
    find_config_option(const std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& options, const std::string& name)
{
    auto iter = std::ranges::find(options, name, std::mem_fn(&MAA_PROJECT_INTERFACE_NS::Configuration::Option::name));
    return iter == options.end() ? nullptr : &(*iter);
}
} // namespace

Interactor::Interactor(std::filesystem::path user_path, MAA_PROJECT_INTERFACE_NS::RunCancellation* cancellation)
    : user_path_(std::filesystem::absolute(user_path))
    , cancellation_(cancellation)
{
    LogDebug << VAR(user_path_);
}

bool Interactor::load(const std::filesystem::path& resource_path)
{
    LogFunc << VAR(resource_path);

    if (!config_.load(resource_path, user_path_)) {
        mpause();
        return false;
    }

    if (!config_.check_configuration()) {
        std::cout << "### The interface has changed and incompatible configurations have been "
                     "deleted. ###\n\n";
        mpause();
    }

    return true;
}

bool Interactor::interact()
{
    if (config_.is_first_time_use()) {
        if (!interact_for_first_time_use()) {
            return input_aborted_;
        }
        if (!save_config()) {
            return false;
        }
    }

    while (true) {
        if (update_action_ && update_action_(true)) {
            return true;
        }
        print_config();
        const auto status = interact_once();
        if (status == ActionStatus::Failed) {
            return false;
        }
        if (status == ActionStatus::Aborted || status == ActionStatus::Exit) {
            return true;
        }
        if (status == ActionStatus::Incomplete) {
            continue;
        }
        if (!save_config()) {
            return false;
        }
    }
}

const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller* Interactor::find_current_controller() const
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& name = config_.configuration().controller.name;
    auto it = std::ranges::find(config_.interface_data().controller, name, std::mem_fn(&InterfaceData::Controller::name));

    return (it != config_.interface_data().controller.end()) ? &(*it) : nullptr;
}

Interactor::ElevationResult Interactor::check_and_elevate_if_needed()
{
#if defined(_WIN32)
    const auto* controller = find_current_controller();
    if (!controller || !controller->permission_required || is_running_as_admin()) {
        return ElevationResult::NotNeeded;
    }

    std::cout << "\nThis controller requires administrator privileges.\n"
                 "MaaPiCli will try to restart itself as Administrator to run tasks (UAC prompt will appear).\n\n";

    if (!save_config()) {
        return ElevationResult::Failed;
    }

    if (!restart_self_as_admin()) {
        std::cout << "\nFailed to restart as Administrator (UAC may have been cancelled, or the request was denied).\n"
                     "Please manually start MaaPiCli as Administrator and run again.\n\n";
        return ElevationResult::Failed;
    }

    // Elevated instance has been started; caller should exit current process.
    return ElevationResult::ElevatedStarted;
#else
    return ElevationResult::NotNeeded;
#endif
}

bool Interactor::run()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto* controller = find_current_controller();
    if (!controller) {
        std::cout << "Selected controller is unavailable on this host. Please select another controller.\n";
        LogError << "Selected controller unavailable" << VAR(config_.configuration().controller.name);
        return false;
    }
    config_.configuration().controller.type = controller->type;

    auto elevation_result = check_and_elevate_if_needed();
    if (elevation_result == ElevationResult::Failed) {
        return false;
    }
    if (elevation_result == ElevationResult::ElevatedStarted) {
        // Elevated instance is now running; signal caller to exit gracefully.
        return true;
    }

    if (!check_validity()) {
        LogError << "Config is invalid";
        return false;
    }

    if (!ensure_runtime_options()) {
        return false;
    }

    if (!ensure_task_options()) {
        return false;
    }

    if (!ensure_pretask_options()) {
        return false;
    }
    const bool resolve_after_pretasks =
        controller->type == InterfaceData::Controller::Type::MacOS || controller->type == InterfaceData::Controller::Type::Browser;
    if (!resolve_after_pretasks && !save_config()) {
        return false;
    }

    auto runtime = config_.generate_runtime();
    if (!runtime) {
        LogError << "Failed to generate runtime";
        return false;
    }

    if (resolve_after_pretasks) {
        if (!Runner::run_pretasks(runtime->pretask)) {
            return false;
        }
        // Pretasks may start the app or change the target. Do not execute them again in Runner.
        runtime->pretask.clear();
        if (controller->type == InterfaceData::Controller::Type::Browser) {
            if (!select_browser(controller->browser, true)) {
                return false;
            }
            runtime->extended_controller_param = browser_params(controller->browser, config_.configuration().browser);
        }
        else {
            if (!check_macos_window()) {
                return false;
            }
            auto& param = std::get<RuntimeParam::MacOSParam>(runtime->controller_param);
            param.window_id = config_.configuration().macos.window_id;
        }
        if (!save_config()) {
            return false;
        }
    }

    const bool ret = Runner::run(runtime.value(), cancellation_);

    if (cancellation_ && cancellation_->exit_code()) {
        std::cout << "### Tasks cancelled ###\n\n";
        return false;
    }
    if (!ret) {
        std::cout << "### Failed to run tasks ###\n\n";
    }
    else {
        std::cout << "### All tasks have been completed ###\n\n";
    }

    return ret;
}

void Interactor::print_config()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    clear_screen();

    welcome();
    std::cout << "### Current configuration ###\n\n";

    std::cout << "Controller:\n\n";
    std::cout << "\t" << MAA_NS::utf8_to_crt(config_.configuration().controller.name) << "\n";

    switch (config_.configuration().controller.type) {
    case InterfaceData::Controller::Type::Custom:
        if (const auto* controller = find_current_controller(); controller && controller->custom) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\tLibrary: {}\n", MaaPiCliTerminal::sanitize(controller->custom->library)));
        }
        break;
    case InterfaceData::Controller::Type::HarmonyOS:
        if (const auto& device = config_.configuration().harmonyos; device.valid()) {
            std::cout << MAA_NS::utf8_to_crt(
                std::format(
                    "\t\tHDC: {} ({})\n",
                    MaaPiCliTerminal::sanitize(device.hdc_path),
                    MaaPiCliTerminal::sanitize(device.hdc_serial)));
        }
        break;
    case InterfaceData::Controller::Type::Win32ChildSession:
        std::cout << "\t\tWindows child desktop\n";
        break;
    case InterfaceData::Controller::Type::Browser: {
        const auto& browser = config_.configuration().browser;
        std::cout << MAA_NS::utf8_to_crt(
            std::format(
                "\t\tBrowser: {} {}\n",
                MaaPiCliTerminal::sanitize(browser.get("connection", "Attach")),
                MaaPiCliTerminal::sanitize(browser.get("target_id", ""))));
        break;
    }
    case InterfaceData::Controller::Type::Adb:
        std::cout << MAA_NS::utf8_to_crt(
            std::format("\t\t{}\n\t\t{}\n", config_.configuration().adb.adb_path, config_.configuration().adb.address));
        break;
    case InterfaceData::Controller::Type::IOS: {
        if (const auto* controller = find_current_controller()) {
            const auto& ios = controller->ios;
            const auto& udid = ios.udid.empty() ? config_.configuration().ios.udid : ios.udid;
            std::cout << MAA_NS::utf8_to_crt(
                std::format(
                    "\t\tUDID: {}\n\t\tConnection: {}\n\t\tScreencap: {}\n",
                    udid.empty() ? "(not configured)" : MaaPiCliTerminal::sanitize(udid),
                    ios.connection.empty() ? "Auto" : MaaPiCliTerminal::sanitize(ios.connection),
                    ios.screencap.empty() ? "Stream|ScreenshotService" : MaaPiCliTerminal::sanitize(ios.screencap)));
        }
    } break;
    case InterfaceData::Controller::Type::Win32:
        if (const auto* controller = find_current_controller(); controller && controller->win32.deferred_binding) {
            std::cout << "\t\tWindow binding deferred to the pipeline\n";
        }
        else if (config_.configuration().win32.hwnd) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\t{}\n", format_win32_config(config_.configuration().win32)));
        }
        break;
    case InterfaceData::Controller::Type::MacOS: {
        const auto& macos = config_.configuration().macos;
        const auto* controller = find_current_controller();
        const auto input = MaaPiCliMacOSInput::resolve(controller ? controller->macos.input : "");
        std::cout << MAA_NS::utf8_to_crt(
            std::format(
                "\t\tWindow ID: {}\n\t\tTitle: {}\n\t\tScreencap: {}\n\t\tInput: {}\n",
                macos.window_id,
                macos.title,
                controller && !controller->macos.screencap.empty() ? MaaPiCliTerminal::sanitize(controller->macos.screencap)
                                                                   : "ScreenCaptureKit",
                input.name));
    } break;
    case InterfaceData::Controller::Type::PlayCover: {
        const auto& pc = config_.configuration().playcover;
        if (const auto* controller = find_current_controller(); controller && !pc.address.empty()) {
            const auto uuid = controller->playcover.resolved_uuid();
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\t{}\n\t\t{}\n", pc.address, MaaPiCliTerminal::sanitize(uuid)));
        }
        if (!kPlayCoverSupported) {
            std::cout << "\t\t(PlayCover is only available on macOS)\n";
        }
    } break;
    case InterfaceData::Controller::Type::Gamepad: {
        if (const auto* controller = find_current_controller()) {
            const auto& type = controller->gamepad.gamepad_type;
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\tGamepad: {}\n", type.empty() ? "Xbox360" : MaaPiCliTerminal::sanitize(type)));
        }
        if (config_.configuration().gamepad.hwnd) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\t{}\n", format_gamepad_config(config_.configuration().gamepad)));
        }
        if (!kGamepadSupported) {
            std::cout << "\t\t(Gamepad is only available on Windows)\n";
        }
    } break;
    case InterfaceData::Controller::Type::Linux: {
        const auto& lnx = config_.configuration().lnx;
        const auto* controller = find_current_controller();
        const auto& socket = controller && controller->lnx.screencap == "Weston"      ? lnx.weston_socket_path
                             : controller && !controller->lnx.wlr_socket_path.empty() ? controller->lnx.wlr_socket_path
                                                                                      : lnx.wlr_socket_path;
        if (controller && needs_wayland_socket(controller->lnx) && !socket.empty()) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\t{}\n", MaaPiCliTerminal::sanitize(socket)));
        }
        if (lnx.uinput_screen_width != 0 || lnx.uinput_screen_height != 0) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\tUInput: {}x{}\n", lnx.uinput_screen_width, lnx.uinput_screen_height));
        }
        if (!lnx.eis_socket_path.empty()) {
            std::cout << MAA_NS::utf8_to_crt(std::format("\t\tEIS: {}\n", lnx.eis_socket_path));
        }
        if (!kLinuxSupported) {
            std::cout << "\t\t(Linux is only available on Linux)\n";
        }
    } break;
    default:
        LogError << "Unknown controller type" << VAR(config_.configuration().controller.type);
        break;
    }

    std::cout << "\n";

    std::cout << "Resource:\n\n";
    std::cout << "\t" << MAA_NS::utf8_to_crt(config_.configuration().resource) << "\n\n";

    auto print_level_options = [&](const std::string& label, const std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& opts) {
        if (opts.empty()) {
            return;
        }
        std::cout << label << ":\n\n";
        for (const auto& opt : opts) {
            if (!opt.value.empty()) {
                std::cout << "\t" << MAA_NS::utf8_to_crt(opt.name) << ": " << MAA_NS::utf8_to_crt(opt.value) << "\n";
            }
            else if (!opt.values.empty()) {
                std::cout << "\t" << MAA_NS::utf8_to_crt(opt.name) << ": [";
                for (size_t j = 0; j < opt.values.size(); ++j) {
                    if (j > 0) {
                        std::cout << ", ";
                    }
                    std::cout << MAA_NS::utf8_to_crt(opt.values[j]);
                }
                std::cout << "]\n";
            }
            else if (!opt.inputs.empty()) {
                std::cout << "\t" << MAA_NS::utf8_to_crt(opt.name) << ":\n";
                for (const auto& [key, val] : opt.inputs) {
                    std::cout << "\t\t" << MAA_NS::utf8_to_crt(key) << ": " << MAA_NS::utf8_to_crt(display_input_value(opt.name, key, val))
                              << "\n";
                }
            }
            else if (!opt.hotkeys.empty()) {
                std::cout << "\t" << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(opt.name)) << ":\n";
                for (const auto& [key, val] : opt.hotkeys) {
                    std::cout << "\t\t" << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(key)) << ": "
                              << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(val)) << "\n";
                }
            }
        }
        std::cout << "\n";
    };

    print_level_options("Global Options", config_.configuration().global_option);
    print_level_options("Resource Options", config_.configuration().resource_option);
    print_level_options("Controller Options", config_.configuration().controller_option);

    std::cout << "Tasks:\n\n";
    print_config_tasks(false);
}

bool Interactor::interact_for_first_time_use()
{
    welcome();
    if (!select_controller()) {
        return false;
    }
    if (!select_resource()) {
        return false;
    }

    // v2.3.0: process global/resource/controller-level options
    if (!process_level_options(config_.interface_data().global_option, config_.configuration().global_option, "Global")) {
        return false;
    }

    if (auto res_it = std::ranges::find(
            config_.interface_data().resource,
            config_.configuration().resource,
            std::mem_fn(&MAA_PROJECT_INTERFACE_NS::InterfaceData::Resource::name));
        res_it != config_.interface_data().resource.end()) {
        if (!process_level_options(res_it->option, config_.configuration().resource_option, "Resource")) {
            return false;
        }
    }

    if (auto ctrl_it = std::ranges::find(
            config_.interface_data().controller,
            config_.configuration().controller.name,
            std::mem_fn(&MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::name));
        ctrl_it != config_.interface_data().controller.end()) {
        if (!process_level_options(ctrl_it->option, config_.configuration().controller_option, "Controller")) {
            return false;
        }
    }

    // Auto-add tasks with default_check=true
    if (!add_default_tasks()) {
        return false;
    }

    // If no default tasks were added, let user select manually
    if (config_.configuration().task.empty()) {
        return add_task();
    }

    return true;
}

void Interactor::welcome()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& data = config_.interface_data();

    // 显示标题或项目名称
    if (!data.title.empty()) {
        std::cout << MAA_NS::utf8_to_crt(config_.translate(data.title)) << "\n\n";
    }
    else {
        std::string display_name = get_display_name(data.name, data.label);
        if (!display_name.empty()) {
            std::cout << MAA_NS::utf8_to_crt(display_name);
            if (!data.version.empty()) {
                std::cout << " v" << MAA_NS::utf8_to_crt(data.version);
            }
            std::cout << "\n\n";
        }
    }

    show_welcome_if_changed();

    // 显示项目描述
    if (!data.description.empty()) {
        std::string desc_text = read_text_content(data.description);
        std::cout << "Description: " << MAA_NS::utf8_to_crt(desc_text) << "\n\n";
    }

    // 显示 GitHub 地址
    if (!data.github.empty()) {
        std::cout << "GitHub: " << MAA_NS::utf8_to_crt(data.github) << "\n\n";
    }

    // 显示联系方式
    if (!data.contact.empty()) {
        std::string contact_text = read_text_content(data.contact);
        std::cout << "Contact: " << MAA_NS::utf8_to_crt(contact_text) << "\n\n";
    }

    // 显示许可证信息
    if (!data.license.empty()) {
        std::string license_text = read_text_content(data.license);
        std::cout << "License: " << MAA_NS::utf8_to_crt(license_text) << "\n\n";
    }
}

bool Interactor::show_welcome_if_changed()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto declared_welcome = Parser::welcome_items(config_.interface_data().welcome);
    std::vector<std::string> resolved_welcome;
    resolved_welcome.reserve(declared_welcome.size());
    for (const auto& item : declared_welcome) {
        resolved_welcome.emplace_back(read_text_content(item));
    }

    const auto changed = config_.update_welcome_snapshots(user_path_, std::move(declared_welcome), std::move(resolved_welcome));
    if (!changed.has_value()) {
        LogError << "Failed to save welcome snapshots";
        std::cout << "\nFailed to save welcome announcements.\n\n";
        return false;
    }
    if (!*changed) {
        return false;
    }

    auto& config = config_.configuration();
    for (const auto& welcome_text : config.last_resolved_welcome) {
        std::cout << MAA_NS::utf8_to_crt(welcome_text) << "\n\n";
    }

    return true;
}

Interactor::ActionStatus Interactor::interact_once()
{
    const bool has_presets = !applicable_presets().empty();

    std::cout << "### Select action ###\n\n";
    std::cout << "\t1. Switch controller\n";
    std::cout << "\t2. Switch resource\n";
    std::cout << "\t3. Add task\n";
    std::cout << "\t4. Edit task\n";
    std::cout << "\t5. Move task\n";
    std::cout << "\t6. Delete task\n";
    std::cout << "\t7. Run tasks\n";
    if (has_presets) {
        std::cout << "\t8. Apply preset\n";
    }
    const int next = has_presets ? 9 : 8;
    if (update_action_) {
        std::cout << "\t" << next << ". Update management\n";
    }
    const int max_action = next + (update_action_ ? 1 : 0);
    std::cout << "\t" << max_action << ". Exit\n";
    std::cout << "\n";

    auto selected_action = input(max_action);
    if (!selected_action) {
        input_aborted_ = true;
        return ActionStatus::Aborted;
    }
    const int action = *selected_action;
    if (action == max_action) {
        return ActionStatus::Exit;
    }
    if (update_action_ && action == next) {
        return update_action_(false) ? ActionStatus::Exit : ActionStatus::Incomplete;
    }

    switch (action) {
    case 1:
        return action_status(select_controller());
    case 2:
        return action_status(select_resource());
    case 3:
        return action_status(add_task());
    case 4:
        edit_task();
        if (!save_config()) {
            return ActionStatus::Failed;
        }
        return input_aborted_ ? ActionStatus::Aborted : ActionStatus::Incomplete;
    case 5:
        return action_status(move_task());
    case 6:
        return action_status(delete_task());
    case 7: {
        const bool completed = run();
        if (cancellation_ && cancellation_->exit_code()) {
            return ActionStatus::Exit;
        }
        if (!mpause()) {
            return ActionStatus::Aborted;
        }
        return completed ? ActionStatus::Complete : ActionStatus::Incomplete;
    }
    case 8:
        return action_status(apply_preset());
    default:
        LogError << "Invalid action" << VAR(action);
        return ActionStatus::Incomplete;
    }

    return ActionStatus::Incomplete;
}

Interactor::ActionStatus Interactor::action_status(bool completed) const
{
    if (completed) {
        return ActionStatus::Complete;
    }
    return input_aborted_ ? ActionStatus::Aborted : ActionStatus::Incomplete;
}

bool Interactor::select_controller()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& all_controllers = config_.interface_data().controller;

    if (all_controllers.empty()) {
        LogError << "Controller is empty";
        return false;
    }

    int index = 0;
    if (all_controllers.size() != 1) {
        std::cout << "### Select controller ###\n\n";
        for (size_t i = 0; i < all_controllers.size(); ++i) {
            const auto& ctrl = all_controllers[i];
            std::string display_name = get_display_name(ctrl.name, ctrl.label);
            std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}", i + 1, display_name));
            if (ctrl.type == InterfaceData::Controller::Type::PlayCover && !kPlayCoverSupported) {
                std::cout << " (macOS only)";
            }
            if (ctrl.type == InterfaceData::Controller::Type::Gamepad && !kGamepadSupported) {
                std::cout << " (Windows only)";
            }
            std::cout << "\n";
            if (!ctrl.description.empty()) {
                std::string desc_text = read_text_content(ctrl.description);
                std::cout << "\t   " << MAA_NS::utf8_to_crt(desc_text) << "\n";
            }
        }
        std::cout << "\n";
        auto selected = input(all_controllers.size());
        if (!selected) {
            input_aborted_ = true;
            return false;
        }
        index = *selected - 1;
    }
    else {
        index = 0;
    }
    const auto& controller = all_controllers[index];

    if (controller.type == InterfaceData::Controller::Type::Browser && !select_browser(controller.browser, false)) {
        return false;
    }
    if (controller.type == InterfaceData::Controller::Type::HarmonyOS && !select_harmonyos()) {
        return false;
    }
    if (controller.type == InterfaceData::Controller::Type::IOS && config_.configuration().controller.name != controller.name) {
        config_.configuration().ios = { };
    }
    config_.configuration().controller.name = controller.name;
    config_.configuration().controller.type = controller.type;

    switch (controller.type) {
    case InterfaceData::Controller::Type::Win32ChildSession:
    case InterfaceData::Controller::Type::Browser:
    case InterfaceData::Controller::Type::HarmonyOS:
    case InterfaceData::Controller::Type::Custom:
        return true;
    case InterfaceData::Controller::Type::Adb:
        config_.configuration().controller.type = InterfaceData::Controller::Type::Adb;
        return select_adb();
    case InterfaceData::Controller::Type::IOS:
        return select_ios(controller.ios);
    case InterfaceData::Controller::Type::Win32:
        config_.configuration().controller.type = InterfaceData::Controller::Type::Win32;
        return select_win32_hwnd(controller.win32);
    case InterfaceData::Controller::Type::MacOS:
        config_.configuration().controller.type = InterfaceData::Controller::Type::MacOS;
        return select_macos(controller.macos);
    case InterfaceData::Controller::Type::PlayCover:
        if (!kPlayCoverSupported) {
            std::cout << "\nPlayCover controller is only available on macOS.\n";
            // Check if there are other controllers available
            bool has_other_controllers = std::ranges::any_of(all_controllers, [](const auto& ctrl) {
                return ctrl.type != InterfaceData::Controller::Type::PlayCover;
            });
            if (has_other_controllers) {
                std::cout << "Please select another controller.\n\n";
                return mpause() && select_controller();
            }
            else {
                std::cout << "No other controllers available.\n\n";
                return mpause();
            }
        }
        config_.configuration().controller.type = InterfaceData::Controller::Type::PlayCover;
        return select_playcover(controller.playcover);
    case InterfaceData::Controller::Type::Linux:
        if (!kLinuxSupported) {
            std::cout << "\nLinux controller is only available on Linux.\n";
            // Check if there are other controllers available
            bool has_other_controllers =
                std::ranges::any_of(all_controllers, [](const auto& ctrl) { return ctrl.type != InterfaceData::Controller::Type::Linux; });
            if (has_other_controllers) {
                std::cout << "Please select another controller.\n\n";
                return mpause() && select_controller();
            }
            else {
                std::cout << "No other controllers available.\n\n";
                return mpause();
            }
        }
        config_.configuration().controller.type = InterfaceData::Controller::Type::Linux;
        return select_linux(controller.lnx);
    case InterfaceData::Controller::Type::Gamepad:
        if (!kGamepadSupported) {
            std::cout << "\nGamepad controller is only available on Windows.\n";
            // Check if there are other controllers available
            bool has_other_controllers = std::ranges::any_of(all_controllers, [](const auto& ctrl) {
                return ctrl.type != InterfaceData::Controller::Type::Gamepad;
            });
            if (has_other_controllers) {
                std::cout << "Please select another controller.\n\n";
                return mpause() && select_controller();
            }
            else {
                std::cout << "No other controllers available.\n\n";
                return mpause();
            }
        }
        config_.configuration().controller.type = InterfaceData::Controller::Type::Gamepad;
        return select_gamepad(controller.gamepad);
    default:
        LogError << "Unknown controller type" << VAR(controller.type);
        return false;
    }

    return true;
}

bool Interactor::select_harmonyos()
{
    auto list = MaaToolkitHarmonyOSDeviceListCreate();
    OnScopeLeave([&]() { MaaToolkitHarmonyOSDeviceListDestroy(list); });
    if (!MaaToolkitHarmonyOSDeviceFind(list) || !MaaToolkitHarmonyOSDeviceListSize(list)) {
        std::cout << "No online HarmonyOS devices found. Check HDC and the device connection.\n";
        return false;
    }
    const auto count = MaaToolkitHarmonyOSDeviceListSize(list);
    std::cout << "### Select HarmonyOS device ###\n";
    for (size_t i = 0; i < count; ++i) {
        auto device = MaaToolkitHarmonyOSDeviceListAt(list, i);
        std::cout << MAA_NS::utf8_to_crt(
            std::format(
                "\t{}. {} ({})\n",
                i + 1,
                MaaPiCliTerminal::sanitize(MaaToolkitHarmonyOSDeviceGetName(device)),
                MaaPiCliTerminal::sanitize(MaaToolkitHarmonyOSDeviceGetHdcPath(device))));
    }
    auto choice = input(count);
    if (!choice) {
        input_aborted_ = true;
        return false;
    }
    auto device = MaaToolkitHarmonyOSDeviceListAt(list, *choice - 1);
    config_.configuration().harmonyos =
        MAA_PROJECT_INTERFACE_NS::Configuration::HarmonyOSConfig { MaaToolkitHarmonyOSDeviceGetHdcPath(device),
                                                                   MaaToolkitHarmonyOSDeviceGetHdcSerial(device) };
    return true;
}

bool Interactor::select_browser(const json::object& browser, bool reconnect)
{
    using namespace MAA_PROJECT_INTERFACE_NS;
    auto& saved = config_.configuration().browser;
    const auto mode = browser.get("connection", "Attach");
    json::object local = browser;
    local.erase("url_regex");
    local.erase("title_regex");
    local["connection"] = mode;
    local["input"] = browser.get("input", "Mouse");
    auto local_field = [&](const std::string& key, const std::string& prompt) {
        auto value = saved.get("connection", "Attach") == mode ? saved.get(key, "") : std::string();
        if (!reconnect || (key == "endpoint" && value.empty())) {
            auto line = read_line(prompt);
            if (!line) {
                input_aborted_ = true;
                return false;
            }
            value = *line;
        }
        if (!value.empty()) {
            local[key] = value;
        }
        return true;
    };
    if (mode != "Endpoint" && !local_field("user_data_dir", "Browser user data directory (empty for default): ")) {
        return false;
    }
    if (mode == "Launch") {
        if (!local_field("executable", "Browser executable (empty for automatic detection): ")) {
            return false;
        }
        saved = std::move(local);
        return true;
    }
    if (mode == "Endpoint" && !browser.contains("endpoint")
        && (!local_field("endpoint", "CDP endpoint: ") || !local.contains("endpoint"))) {
        return false;
    }
    auto title = MAA_NS::regex_valid(MAA_NS::to_u16(browser.get("title_regex", "")));
    auto url = MAA_NS::regex_valid(MAA_NS::to_u16(browser.get("url_regex", "")));
    if (!title || !url) {
        LogError << "Invalid browser page filter";
        return false;
    }
    auto params = browser_params(browser, local);
    const auto connection = params.connection();
    auto list = MaaToolkitBrowserPageListCreate();
    OnScopeLeave([&]() { MaaToolkitBrowserPageListDestroy(list); });
    if (!MaaToolkitBrowserPageFindAll(&connection, list)) {
        LogError << "Failed to enumerate browser pages";
        return false;
    }
    std::vector<const MaaToolkitBrowserPage*> pages;
    for (size_t i = 0; i < MaaToolkitBrowserPageListSize(list); ++i) {
        auto page = MaaToolkitBrowserPageListAt(list, i);
        std::string name = MaaToolkitBrowserPageGetTitle(page);
        std::string address = MaaToolkitBrowserPageGetUrl(page);
        if (!boost::regex_search(MAA_NS::to_u16(name), *title) || !boost::regex_search(MAA_NS::to_u16(address), *url)) {
            continue;
        }
        const auto* id = MaaToolkitBrowserPageGetTargetId(page);
        if (reconnect && id == saved.get("target_id", "") && mode == saved.get("connection", "Attach")
            && params.endpoint == saved.get("endpoint", "")) {
            local["target_id"] = id;
            saved = std::move(local);
            return true;
        }
        pages.push_back(page);
    }
    if (pages.empty()) {
        LogError << "No matching browser pages";
        return false;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
        std::cout << MAA_NS::utf8_to_crt(
            std::format(
                "\t{}. {} ({})\n",
                i + 1,
                MaaPiCliTerminal::sanitize(MaaToolkitBrowserPageGetTitle(pages[i])),
                MaaPiCliTerminal::sanitize(MaaToolkitBrowserPageGetUrl(pages[i]))));
    }
    auto choice = input(pages.size());
    if (!choice) {
        input_aborted_ = true;
        return false;
    }
    local["target_id"] = MaaToolkitBrowserPageGetTargetId(pages[*choice - 1]);
    saved = std::move(local);
    return true;
}

bool Interactor::select_adb()
{
    std::cout << "### Select Android device ###\n\n";

    std::cout << "\t1. Auto detect (ADB)\n";
    std::cout << "\t2. Manual input (ADB)\n";
    std::cout << "\n";

    auto selected = input(2);
    if (!selected) {
        input_aborted_ = true;
        return false;
    }

    switch (*selected) {
    case 1:
        return select_adb_auto_detect();

    case 2:
        return select_adb_manual_input();
    }

    return false;
}

bool Interactor::select_adb_auto_detect()
{
    std::cout << "Finding device...\n\n";

    auto list_handle = MaaToolkitAdbDeviceListCreate();
    OnScopeLeave([&]() { MaaToolkitAdbDeviceListDestroy(list_handle); });

    MaaToolkitAdbDeviceFind(list_handle);

    size_t size = MaaToolkitAdbDeviceListSize(list_handle);
    if (size == 0) {
        std::cout << "No device found!\n\n";
        return select_adb();
    }

    std::cout << "## Select Device ##\n\n";

    for (size_t i = 0; i < size; ++i) {
        auto device_handle = MaaToolkitAdbDeviceListAt(list_handle, i);

        std::string name = MaaToolkitAdbDeviceGetName(device_handle);
        std::string path = MaaToolkitAdbDeviceGetAdbPath(device_handle);
        std::string address = MaaToolkitAdbDeviceGetAddress(device_handle);

        std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n\t\t{}\n\t\t{}\n", i + 1, name, path, address));
    }
    std::cout << "\n";

    auto selected = input(size);
    if (!selected) {
        input_aborted_ = true;
        return false;
    }
    const size_t index = static_cast<size_t>(*selected - 1);
    auto& adb_config = config_.configuration().adb;

    auto device_handle = MaaToolkitAdbDeviceListAt(list_handle, index);

    adb_config.name = MaaToolkitAdbDeviceGetName(device_handle);
    adb_config.adb_path = MaaToolkitAdbDeviceGetAdbPath(device_handle);
    adb_config.address = MaaToolkitAdbDeviceGetAddress(device_handle);

    return true;
}

bool Interactor::select_adb_manual_input()
{
    auto read_required = [](std::string_view field) -> std::optional<std::string> {
        while (auto value = read_line(std::format("Please input {}: ", field))) {
            if (value->find_first_not_of(" \t\r\n\v\f") != std::string::npos) {
                return value;
            }
            std::cout << field << " cannot be empty.\n";
        }
        return std::nullopt;
    };

    auto adb_path = read_required("ADB path");
    if (!adb_path) {
        input_aborted_ = true;
        return false;
    }
    std::cout << "\n";

    auto adb_address = read_required("ADB address");
    if (!adb_address) {
        input_aborted_ = true;
        return false;
    }

    config_.configuration().adb = {
        .name = std::format("{}-{}", *adb_address, *adb_path),
        .adb_path = std::move(*adb_path),
        .address = std::move(*adb_address),
    };
    std::cout << "\n";

    return true;
}

bool Interactor::select_playcover(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::PlayCoverConfig& playcover_config)
{
    std::cout << "### Configure PlayCover ###\n\n";

    auto& pc = config_.configuration().playcover;

    // Default address if not configured
    std::string default_address = pc.address.empty() ? "127.0.0.1:1717" : pc.address;

    // Ask for address (use default if empty input)
    auto buffer = read_line(std::format("PlayTools service address (host:port) [{}]: ", default_address));
    if (!buffer) {
        input_aborted_ = true;
        return false;
    }

    pc.address = buffer->empty() ? default_address : *buffer;
    pc.uuid = playcover_config.uuid;
    std::cout << "\n";

    return true;
}

bool Interactor::select_ios_auto_detect(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::IOSConfig& ios_config)
{
    const auto connection = ios_config.connection_method();
    if (!connection) {
        LogError << "Invalid iOS connection method" << VAR(ios_config.connection);
        return false;
    }
    std::cout << "Searching iOS devices...\n";
    auto* list = MaaToolkitIOSDeviceListCreate();
    if (!list) {
        return true;
    }
    OnScopeLeave([&]() { MaaToolkitIOSDeviceListDestroy(list); });
    const auto options = json::value(ios_config.config).to_string();
    if (!MaaToolkitIOSDeviceFindWithOptions(*connection, options.c_str(), nullptr, nullptr, list)) {
        std::cout << MaaToolkitIOSDeviceListGetWarnings(list) << "\n";
        return true;
    }
    std::vector<const MaaToolkitIOSDevice*> devices;
    for (MaaSize i = 0; i < MaaToolkitIOSDeviceListSize(list); ++i) {
        const auto* device = MaaToolkitIOSDeviceListAt(list, i);
        if (!device || !MaaToolkitIOSDeviceGetUdid(device)[0]) {
            continue;
        }
        devices.push_back(device);
        std::cout << MAA_NS::utf8_to_crt(
            std::format("\t{}. {}  {}\n", devices.size(), MaaToolkitIOSDeviceGetName(device), MaaToolkitIOSDeviceGetUdid(device)));
    }
    if (devices.empty()) {
        std::cout << "No selectable device. Pair and prepare the device with xdb, or enter a UDID manually.\n";
        return true;
    }
    std::cout << std::format("\t{}. Enter a UDID manually\n", devices.size() + 1);
    const auto choice = input(devices.size() + 1, "Select device");
    if (!choice) {
        input_aborted_ = true;
        return false;
    }
    if (*choice <= static_cast<int>(devices.size())) {
        config_.configuration().ios.udid = MaaToolkitIOSDeviceGetUdid(devices[*choice - 1]);
    }
    return true;
}

bool Interactor::select_ios(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::IOSConfig& ios_config)
{
    std::cout << "### Configure iOS device ###\n\n"
                 "Pair and prepare the device with xdb before running tasks.\n";
    if (!ios_config.udid.empty()) {
        return true;
    }
    auto& ios = config_.configuration().ios;
    bool search = ios.udid.empty();
    if (!ios.udid.empty()) {
        std::cout << std::format("\n### Select iOS device ###\n\n\t1. Use current device: {}\n", ios.udid)
                  << "\t2. Search devices\n"
                     "\t3. Enter a UDID manually\n";
        const auto choice = input(3, "Choose device action", 1);
        if (!choice) {
            input_aborted_ = true;
            return false;
        }
        if (*choice == 1) {
            return true;
        }
        search = *choice == 2;
    }
    if (search && !select_ios_auto_detect(ios_config)) {
        return false;
    }

    std::cout << "Device UDID is required. Select a discovered device or enter its UDID.\n";
    do {
        const auto value = read_line(std::format("UDID [{}]: ", ios.udid));
        if (!value) {
            input_aborted_ = true;
            return false;
        }
        if (!value->empty()) {
            ios.udid = *value;
        }
        if (ios.udid.empty()) {
            std::cout << "Device UDID cannot be empty.\n";
        }
    } while (ios.udid.empty());
    return true;
}

std::string Interactor::format_win32_config(const MAA_PROJECT_INTERFACE_NS::Configuration::Win32Config& win32_config)
{
    return std::format(
        "{}\n\t\t{}\n\t\t{}",
        win32_config.hwnd,
        MAA_NS::from_u16(win32_config.class_name),
        MAA_NS::from_u16(win32_config.window_name));
}

std::string Interactor::format_gamepad_config(const MAA_PROJECT_INTERFACE_NS::Configuration::GamepadConfig& gamepad_config)
{
    return std::format(
        "{}\n\t\t{}\n\t\t{}",
        gamepad_config.hwnd,
        MAA_NS::from_u16(gamepad_config.class_name),
        MAA_NS::from_u16(gamepad_config.window_name));
}

bool Interactor::select_win32_hwnd(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::Win32Config& win32_config)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    config_.configuration().win32 = { };
    if (win32_config.deferred_binding) {
        return true;
    }
    auto list_handle = MaaToolkitDesktopWindowListCreate();
    OnScopeLeave([&]() { MaaToolkitDesktopWindowListDestroy(list_handle); });

    MaaToolkitDesktopWindowFindAll(list_handle);

    size_t list_size = MaaToolkitDesktopWindowListSize(list_handle);

    auto class_regex = MAA_NS::regex_valid(MAA_NS::to_u16(win32_config.class_regex));
    auto window_regex = MAA_NS::regex_valid(MAA_NS::to_u16(win32_config.window_regex));
    if (!class_regex || !window_regex) {
        LogError << "regex is invalid" << VAR(win32_config.class_regex) << VAR(win32_config.window_regex);
        return false;
    }

    std::vector<Configuration::Win32Config> matched_config;
    for (size_t i = 0; i < list_size; ++i) {
        Configuration::Win32Config rt_config;

        auto window_handle = MaaToolkitDesktopWindowListAt(list_handle, i);
        rt_config.hwnd = MaaToolkitDesktopWindowGetHandle(window_handle);
        rt_config.class_name = MAA_NS::to_u16(MaaToolkitDesktopWindowGetClassName(window_handle));
        rt_config.window_name = MAA_NS::to_u16(MaaToolkitDesktopWindowGetWindowName(window_handle));

        if (boost::regex_search(rt_config.class_name, *class_regex) && boost::regex_search(rt_config.window_name, *window_regex)) {
            matched_config.emplace_back(std::move(rt_config));
        }
    }

    if (matched_config.empty()) {
        LogError << "Window Not Found" << VAR(win32_config.class_regex) << VAR(win32_config.window_regex);
        mpause();
        return false;
    }
    size_t matched_size = matched_config.size();
    if (matched_size == 1) {
        config_.configuration().win32 = matched_config.front();
        return true;
    }

    std::cout << "### Select HWND ###\n\n";

    for (size_t i = 0; i < matched_size; ++i) {
        std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n", i + 1, format_win32_config(matched_config.at(i))));
    }
    std::cout << "\n";

    auto selected = input(matched_size);
    if (!selected) {
        input_aborted_ = true;
        return false;
    }
    const size_t index = static_cast<size_t>(*selected - 1);
    config_.configuration().win32 = matched_config.at(index);

    return true;
}

bool Interactor::select_gamepad(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::GamepadConfig& gamepad_config)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    std::cout << "### Configure Gamepad Controller ###\n\n";

    config_.configuration().gamepad = { };
    if (gamepad_config.class_regex.empty() && gamepad_config.window_regex.empty()) {
        return true;
    }

    // Select window for screencap (optional, reuse Win32 window selection logic)
    auto list_handle = MaaToolkitDesktopWindowListCreate();
    OnScopeLeave([&]() { MaaToolkitDesktopWindowListDestroy(list_handle); });

    MaaToolkitDesktopWindowFindAll(list_handle);

    size_t list_size = MaaToolkitDesktopWindowListSize(list_handle);

    auto class_regex = MAA_NS::regex_valid(MAA_NS::to_u16(gamepad_config.class_regex));
    auto window_regex = MAA_NS::regex_valid(MAA_NS::to_u16(gamepad_config.window_regex));
    if (!class_regex || !window_regex) {
        LogError << "regex is invalid" << VAR(gamepad_config.class_regex) << VAR(gamepad_config.window_regex);
        std::cout << "Window regex is invalid, screencap will not be available.\n";
        config_.configuration().gamepad.hwnd = nullptr;
    }
    else {
        std::vector<Configuration::GamepadConfig> matched_config;
        for (size_t i = 0; i < list_size; ++i) {
            Configuration::GamepadConfig rt_config;

            auto window_handle = MaaToolkitDesktopWindowListAt(list_handle, i);
            rt_config.hwnd = MaaToolkitDesktopWindowGetHandle(window_handle);
            rt_config.class_name = MAA_NS::to_u16(MaaToolkitDesktopWindowGetClassName(window_handle));
            rt_config.window_name = MAA_NS::to_u16(MaaToolkitDesktopWindowGetWindowName(window_handle));

            if (boost::regex_search(rt_config.class_name, *class_regex) && boost::regex_search(rt_config.window_name, *window_regex)) {
                matched_config.emplace_back(std::move(rt_config));
            }
        }

        if (matched_config.empty()) {
            std::cout << "No matching window found, screencap will not be available.\n";
            config_.configuration().gamepad.hwnd = nullptr;
        }
        else {
            size_t matched_size = matched_config.size();
            if (matched_size == 1) {
                config_.configuration().gamepad.hwnd = matched_config.front().hwnd;
                config_.configuration().gamepad.class_name = matched_config.front().class_name;
                config_.configuration().gamepad.window_name = matched_config.front().window_name;
            }
            else {
                std::cout << "### Select HWND for screencap ###\n\n";

                for (size_t i = 0; i < matched_size; ++i) {
                    std::cout << MAA_NS::utf8_to_crt(
                        std::format(
                            "\t{}. {}\n\t\t{}\n\t\t{}\n",
                            i + 1,
                            matched_config.at(i).hwnd,
                            MAA_NS::from_u16(matched_config.at(i).class_name),
                            MAA_NS::from_u16(matched_config.at(i).window_name)));
                }
                std::cout << "\n";

                auto selected = input(matched_size);
                if (!selected) {
                    input_aborted_ = true;
                    return false;
                }
                const auto& window = matched_config.at(static_cast<size_t>(*selected - 1));
                config_.configuration().gamepad.hwnd = window.hwnd;
                config_.configuration().gamepad.class_name = window.class_name;
                config_.configuration().gamepad.window_name = window.window_name;
            }
        }
    }

    return true;
}

bool Interactor::select_macos(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::MacOSConfig& macos_config)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    std::cout << "### Configure macOS Controller ###\n\n";

    auto& mac = config_.configuration().macos;

    // Select window using title_regex
    const auto& title_regex_str = macos_config.title_regex;
    auto title_regex = MAA_NS::regex_valid(MAA_NS::to_u16(title_regex_str));
    if (title_regex) {
        auto list_handle = MaaToolkitDesktopWindowListCreate();
        OnScopeLeave([&]() { MaaToolkitDesktopWindowListDestroy(list_handle); });

        MaaToolkitDesktopWindowFindAll(list_handle);

        size_t list_size = MaaToolkitDesktopWindowListSize(list_handle);

        std::vector<std::pair<uint32_t, std::string>> matched_windows;
        for (size_t i = 0; i < list_size; ++i) {
            auto window_handle = MaaToolkitDesktopWindowListAt(list_handle, i);
            std::string window_name = MaaToolkitDesktopWindowGetWindowName(window_handle);

            if (boost::regex_search(MAA_NS::to_u16(window_name), *title_regex)) {
                void* hwnd = MaaToolkitDesktopWindowGetHandle(window_handle);
                // On macOS, hwnd is (void*)(uintptr_t)windowID, so extract uint32_t
                uint32_t window_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd));
                matched_windows.emplace_back(window_id, window_name);
            }
        }

        if (!matched_windows.empty()) {
            if (matched_windows.size() == 1) {
                mac.window_id = matched_windows.front().first;
                mac.title = matched_windows.front().second;
                std::cout << "Auto-selected window ID: " << mac.window_id << "\n\n";
            }
            else {
                std::cout << "### Select Window ###\n\n";
                for (size_t i = 0; i < matched_windows.size(); ++i) {
                    std::cout << MAA_NS::utf8_to_crt(
                        std::format("\t{}. Window ID: {} - {}\n", i + 1, matched_windows[i].first, matched_windows[i].second));
                }
                std::cout << "\n";

                auto selected = input(matched_windows.size());
                if (!selected) {
                    input_aborted_ = true;
                    return false;
                }
                const auto& window = matched_windows.at(static_cast<size_t>(*selected - 1));
                mac.window_id = window.first;
                mac.title = window.second;
            }
        }
        else {
            LogWarn << "No window matched regex" << VAR(title_regex_str);
            std::cout << "No window found matching regex.\n\n";
            return false;
        }
    }
    else {
        LogError << "Invalid title regex" << VAR(title_regex_str);
        return false;
    }
    return true;
}

bool Interactor::select_linux(const MAA_PROJECT_INTERFACE_NS::InterfaceData::Controller::LinuxConfig& linux_config)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    std::cout << "### Configure Linux Controller ###\n\n";

    auto& lnx = config_.configuration().lnx;

    const std::string input = normalize_linux_input_method(linux_config.input);

    if (linux_config.screencap == "Weston") {
        if (!select_wayland_socket(lnx.weston_socket_path)) {
            return false;
        }
    }
    else if (
        needs_wayland_socket(linux_config) && lnx.wlr_socket_path.empty() && linux_config.wlr_socket_path.empty()
        && !select_wayland_socket(lnx.wlr_socket_path)) {
        return false;
    }

    if (input == "Libei") {
        const std::string default_eis = lnx.eis_socket_path;
        while (true) {
            auto socket_path = read_line(std::format("EIS socket path (e.g. /run/user/1000/gamescope-0-ei) [{}]: ", default_eis));
            if (!socket_path) {
                input_aborted_ = true;
                return false;
            }

            if (!socket_path->empty()) {
                lnx.eis_socket_path = std::move(*socket_path);
                break;
            }
            if (!default_eis.empty()) {
                lnx.eis_socket_path = default_eis;
                break;
            }
            std::cout << "EIS socket path is required.\n";
        }
        std::cout << "\n";
    }

    if (input == "UInput") {
        return input_uinput_width_height();
    }

    return true;
}

bool Interactor::input_uinput_width_height()
{
    auto& lnx = config_.configuration().lnx;

    auto read_dimension = [&](const std::string& label, int& value) -> bool {
        while (true) {
            auto buffer = read_line(std::format("Screen {} [{}]: ", label, value));
            if (!buffer) {
                input_aborted_ = true;
                return false;
            }

            if (buffer->empty() && value > 0) {
                return true;
            }

            int parsed = 0;
            const auto* first = buffer->data();
            const auto* last = first + buffer->size();
            const bool digits_only = std::ranges::all_of(*buffer, [](unsigned char c) { return c >= '0' && c <= '9'; });
            if (digits_only) {
                auto [ptr, ec] = std::from_chars(first, last, parsed);
                if (ec == std::errc { } && ptr == last && parsed > 0) {
                    value = parsed;
                    return true;
                }
            }

            std::cout << "Screen " << label << " must be a positive integer.\n";
        }
    };

    if (!read_dimension("width", lnx.uinput_screen_width) || !read_dimension("height", lnx.uinput_screen_height)) {
        return false;
    }

    std::cout << "\n";
    return true;
}

bool Interactor::select_wayland_socket(std::string& socket)
{
    std::cout << "### Select Wayland Socket ###\n\n";

    std::cout << "\t1. Auto detect\n";
    std::cout << "\t2. Manual input\n";
    std::cout << "\n";

    auto selected = input(2);
    if (!selected) {
        input_aborted_ = true;
        return false;
    }

    switch (*selected) {
    case 1:
        return select_wayland_socket_auto_detect(socket);

    case 2:
        return select_wayland_socket_manual_input(socket);
    }

    return false;
}

bool Interactor::select_wayland_socket_auto_detect(std::string& socket)
{
    std::cout << "Finding sockets...\n\n";

    auto list_handle = MaaToolkitDesktopWindowListCreate();
    OnScopeLeave([&]() { MaaToolkitDesktopWindowListDestroy(list_handle); });

    MaaToolkitDesktopWindowFindAll(list_handle);

    size_t size = MaaToolkitDesktopWindowListSize(list_handle);
    if (size == 0) {
        std::cout << "No sockets found!\n\n";
        return select_wayland_socket(socket);
    }

    std::cout << "## Select Socket ##\n\n";

    for (size_t i = 0; i < size; ++i) {
        auto compositor = MaaToolkitDesktopWindowListAt(list_handle, i);

        auto id = MaaToolkitDesktopWindowGetHandle(compositor);
        std::string name = MaaToolkitDesktopWindowGetWindowName(compositor);
        std::string path = MaaToolkitDesktopWindowGetClassName(compositor);

        std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n\t\t{}\n\t\t{}\n", i + 1, id, name, path));
    }
    std::cout << "\n";

    auto selected = input(size);
    if (!selected) {
        input_aborted_ = true;
        return false;
    }
    const size_t index = static_cast<size_t>(*selected - 1);

    auto compositor = MaaToolkitDesktopWindowListAt(list_handle, index);

    socket = MaaToolkitDesktopWindowGetClassName(compositor);
    return !socket.empty();
}

bool Interactor::select_wayland_socket_manual_input(std::string& socket)
{
    auto socket_path = read_line("Please input Wayland socket path: ");
    if (!socket_path) {
        input_aborted_ = true;
        return false;
    }
    socket = *socket_path;
    std::cout << "\n";

    return !socket.empty();
}

bool Interactor::select_resource()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& all_resources = config_.interface_data().resource;
    const auto& current_controller = config_.configuration().controller.name;

    if (all_resources.empty()) {
        LogError << "Resource is empty";
        return false;
    }

    // Filter resources by current controller
    std::vector<const InterfaceData::Resource*> available_resources;
    for (const auto& res : all_resources) {
        // If controller list is empty, resource supports all controllers
        if (res.controller.empty() || std::ranges::find(res.controller, current_controller) != res.controller.end()) {
            available_resources.push_back(&res);
        }
    }

    if (available_resources.empty()) {
        LogError << "No resource available for controller" << VAR(current_controller);
        return false;
    }

    int index = 0;
    if (available_resources.size() != 1) {
        std::cout << "### Select resource ###\n\n";
        for (size_t i = 0; i < available_resources.size(); ++i) {
            const auto& res = *available_resources[i];
            std::string display_name = get_display_name(res.name, res.label);
            std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n", i + 1, display_name));
            if (!res.description.empty()) {
                std::string desc_text = read_text_content(res.description);
                std::cout << "\t   " << MAA_NS::utf8_to_crt(desc_text) << "\n";
            }
        }
        std::cout << "\n";
        auto selected = input(available_resources.size());
        if (!selected) {
            input_aborted_ = true;
            return false;
        }
        index = *selected - 1;
    }
    else {
        index = 0;
    }
    const auto& resource = *available_resources[index];

    config_.configuration().resource = resource.name;

    return true;
}

bool Interactor::add_task()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& all_data_tasks = config_.interface_data().task;
    const auto& current_resource = config_.configuration().resource;
    const auto& current_controller = config_.configuration().controller.name;

    if (all_data_tasks.empty()) {
        LogError << "Task is empty";
        std::cout << "No tasks available.\n\n";
        return mpause();
    }

    // Filter tasks by current resource and controller
    std::vector<const InterfaceData::Task*> available_tasks;
    for (const auto& task : all_data_tasks) {
        // If resource list is empty, task supports all resources
        if (!task.resource.empty() && std::ranges::find(task.resource, current_resource) == task.resource.end()) {
            continue;
        }
        // If controller list is empty, task supports all controllers
        if (!task.controller.empty() && std::ranges::find(task.controller, current_controller) == task.controller.end()) {
            continue;
        }
        available_tasks.push_back(&task);
    }

    if (available_tasks.empty()) {
        LogError << "No task available for resource" << VAR(current_resource) << "and controller" << VAR(current_controller);
        return false;
    }

    std::cout << "### Add task ###\n\n";
    for (size_t i = 0; i < available_tasks.size(); ++i) {
        const auto& task = *available_tasks[i];
        std::string display_name = get_display_name(task.name, task.label);
        std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n", i + 1, display_name));
        if (!task.description.empty()) {
            std::string desc_text = read_text_content(task.description);
            std::cout << "\t   " << MAA_NS::utf8_to_crt(desc_text) << "\n";
        }
    }
    std::cout << "\n";
    auto input_indexes = input_multi(available_tasks.size());
    if (!input_indexes) {
        input_aborted_ = true;
        return false;
    }

    std::vector<Configuration::Task> selected_tasks;
    for (int index : *input_indexes) {
        const auto& data_task = *available_tasks[index - 1];
        std::string task_display_name = get_display_name(data_task.name, data_task.label);

        std::vector<Configuration::Option> config_options;
        for (const auto& option_name : data_task.option) {
            if (!process_option(option_name, task_display_name, config_options)) {
                LogWarn << "Failed to process option" << VAR(data_task.name) << VAR(option_name);
                return false;
            }
        }

        selected_tasks.emplace_back(Configuration::Task { .name = data_task.name, .option = std::move(config_options) });
    }

    config_.configuration().task.insert(
        config_.configuration().task.end(),
        std::make_move_iterator(selected_tasks.begin()),
        std::make_move_iterator(selected_tasks.end()));

    return true;
}

bool Interactor::add_default_tasks()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& all_data_tasks = config_.interface_data().task;
    const auto& current_resource = config_.configuration().resource;
    const auto& current_controller = config_.configuration().controller.name;

    for (const auto& task : all_data_tasks) {
        // Skip tasks without default_check
        if (!task.default_check) {
            continue;
        }

        // Check if task supports current resource
        if (!task.resource.empty() && std::ranges::find(task.resource, current_resource) == task.resource.end()) {
            continue;
        }

        // Check if task supports current controller
        if (!task.controller.empty() && std::ranges::find(task.controller, current_controller) == task.controller.end()) {
            continue;
        }

        std::string task_display_name = get_display_name(task.name, task.label);

        // Process options for this task
        std::vector<Configuration::Option> config_options;
        for (const auto& option_name : task.option) {
            // 自动添加 default_check 任务：带 default_case 的 option 直接采用默认值，不打断批量添加
            if (!process_option(option_name, task_display_name, config_options, /*auto_accept_default=*/true)) {
                LogWarn << "Failed to process option for default task" << VAR(task.name) << VAR(option_name);
                return false;
            }
        }

        config_.configuration().task.emplace_back(Configuration::Task { .name = task.name, .option = std::move(config_options) });
        std::cout << "Auto-added default task: " << MAA_NS::utf8_to_crt(task_display_name) << "\n";
    }

    if (!config_.configuration().task.empty()) {
        std::cout << "\n";
    }

    return true;
}

bool Interactor::process_option(
    const std::string& option_name,
    const std::string& task_display_name,
    std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& config_options,
    bool auto_accept_default,
    const std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>* current_options)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    if (!config_.interface_data().option.contains(option_name)) {
        LogError << "Option not found" << VAR(option_name);
        return false;
    }

    const auto& opt = config_.interface_data().option.at(option_name);

    // v2.3.1: check option applicability
    if (!opt.controller.empty() && std::ranges::find(opt.controller, config_.configuration().controller.name) == opt.controller.end()) {
        return true;
    }
    if (!opt.resource.empty() && std::ranges::find(opt.resource, config_.configuration().resource) == opt.resource.end()) {
        return true;
    }

    Configuration::Option config_opt;
    config_opt.name = option_name;
    const Configuration::Option* current_config_opt = current_options ? find_config_option(*current_options, option_name) : nullptr;

    std::string opt_display_name = get_display_name(option_name, opt.label);

    std::vector<const InterfaceData::Option::Case*> selected_cases;

    // 协议：default_case 是 option 的「初始选中值」，不是「跳过交互」。这里只把它解析成预选 case，
    // 交互流程中仍会列出 cases 让用户确认（回车即采用默认值）；仅自动补全流程直接采用。
    const InterfaceData::Option::Case* default_case_ptr = nullptr;
    if (auto* str = std::get_if<std::string>(&opt.default_case); str && !str->empty()) {
        auto case_iter = std::ranges::find(opt.cases, *str, std::mem_fn(&InterfaceData::Option::Case::name));
        if (case_iter != opt.cases.end()) {
            default_case_ptr = &(*case_iter);
        }
        else if (opt.type == InterfaceData::Option::Type::Select || opt.type == InterfaceData::Option::Type::Switch) {
            // 旧实现会把这个不存在的名字直接写进配置，随后被 check_task 判定失效而删掉整个任务
            LogWarn << "default_case not found in cases, ignoring it" << VAR(option_name) << VAR(*str);
        }
    }
    const InterfaceData::Option::Case* initial_case_ptr = default_case_ptr;
    if (current_config_opt && (opt.type == InterfaceData::Option::Type::Select || opt.type == InterfaceData::Option::Type::Switch)) {
        auto current_case_iter = std::ranges::find(opt.cases, current_config_opt->value, std::mem_fn(&InterfaceData::Option::Case::name));
        if (current_case_iter != opt.cases.end()) {
            initial_case_ptr = &(*current_case_iter);
        }
    }

    switch (opt.type) {
    case InterfaceData::Option::Type::Select: {
        if (opt.cases.empty()) {
            LogError << "Select option must have at least 1 case" << VAR(option_name);
            return false;
        }

        if (initial_case_ptr && auto_accept_default) {
            config_opt.value = initial_case_ptr->name;
            selected_cases.push_back(initial_case_ptr);
            break;
        }

        std::cout << MAA_NS::utf8_to_crt(std::format("\n\n## Select option \"{}\" for \"{}\" ##\n\n", opt_display_name, task_display_name));
        if (!opt.description.empty()) {
            std::string desc_text = read_text_content(opt.description);
            std::cout << MAA_NS::utf8_to_crt(desc_text) << "\n\n";
        }

        size_t default_index = 0; // 1-based, 0 means no default
        for (size_t i = 0; i < opt.cases.size(); ++i) {
            const auto& case_item = opt.cases[i];
            std::string case_display_name = get_display_name(case_item.name, case_item.label);
            const bool is_default = initial_case_ptr == &case_item;
            if (is_default) {
                default_index = i + 1;
            }
            std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}{}\n", i + 1, case_display_name, is_default ? " (default)" : ""));
            if (!case_item.description.empty()) {
                std::string case_desc = read_text_content(case_item.description);
                std::cout << "\t   " << MAA_NS::utf8_to_crt(case_desc) << "\n";
            }
        }
        std::cout << "\n";

        const auto selected = input(opt.cases.size(), "Please input", static_cast<int>(default_index));
        if (!selected) {
            input_aborted_ = true;
            return false;
        }
        if (*selected < 1 || static_cast<size_t>(*selected) > opt.cases.size()) {
            LogError << "Invalid selection" << VAR(option_name) << VAR(*selected);
            return false;
        }

        const size_t case_index = static_cast<size_t>(*selected) - 1;
        config_opt.value = opt.cases[case_index].name;
        selected_cases.push_back(&opt.cases[case_index]);
    } break;

    case InterfaceData::Option::Type::Switch: {
        // Switch 类型必须有恰好两个 cases
        if (opt.cases.size() < 2) {
            LogError << "Switch option must have at least 2 cases" << VAR(option_name) << VAR(opt.cases.size());
            return false;
        }

        static const std::unordered_set<std::string> yes_names = { "Yes", "yes", "Y", "y" };
        static const std::unordered_set<std::string> no_names = { "No", "no", "N", "n" };

        auto find_named_case = [&](const std::unordered_set<std::string>& names) -> const InterfaceData::Option::Case* {
            for (const auto& case_item : opt.cases) {
                if (names.contains(case_item.name)) {
                    return &case_item;
                }
            }
            return nullptr;
        };
        const auto* yes_case = find_named_case(yes_names);
        const auto* no_case = find_named_case(no_names);

        if (initial_case_ptr && auto_accept_default) {
            config_opt.value = initial_case_ptr->name;
            selected_cases.push_back(initial_case_ptr);
            break;
        }

        std::cout << MAA_NS::utf8_to_crt(std::format("\n\n## Switch option \"{}\" for \"{}\" ##\n\n", opt_display_name, task_display_name));
        if (!opt.description.empty()) {
            std::string desc_text = read_text_content(opt.description);
            std::cout << MAA_NS::utf8_to_crt(desc_text) << "\n\n";
        }

        // 协议要求 switch 的 case.name 使用 Yes/No 系列。命名不匹配时退回编号选择：
        // 旧实现的 fallback 会把 Y 与 N 都映射到同一个 case（常见于按 cases[0] 兜底）
        if (opt.cases.size() != 2 || !yes_case || !no_case) {
            LogWarn << "Switch option does not contain exactly two Yes/No cases, fall back to numbered selection" << VAR(option_name);

            size_t fallback_default_index = 0;
            for (size_t i = 0; i < opt.cases.size(); ++i) {
                const auto& case_item = opt.cases[i];
                std::string case_display_name = get_display_name(case_item.name, case_item.label);
                const bool is_default = initial_case_ptr == &case_item;
                if (is_default) {
                    fallback_default_index = i + 1;
                }
                std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}{}\n", i + 1, case_display_name, is_default ? " (default)" : ""));
                if (!case_item.description.empty()) {
                    std::string case_desc = read_text_content(case_item.description);
                    std::cout << "\t   " << MAA_NS::utf8_to_crt(case_desc) << "\n";
                }
            }
            std::cout << "\n";

            const auto selected = input(opt.cases.size(), "Please input", static_cast<int>(fallback_default_index));
            if (!selected) {
                input_aborted_ = true;
                return false;
            }
            if (*selected < 1 || static_cast<size_t>(*selected) > opt.cases.size()) {
                LogError << "Invalid selection" << VAR(option_name) << VAR(*selected);
                return false;
            }

            const auto* fallback_case = &opt.cases[static_cast<size_t>(*selected) - 1];
            selected_cases.push_back(fallback_case);
            config_opt.value = fallback_case->name;
            std::cout << "\n";
            break;
        }

        const std::string yes_display_name = get_display_name(yes_case->name, yes_case->label);
        const std::string no_display_name = get_display_name(no_case->name, no_case->label);
        std::cout << "\tY. " << MAA_NS::utf8_to_crt(yes_display_name) << "\n";
        std::cout << "\tN. " << MAA_NS::utf8_to_crt(no_display_name) << "\n";
        std::cout << "\n";

        // default_case 只在能被 Y/N 表达时作为预选值（指向第三个 case 时忽略）
        const auto* default_yn_case = (initial_case_ptr == yes_case || initial_case_ptr == no_case) ? initial_case_ptr : nullptr;
        if (default_yn_case) {
            std::cout << std::format("Input Y/N (default {}): ", default_yn_case == yes_case ? "Y" : "N");
        }
        else {
            std::cout << "Input Y/N: ";
        }

        std::string buffer;
        bool is_yes = false;
        while (true) {
            auto input_buffer = read_line();
            if (!input_buffer) {
                input_aborted_ = true;
                return false;
            }
            buffer = std::move(*input_buffer);

            if (buffer.empty() && default_yn_case) {
                is_yes = default_yn_case == yes_case;
                break;
            }
            else if (yes_names.contains(buffer)) {
                is_yes = true;
                break;
            }
            else if (no_names.contains(buffer)) {
                is_yes = false;
                break;
            }
            else {
                std::cout << "Invalid input, please input Y/N: ";
            }
        }

        const auto* matched_case = is_yes ? yes_case : no_case;
        selected_cases.push_back(matched_case);
        config_opt.value = matched_case->name;
        std::cout << "\n";
    } break;

    case InterfaceData::Option::Type::Checkbox: {
        if (opt.cases.empty()) {
            LogError << "Checkbox option must have at least 1 case" << VAR(option_name);
            return false;
        }

        auto selection_count_valid = [&opt](const std::vector<std::string>& values) {
            return (!opt.min_count || values.size() >= *opt.min_count) && (!opt.max_count || values.size() <= *opt.max_count);
        };
        const bool allows_empty_selection = !opt.min_count || *opt.min_count == 0;

        // 与 select/switch 一致：default_case 只作为「初始选中值」解析成预选编号（1-based），
        // 交互流程中列出 cases（预选标 [x]，回车即保持预选）；仅自动补全流程直接采用。
        std::vector<int> default_indexes;
        const std::vector<std::string>* initial_values = nullptr;
        if (current_config_opt && selection_count_valid(current_config_opt->values)) {
            const bool all_values_valid = std::ranges::all_of(current_config_opt->values, [&](const auto& value) {
                return std::ranges::find(opt.cases, value, std::mem_fn(&InterfaceData::Option::Case::name)) != opt.cases.end();
            });
            if (all_values_valid) {
                initial_values = &current_config_opt->values;
            }
        }
        if (!initial_values) {
            if (auto* vec = std::get_if<std::vector<std::string>>(&opt.default_case); vec && !vec->empty()) {
                initial_values = vec;
            }
        }
        if (initial_values) {
            for (const auto& default_name : *initial_values) {
                auto case_iter = std::ranges::find(opt.cases, default_name, std::mem_fn(&InterfaceData::Option::Case::name));
                if (case_iter == opt.cases.end()) {
                    // 旧实现会把不存在的名字直接写进配置，随后被 check_task 判定失效而删掉整个任务
                    LogWarn << "initial value not found in cases, ignoring it" << VAR(option_name) << VAR(default_name);
                    continue;
                }
                // 记录 1-based 预选编号，按 cases 顺序排序，与 Configurator 的应用顺序保持一致
                default_indexes.emplace_back(static_cast<int>(case_iter - opt.cases.begin()) + 1);
            }
            std::ranges::sort(default_indexes);
            default_indexes.erase(std::unique(default_indexes.begin(), default_indexes.end()), default_indexes.end());
        }

        if (opt.max_count == 0) {
            config_opt.values.clear();
        }
        else if (!default_indexes.empty() && auto_accept_default) {
            for (const int index : default_indexes) {
                config_opt.values.emplace_back(opt.cases[static_cast<size_t>(index) - 1].name);
            }
            if (!selection_count_valid(config_opt.values)) {
                LogError << "Default checkbox selection count is invalid" << VAR(option_name);
                return false;
            }
        }
        else {
            std::cout << MAA_NS::utf8_to_crt(
                std::format("\n\n## Checkbox option \"{}\" for \"{}\" (multi-select) ##\n\n", opt_display_name, task_display_name));
            if (!opt.description.empty()) {
                std::string desc_text = read_text_content(opt.description);
                std::cout << MAA_NS::utf8_to_crt(desc_text) << "\n\n";
            }
            for (size_t i = 0; i < opt.cases.size(); ++i) {
                const auto& case_item = opt.cases[i];
                std::string case_display_name = get_display_name(case_item.name, case_item.label);
                const bool is_default = std::ranges::find(default_indexes, static_cast<int>(i + 1)) != default_indexes.end();
                std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. [{}] {}\n", i + 1, is_default ? "x" : " ", case_display_name));
                if (!case_item.description.empty()) {
                    std::string case_desc = read_text_content(case_item.description);
                    std::cout << "\t   " << MAA_NS::utf8_to_crt(case_desc) << "\n";
                }
            }
            if (!default_indexes.empty()) {
                std::string default_hint = "\t(empty input keeps the default selection";
                if (allows_empty_selection) {
                    default_hint += "; 0 clears the selection";
                }
                default_hint += ")\n";
                std::cout << MAA_NS::utf8_to_crt(default_hint);
            }
            else if (allows_empty_selection) {
                std::cout << MAA_NS::utf8_to_crt("\t(empty input or 0 selects none)\n");
            }
            std::string constraint_text;
            if (opt.min_count) {
                constraint_text += std::format("at least {}", *opt.min_count);
            }
            if (opt.max_count) {
                if (!constraint_text.empty()) {
                    constraint_text += ", ";
                }
                constraint_text += std::format("at most {}", *opt.max_count);
            }
            if (!constraint_text.empty()) {
                std::cout << MAA_NS::utf8_to_crt(std::format("\tSelect {} item(s)\n", constraint_text));
            }
            std::cout << "\n";

            while (true) {
                auto indexes =
                    input_multi(opt.cases.size(), "Please input multiple", default_indexes, std::cin, std::cout, allows_empty_selection);
                if (!indexes) {
                    input_aborted_ = true;
                    return false;
                }

                config_opt.values.clear();
                std::unordered_set<int> selected_indexes;
                for (int idx : *indexes) {
                    if (idx < 1 || static_cast<size_t>(idx) > opt.cases.size()) {
                        LogError << "Invalid selection" << VAR(option_name) << VAR(idx);
                        return false;
                    }
                    if (!selected_indexes.insert(idx).second) {
                        continue;
                    }
                    config_opt.values.emplace_back(opt.cases[static_cast<size_t>(idx) - 1].name);
                }

                if (selection_count_valid(config_opt.values)) {
                    break;
                }
                std::cout << MAA_NS::utf8_to_crt("Invalid selection count, please retry.\n");
            }
        }

        for (const auto& val : config_opt.values) {
            auto it = std::ranges::find(opt.cases, val, std::mem_fn(&InterfaceData::Option::Case::name));
            if (it != opt.cases.end()) {
                selected_cases.push_back(&(*it));
            }
        }
    } break;

    case InterfaceData::Option::Type::Input: {
        std::cout << MAA_NS::utf8_to_crt(std::format("\n\n## Input option \"{}\" for \"{}\" ##\n\n", opt_display_name, task_display_name));
        if (!opt.description.empty()) {
            std::string desc_text = read_text_content(opt.description);
            std::cout << MAA_NS::utf8_to_crt(desc_text) << "\n\n";
        }

        for (const auto& input_def : opt.inputs) {
            if (auto_accept_default) {
                config_opt.inputs[input_def.name] = input_def.default_;
                continue;
            }

            std::string default_val = input_def.default_;
            if (current_config_opt) {
                if (auto value_iter = current_config_opt->inputs.find(input_def.name); value_iter != current_config_opt->inputs.end()) {
                    default_val = value_iter->second;
                }
            }
            std::string input_display_name = get_display_name(input_def.name, input_def.label);
            if (!input_def.description.empty()) {
                std::string input_desc = read_text_content(input_def.description);
                std::cout << MAA_NS::utf8_to_crt(input_desc) << "\n";
            }
            if (input_def.input_type == InterfaceData::Option::Input::InputType::File) {
                input_display_name += " (file path)";
            }
            else if (input_def.input_type == InterfaceData::Option::Input::InputType::Directory) {
                input_display_name += " (directory path)";
            }
            std::cout << MAA_NS::utf8_to_crt(std::format("{} [{}]: ", input_display_name, input_def.password ? "********" : default_val));

            auto read_input_value = [&]() -> std::optional<std::string> {
                if (input_def.password) {
                    auto hidden_input = read_hidden_line();
                    if (!hidden_input) {
                        input_aborted_ = true;
                        return std::nullopt;
                    }
                    return hidden_input;
                }

                auto plain_input = read_line();
                if (!plain_input) {
                    input_aborted_ = true;
                    return std::nullopt;
                }
                return plain_input;
            };

            auto buffer = read_input_value();
            if (!buffer) {
                return false;
            }

            std::string value = buffer->empty() ? default_val : *buffer;

            if (!input_def.verify.empty()) {
                if (auto pattern = MAA_NS::regex_valid(MAA_NS::to_u16(input_def.verify))) {
                    auto value_u16 = MAA_NS::to_u16(value);
                    while (!boost::regex_match(value_u16, *pattern)) {
                        std::string error_msg =
                            input_def.pattern_msg.empty() ? "Invalid input, please retry: " : input_def.pattern_msg + ": ";
                        std::cout << MAA_NS::utf8_to_crt(error_msg);
                        buffer = read_input_value();
                        if (!buffer) {
                            return false;
                        }
                        value = buffer->empty() ? default_val : *buffer;
                        value_u16 = MAA_NS::to_u16(value);
                    }
                }
            }

            config_opt.inputs[input_def.name] = value;
        }
        std::cout << "\n";
    } break;

    case InterfaceData::Option::Type::Hotkey: {
        const auto keycode_set = MaaPiCliHotkey::keycode_set(config_.interface_data(), config_.configuration());

        std::cout << MAA_NS::utf8_to_crt(
            std::format(
                "\n\n## Hotkey option \"{}\" for \"{}\" ##\n\n",
                MaaPiCliTerminal::sanitize(opt_display_name),
                MaaPiCliTerminal::sanitize(task_display_name)));
        if (!opt.description.empty()) {
            std::string desc_text = read_text_content(opt.description);
            std::cout << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(desc_text, true)) << "\n\n";
        }

        for (const auto& hotkey_def : opt.hotkeys) {
            if (auto_accept_default) {
                auto combo = MaaPiCliHotkey::parse(hotkey_def.default_, keycode_set);
                if (!combo) {
                    std::cout << "Cannot accept an invalid default hotkey for the selected controller.\n";
                    return false;
                }
                config_opt.hotkeys[hotkey_def.name] = combo->canonical;
                continue;
            }

            std::string initial_value = hotkey_def.default_;
            if (current_config_opt) {
                if (auto iter = current_config_opt->hotkeys.find(hotkey_def.name); iter != current_config_opt->hotkeys.end()) {
                    initial_value = iter->second;
                }
            }
            std::string hotkey_display_name = get_display_name(hotkey_def.name, hotkey_def.label);
            if (!hotkey_def.description.empty()) {
                std::string hotkey_desc = read_text_content(hotkey_def.description);
                std::cout << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(hotkey_desc, true)) << "\n";
            }
            std::cout << MAA_NS::utf8_to_crt(
                std::format(
                    "{} [{}] (e.g. Ctrl+Alt+F1, press Enter to keep): ",
                    MaaPiCliTerminal::sanitize(hotkey_display_name),
                    MaaPiCliTerminal::sanitize(initial_value)));

            auto buffer = read_line();
            if (!buffer) {
                input_aborted_ = true;
                return false;
            }

            std::string value = buffer->empty() ? initial_value : *buffer;

            // Normalize and validate the combo; retry until it resolves on the current platform.
            while (true) {
                if (auto parts = MaaPiCliHotkey::parse(value, keycode_set)) {
                    value = parts->canonical;
                    break;
                }
                std::cout << MAA_NS::utf8_to_crt(std::format("Invalid hotkey \"{}\", please retry: ", MaaPiCliTerminal::sanitize(value)));
                buffer = read_line();
                if (!buffer) {
                    input_aborted_ = true;
                    return false;
                }
                value = buffer->empty() ? initial_value : *buffer;
            }

            config_opt.hotkeys[hotkey_def.name] = value;
        }
        std::cout << "\n";
    } break;
    }

    std::vector<Configuration::Option> nested_options;
    for (const auto* sc : selected_cases) {
        for (const auto& sub_option_name : sc->option) {
            if (!process_option(sub_option_name, task_display_name, nested_options, auto_accept_default, current_options)) {
                return false;
            }
        }
    }

    config_options.emplace_back(std::move(config_opt));
    config_options.insert(
        config_options.end(),
        std::make_move_iterator(nested_options.begin()),
        std::make_move_iterator(nested_options.end()));

    return true;
}

bool Interactor::delete_task()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& all_config_tasks = config_.configuration().task;
    if (all_config_tasks.empty()) {
        LogError << "Task is empty";
        return false;
    }

    std::cout << "### Delete task ###\n\n";

    print_config_tasks();

    auto input_indexes = input_multi(all_config_tasks.size());
    if (!input_indexes) {
        input_aborted_ = true;
        return false;
    }

    std::unordered_set<size_t> indexes;
    for (int index : *input_indexes) {
        indexes.insert(static_cast<size_t>(index - 1));
    }

    std::vector<Configuration::Task> remaining_tasks;
    remaining_tasks.reserve(all_config_tasks.size());
    for (size_t i = 0; i < all_config_tasks.size(); ++i) {
        if (!indexes.contains(i)) {
            remaining_tasks.emplace_back(std::move(all_config_tasks[i]));
        }
    }
    all_config_tasks = std::move(remaining_tasks);

    return true;
}

bool Interactor::move_task()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& all_config_tasks = config_.configuration().task;
    if (all_config_tasks.empty()) {
        LogError << "Task is empty";
        return false;
    }

    std::cout << "### Move task ###\n\n";

    print_config_tasks(true);

    auto from = input(all_config_tasks.size(), "From");
    if (!from) {
        input_aborted_ = true;
        return false;
    }
    auto to = input(all_config_tasks.size(), "To");
    if (!to) {
        input_aborted_ = true;
        return false;
    }

    const size_t from_index = static_cast<size_t>(*from - 1);
    const size_t to_index = static_cast<size_t>(*to - 1);
    auto task = std::move(all_config_tasks[from_index]);
    all_config_tasks.erase(all_config_tasks.begin() + from_index);
    all_config_tasks.insert(all_config_tasks.begin() + to_index, std::move(task));

    return true;
}

bool Interactor::process_level_options(
    const std::vector<std::string>& option_names,
    std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& config_options,
    const std::string& level_label)
{
    if (option_names.empty()) {
        return true;
    }

    std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option> new_options;
    for (const auto& option_name : option_names) {
        if (!process_option(option_name, level_label, new_options)) {
            LogWarn << "Failed to process" << level_label << "option" << VAR(option_name);
            return false;
        }
    }

    config_options = std::move(new_options);
    return true;
}

void Interactor::edit_task()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& all_config_tasks = config_.configuration().task;
    if (all_config_tasks.empty()) {
        std::cout << "No tasks to edit.\n\n";
        return;
    }

    auto parse_choice = [](const std::string& line, int min, int max) -> std::optional<int> {
        if (line.empty()) {
            return std::nullopt;
        }
        int value = 0;
        const auto* first = line.data();
        const auto* last = first + line.size();
        auto [ptr, ec] = std::from_chars(first, last, value);
        if (ec != std::errc { } || ptr != last || value < min || value > max) {
            return std::nullopt;
        }
        return value;
    };

    // 子选项
    auto collect_children = [&](const std::vector<Configuration::Option>& options, const std::string& name) {
        std::unordered_set<std::string> children;
        std::vector<const InterfaceData::Option::Case*> selected_cases;
        if (select_runtime_option_cases(name, options, selected_cases)) {
            for (const auto* sc : selected_cases) {
                for (const auto& child : sc->option) {
                    children.insert(child);
                }
            }
        }
        return children;
    };

    // 选择任务
    while (true) {
        std::cout << "### Edit task ###\n\n";
        print_config_tasks(true);
        std::cout << "\t0. Back to main menu\n\n";

        auto task_line = read_line("Select task: ");
        if (!task_line) {
            input_aborted_ = true;
            return;
        }

        if (task_line->empty() || *task_line == "0") {
            return; // 回到主菜单
        }

        auto task_num = parse_choice(*task_line, 1, static_cast<int>(all_config_tasks.size()));
        if (!task_num) {
            std::cout << "Invalid input.\n\n";
            continue;
        }

        auto& config_task = all_config_tasks[static_cast<size_t>(*task_num - 1)];

        // 从 interface 里查任务定义
        auto data_task_iter = std::ranges::find(config_.interface_data().task, config_task.name, std::mem_fn(&InterfaceData::Task::name));

        std::string task_display = config_task.name;
        std::string task_desc;
        if (data_task_iter != config_.interface_data().task.end()) {
            task_display = get_display_name(data_task_iter->name, data_task_iter->label);
            if (!data_task_iter->description.empty()) {
                task_desc = read_text_content(data_task_iter->description);
            }
        }

        std::cout << "\n### Task: " << MAA_NS::utf8_to_crt(task_display) << " ###\n\n";
        if (!task_desc.empty()) {
            std::cout << MAA_NS::utf8_to_crt(task_desc) << "\n\n";
        }

        // 补全当前活动分支中缺失的选项，同时保留已有配置。
        if (data_task_iter != config_.interface_data().task.end() && !data_task_iter->option.empty()) {
            auto completed_options = config_task.option;
            if (!ensure_declared_option_tree(data_task_iter->option, task_display, completed_options, /*auto_accept_default=*/false)) {
                if (input_aborted_) {
                    return;
                }
                std::cout << "Failed to configure task options.\n\n";
                continue;
            }
            config_task.option = std::move(completed_options);
        }
        else if (config_task.option.empty()) {
            std::cout << "This task has no options.\n\n";
            continue; // 回到任务选择
        }

        // 选择选项
        while (true) {
            std::cout << "Options:\n\n";

            // 栈追踪当前遍历路径,计算每个选项的缩进深度
            std::vector<std::unordered_set<std::string>> level_stack;

            for (size_t i = 0; i < config_task.option.size(); ++i) {
                const auto& opt = config_task.option[i];

                // 弹出不再属于当前路径的层级
                while (!level_stack.empty() && !level_stack.back().contains(opt.name)) {
                    level_stack.pop_back();
                }

                const int depth = static_cast<int>(level_stack.size());
                const std::string indent(static_cast<size_t>(depth), '-');

                std::string val_str;
                if (!opt.value.empty()) {
                    val_str = opt.value;
                }
                else if (!opt.values.empty()) {
                    val_str = "[";
                    for (size_t j = 0; j < opt.values.size(); ++j) {
                        if (j > 0) {
                            val_str += ", ";
                        }
                        val_str += opt.values[j];
                    }
                    val_str += "]";
                }
                else if (!opt.inputs.empty()) {
                    val_str = "{";
                    bool first = true;
                    for (const auto& [k, v] : opt.inputs) {
                        if (!first) {
                            val_str += ", ";
                        }
                        val_str += k;
                        val_str += "=";
                        val_str += display_input_value(opt.name, k, v);
                        first = false;
                    }
                    val_str += "}";
                }
                else if (!opt.hotkeys.empty()) {
                    val_str = "{";
                    for (const auto& [key, value] : opt.hotkeys) {
                        if (val_str.size() > 1) {
                            val_str += ", ";
                        }
                        val_str += MaaPiCliTerminal::sanitize(key) + "=" + MaaPiCliTerminal::sanitize(value);
                    }
                    val_str += "}";
                }
                else {
                    val_str = "(empty)";
                }

                std::cout << MAA_NS::utf8_to_crt(std::format("{}{}. {} = {}\n", indent, i + 1, opt.name, val_str));

                // 把该选项的子选项集合压栈,供后续选项判断深度
                auto children = collect_children(config_task.option, opt.name);
                if (!children.empty()) {
                    level_stack.push_back(std::move(children));
                }
            }

            std::cout << "0. Back to task selection\n\n";

            auto opt_line = read_line("Select option: ");
            if (!opt_line) {
                input_aborted_ = true;
                return;
            }

            if (opt_line->empty() || *opt_line == "0") {
                break; // 回到任务选择
            }

            auto opt_num = parse_choice(*opt_line, 1, static_cast<int>(config_task.option.size()));
            if (!opt_num) {
                std::cout << "Invalid input.\n\n";
                continue;
            }

            const size_t oi = static_cast<size_t>(*opt_num - 1);
            const std::string edited_name = config_task.option[oi].name;

            // 定位旧子树范围 [subtree_begin, subtree_end)
            auto subtree_begin = config_task.option.begin() + static_cast<std::ptrdiff_t>(oi);
            auto subtree_end = std::next(subtree_begin);

            // active_names 保存当前已确认属于子树的选项名
            std::unordered_set<std::string> active_names;
            auto collect_child_names = [&](const std::string& name) {
                std::vector<const InterfaceData::Option::Case*> selected_cases;
                if (!select_runtime_option_cases(name, config_task.option, selected_cases)) {
                    return;
                }
                for (const auto* sc : selected_cases) {
                    for (const auto& child : sc->option) {
                        active_names.insert(child);
                    }
                }
            };

            collect_child_names(edited_name);
            while (subtree_end != config_task.option.end() && active_names.contains(subtree_end->name)) {
                collect_child_names(subtree_end->name);
                ++subtree_end;
            }

            std::vector<Configuration::Option> current_subtree(subtree_begin, subtree_end);
            std::vector<Configuration::Option> edited_result;
            bool ok = process_option(edited_name, task_display, edited_result, /*auto_accept_default=*/false, &current_subtree);

            if (!ok) {
                LogError << "Failed to edit option" << VAR(edited_name);
                std::cout << "Failed to edit option.\n\n";
                continue; // 留在这个任务的选项列表
            }

            // 写回 config_task.option[oi]，并整体替换旧子树
            auto new_iter = std::ranges::find_if(edited_result, [&](const auto& o) { return o.name == edited_name; });

            if (new_iter == edited_result.end()) {
                LogError << "Edited option not produced" << VAR(edited_name);
                continue;
            }

            config_task.option.erase(subtree_begin, subtree_end);
            config_task.option.insert(
                config_task.option.begin() + static_cast<std::ptrdiff_t>(oi),
                std::make_move_iterator(edited_result.begin()),
                std::make_move_iterator(edited_result.end()));

            std::cout << "Option \"" << MAA_NS::utf8_to_crt(edited_name) << "\" updated.\n\n";
        }
    }
}

void Interactor::print_config_tasks(bool with_index) const
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& all_config_tasks = config_.configuration().task;
    const auto& groups = config_.interface_data().group;

    auto print_task_options = [&](const Configuration::Task& task) {
        for (const auto& opt : task.option) {
            if (!opt.value.empty()) {
                std::cout << "\t\t- " << MAA_NS::utf8_to_crt(opt.name) << ": " << MAA_NS::utf8_to_crt(opt.value) << "\n";
            }
            else if (!opt.values.empty()) {
                std::cout << "\t\t- " << MAA_NS::utf8_to_crt(opt.name) << ": [";
                for (size_t j = 0; j < opt.values.size(); ++j) {
                    if (j > 0) {
                        std::cout << ", ";
                    }
                    std::cout << MAA_NS::utf8_to_crt(opt.values[j]);
                }
                std::cout << "]\n";
            }
            else if (!opt.inputs.empty()) {
                std::cout << "\t\t- " << MAA_NS::utf8_to_crt(opt.name) << ":\n";
                for (const auto& [key, val] : opt.inputs) {
                    std::cout << "\t\t\t" << MAA_NS::utf8_to_crt(key) << ": "
                              << MAA_NS::utf8_to_crt(display_input_value(opt.name, key, val)) << "\n";
                }
            }
            else if (!opt.hotkeys.empty()) {
                std::cout << "\t\t- " << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(opt.name)) << ":\n";
                for (const auto& [key, val] : opt.hotkeys) {
                    std::cout << "\t\t\t" << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(key)) << ": "
                              << MAA_NS::utf8_to_crt(MaaPiCliTerminal::sanitize(val)) << "\n";
                }
            }
        }
    };

    // v2.4.0: display tasks grouped if groups are defined
    if (!groups.empty() && !with_index) {
        std::unordered_set<std::string> printed_tasks;

        for (const auto& grp : groups) {
            std::string grp_display = get_display_name(grp.name, grp.label);
            bool has_task_in_group = false;
            for (const auto& cfg_task : all_config_tasks) {
                auto data_it = std::ranges::find(config_.interface_data().task, cfg_task.name, std::mem_fn(&InterfaceData::Task::name));
                if (data_it == config_.interface_data().task.end()) {
                    continue;
                }
                if (std::ranges::find(data_it->group, grp.name) == data_it->group.end()) {
                    continue;
                }
                has_task_in_group = true;
                break;
            }
            if (!has_task_in_group) {
                continue;
            }

            std::cout << "  [" << MAA_NS::utf8_to_crt(grp_display) << "]\n";
            for (const auto& cfg_task : all_config_tasks) {
                auto data_it = std::ranges::find(config_.interface_data().task, cfg_task.name, std::mem_fn(&InterfaceData::Task::name));
                if (data_it == config_.interface_data().task.end()) {
                    continue;
                }
                if (std::ranges::find(data_it->group, grp.name) == data_it->group.end()) {
                    continue;
                }
                std::cout << MAA_NS::utf8_to_crt(std::format("\t- {}\n", cfg_task.name));
                print_task_options(cfg_task);
                printed_tasks.insert(cfg_task.name);
            }
        }

        bool has_ungrouped = false;
        for (const auto& cfg_task : all_config_tasks) {
            if (printed_tasks.contains(cfg_task.name)) {
                continue;
            }
            if (!has_ungrouped) {
                std::cout << "  [Other]\n";
                has_ungrouped = true;
            }
            std::cout << MAA_NS::utf8_to_crt(std::format("\t- {}\n", cfg_task.name));
            print_task_options(cfg_task);
        }
    }
    else {
        for (size_t i = 0; i < all_config_tasks.size(); ++i) {
            const auto& task = all_config_tasks[i];
            if (with_index) {
                std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n", i + 1, task.name));
            }
            else {
                std::cout << MAA_NS::utf8_to_crt(std::format("\t- {}\n", task.name));
            }
            print_task_options(task);
        }
    }
    std::cout << "\n";
}

bool Interactor::check_validity()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::HarmonyOS) {
        const auto& device = config_.configuration().harmonyos;
        return device.valid() || select_harmonyos();
    }

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::Win32 && !config_.configuration().win32.hwnd) {
        auto& name = config_.configuration().controller.name;
        auto controller_iter = std::ranges::find(config_.interface_data().controller, name, std::mem_fn(&InterfaceData::Controller::name));

        if (controller_iter == config_.interface_data().controller.end()) {
            LogError << "Contorller not found" << VAR(name);
            return false;
        }

        return select_win32_hwnd(controller_iter->win32);
    }

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::MacOS) {
#if !defined(__APPLE__)
        LogError << "MacOS controller is only supported on macOS";
        return false;
#endif
    }

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::Linux) {
        if (!kLinuxSupported) {
            LogError << "Linux controller is only available on Linux";
            return false;
        }

        const auto* controller = find_current_controller();
        if (!controller) {
            LogError << "Controller not found" << VAR(config_.configuration().controller.name);
            return false;
        }

        const auto& lnx = config_.configuration().lnx;
        const auto& controller_lnx = controller->lnx;
        const std::string input = normalize_linux_input_method(controller_lnx.input);
        const bool weston = controller_lnx.screencap == "Weston";
        const bool needs_wlr_socket =
            weston ? lnx.weston_socket_path.empty()
                   : lnx.wlr_socket_path.empty() && controller_lnx.wlr_socket_path.empty() && needs_wayland_socket(controller_lnx);
        const bool needs_eis_socket = lnx.eis_socket_path.empty() && input == "Libei";
        const bool needs_uinput_dimensions = input == "UInput" && (lnx.uinput_screen_width <= 0 || lnx.uinput_screen_height <= 0);
        if (needs_wlr_socket || needs_eis_socket || needs_uinput_dimensions) {
            if (!select_linux(controller_lnx)) {
                return false;
            }

            const bool wlr_socket_missing = needs_wlr_socket && (weston ? lnx.weston_socket_path : lnx.wlr_socket_path).empty();
            const bool eis_socket_missing = needs_eis_socket && lnx.eis_socket_path.empty();
            const bool uinput_dimensions_missing =
                needs_uinput_dimensions && (lnx.uinput_screen_width <= 0 || lnx.uinput_screen_height <= 0);
            if (wlr_socket_missing || eis_socket_missing || uinput_dimensions_missing) {
                LogError << "Required Linux controller value is missing";
                return false;
            }
        }
    }

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::PlayCover) {
        if (!kPlayCoverSupported) {
            LogError << "PlayCover controller is only available on macOS";
            return false;
        }

        auto& pc = config_.configuration().playcover;
        if (pc.address.empty()) {
            auto& name = config_.configuration().controller.name;
            auto controller_iter =
                std::ranges::find(config_.interface_data().controller, name, std::mem_fn(&InterfaceData::Controller::name));

            if (controller_iter != config_.interface_data().controller.end()) {
                select_playcover(controller_iter->playcover);
            }
        }

        if (pc.address.empty()) {
            LogError << "PlayCover address is empty";
            return false;
        }
    }

    if (config_.configuration().controller.type == InterfaceData::Controller::Type::Gamepad) {
        if (!kGamepadSupported) {
            LogError << "Gamepad controller is only available on Windows";
            return false;
        }

        const auto* controller = find_current_controller();
        if (controller && !config_.configuration().gamepad.hwnd
            && (!controller->gamepad.class_regex.empty() || !controller->gamepad.window_regex.empty())) {
            return select_gamepad(controller->gamepad);
        }
    }

    return true;
}

bool Interactor::check_macos_window()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto* controller = find_current_controller();
    if (!controller) {
        return false;
    }
    auto& mac = config_.configuration().macos;
    const auto title_regex = MAA_NS::regex_valid(MAA_NS::to_u16(controller->macos.title_regex));
    if (!title_regex) {
        return false;
    }
    if (mac.window_id != 0) {
        auto list_handle = MaaToolkitDesktopWindowListCreate();
        OnScopeLeave([&]() { MaaToolkitDesktopWindowListDestroy(list_handle); });

        MaaToolkitDesktopWindowFindAll(list_handle);

        for (MaaSize i = 0; i < MaaToolkitDesktopWindowListSize(list_handle); ++i) {
            auto window = MaaToolkitDesktopWindowListAt(list_handle, i);
            if (reinterpret_cast<uintptr_t>(MaaToolkitDesktopWindowGetHandle(window)) == mac.window_id) {
                const std::string title = MaaToolkitDesktopWindowGetWindowName(window);
                if (boost::regex_search(MAA_NS::to_u16(title), *title_regex)) {
                    mac.title = title;
                    return true;
                }
            }
        }
    }
    return select_macos(controller->macos) && mac.window_id != 0;
}

bool Interactor::ensure_runtime_options()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& config = config_.configuration();

    auto cleanup_runtime_options = [&](std::vector<Configuration::Option>& config_options,
                                       const std::vector<std::string>& option_names,
                                       const std::string& level_label) {
        std::unordered_set<std::string> active_options;

        auto option_is_applicable = [&](const InterfaceData::Option& data_option) {
            if (!data_option.controller.empty()
                && std::ranges::find(data_option.controller, config.controller.name) == data_option.controller.end()) {
                return false;
            }
            if (!data_option.resource.empty() && std::ranges::find(data_option.resource, config.resource) == data_option.resource.end()) {
                return false;
            }
            return true;
        };

        std::function<bool(const std::string&)> collect_active_options = [&](const std::string& option_name) {
            auto data_option_iter = config_.interface_data().option.find(option_name);
            if (data_option_iter == config_.interface_data().option.end()) {
                return true;
            }

            const auto& data_option = data_option_iter->second;
            if (!option_is_applicable(data_option)) {
                return true;
            }

            if (!active_options.insert(option_name).second) {
                return true;
            }

            auto config_option_iter =
                std::ranges::find_if(config_options, [&](const auto& config_option) { return config_option.name == option_name; });
            if (config_option_iter == config_options.end()) {
                return true;
            }

            std::vector<const InterfaceData::Option::Case*> selected_cases;
            if (!select_runtime_option_cases(option_name, config_options, selected_cases)) {
                LogWarn << "Invalid runtime option found, deferring recreation" << VAR(level_label) << VAR(option_name);
                return true;
            }

            for (const auto* selected_case : selected_cases) {
                for (const auto& child_option : selected_case->option) {
                    if (!collect_active_options(child_option)) {
                        return false;
                    }
                }
            }

            return true;
        };

        for (const auto& option_name : option_names) {
            if (!collect_active_options(option_name)) {
                return false;
            }
        }

        for (auto iter = config_options.begin(); iter != config_options.end();) {
            if (!active_options.contains(iter->name)) {
                LogWarn << "Inactive runtime option found, removing it" << VAR(level_label) << VAR(iter->name);
                iter = config_options.erase(iter);
                continue;
            }

            ++iter;
        }

        return true;
    };

    if (!cleanup_runtime_options(config.global_option, config_.interface_data().global_option, "Global")) {
        return false;
    }

    if (!ensure_declared_option_tree(
            config_.interface_data().global_option,
            "Global",
            config.global_option,
            /*auto_accept_default=*/true)) {
        return false;
    }

    const auto resource_iter =
        std::ranges::find(config_.interface_data().resource, config.resource, std::mem_fn(&InterfaceData::Resource::name));
    if (resource_iter != config_.interface_data().resource.end()) {
        if (!cleanup_runtime_options(config.resource_option, resource_iter->option, "Resource")) {
            return false;
        }
        if (!ensure_declared_option_tree(resource_iter->option, "Resource", config.resource_option, /*auto_accept_default=*/true)) {
            return false;
        }
    }

    const auto controller_iter =
        std::ranges::find(config_.interface_data().controller, config.controller.name, std::mem_fn(&InterfaceData::Controller::name));
    if (controller_iter != config_.interface_data().controller.end()) {
        if (!cleanup_runtime_options(config.controller_option, controller_iter->option, "Controller")) {
            return false;
        }
        if (!ensure_declared_option_tree(controller_iter->option, "Controller", config.controller_option, /*auto_accept_default=*/true)) {
            return false;
        }
    }

    return true;
}

bool Interactor::select_runtime_option_cases(
    const std::string& option_name,
    const std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& config_options,
    std::vector<const MAA_PROJECT_INTERFACE_NS::InterfaceData::Option::Case*>& selected_cases) const
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto data_option_iter = config_.interface_data().option.find(option_name);
    if (data_option_iter == config_.interface_data().option.end()) {
        LogError << "Option not found" << VAR(option_name);
        return false;
    }

    const auto& data_option = data_option_iter->second;
    if (!data_option.controller.empty()
        && std::ranges::find(data_option.controller, config_.configuration().controller.name) == data_option.controller.end()) {
        return true;
    }
    if (!data_option.resource.empty()
        && std::ranges::find(data_option.resource, config_.configuration().resource) == data_option.resource.end()) {
        return true;
    }

    auto config_option_iter =
        std::ranges::find_if(config_options, [&](const auto& config_option) { return config_option.name == option_name; });
    if (config_option_iter == config_options.end()) {
        return false;
    }

    switch (data_option.type) {
    case InterfaceData::Option::Type::Select:
    case InterfaceData::Option::Type::Switch: {
        auto case_iter =
            std::ranges::find_if(data_option.cases, [&](const auto& data_case) { return data_case.name == config_option_iter->value; });
        if (case_iter == data_option.cases.end()) {
            LogError << "Option case not found" << VAR(option_name) << VAR(config_option_iter->value);
            return false;
        }
        selected_cases.emplace_back(&*case_iter);
    } break;

    case InterfaceData::Option::Type::Checkbox: {
        for (const auto& value : config_option_iter->values) {
            auto case_iter = std::ranges::find_if(data_option.cases, [&](const auto& data_case) { return data_case.name == value; });
            if (case_iter == data_option.cases.end()) {
                LogError << "Option case not found" << VAR(option_name) << VAR(value);
                return false;
            }
            selected_cases.emplace_back(&*case_iter);
        }

        const auto selection_count = selected_cases.size();
        if ((!data_option.min_count || selection_count >= *data_option.min_count)
            && (!data_option.max_count || selection_count <= *data_option.max_count)) {
            break;
        }

        LogError << "Option selection count is invalid" << VAR(option_name) << VAR(selection_count);
        return false;
    } break;

    case InterfaceData::Option::Type::Input:
    case InterfaceData::Option::Type::Hotkey:
        break;
    }

    return true;
}

bool Interactor::ensure_declared_option_tree(
    const std::vector<std::string>& option_names,
    const std::string& context_display_name,
    std::vector<MAA_PROJECT_INTERFACE_NS::Configuration::Option>& config_options,
    bool auto_accept_default)
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto existing_options = config_options;
    std::vector<Configuration::Option> completed_options;

    std::function<bool(const std::string&)> ensure_option = [&](const std::string& option_name) -> bool {
        auto data_option_iter = config_.interface_data().option.find(option_name);
        if (data_option_iter == config_.interface_data().option.end()) {
            LogError << "Option not found" << VAR(option_name);
            return false;
        }
        const auto& data_option = data_option_iter->second;
        if (!data_option.controller.empty()
            && std::ranges::find(data_option.controller, config_.configuration().controller.name) == data_option.controller.end()) {
            return true;
        }
        if (!data_option.resource.empty()
            && std::ranges::find(data_option.resource, config_.configuration().resource) == data_option.resource.end()) {
            return true;
        }

        auto existing_option_iter =
            std::ranges::find_if(existing_options, [&](const auto& config_option) { return config_option.name == option_name; });
        if (existing_option_iter == existing_options.end()) {
            // Interface changes may add a required option; automatic completion must not interrupt runtime setup.
            return process_option(option_name, context_display_name, completed_options, auto_accept_default);
        }

        if (data_option.type == InterfaceData::Option::Type::Input) {
            for (const auto& input_def : data_option.inputs) {
                if (!existing_option_iter->inputs.contains(input_def.name)) {
                    existing_option_iter->inputs.emplace(input_def.name, input_def.default_);
                }
            }
        }
        else if (data_option.type == InterfaceData::Option::Type::Hotkey) {
            for (const auto& hotkey_def : data_option.hotkeys) {
                if (!existing_option_iter->hotkeys.contains(hotkey_def.name)) {
                    existing_option_iter->hotkeys.emplace(hotkey_def.name, hotkey_def.default_);
                }
            }
            if (auto_accept_default
                && !MaaPiCliHotkey::normalize_hotkeys(
                    data_option,
                    *existing_option_iter,
                    MaaPiCliHotkey::keycode_set(config_.interface_data(), config_.configuration()))) {
                LogError << "Invalid configured hotkey" << VAR(option_name);
                std::cout << "Cannot use the saved hotkey for the selected controller. Reconfigure the option before running tasks.\n";
                return false;
            }
        }

        std::vector<const InterfaceData::Option::Case*> selected_cases;
        if (!select_runtime_option_cases(option_name, existing_options, selected_cases)) {
            LogWarn << "Invalid runtime option found, recreating it" << VAR(context_display_name) << VAR(option_name);
            existing_options.erase(existing_option_iter);
            return process_option(option_name, context_display_name, completed_options, auto_accept_default);
        }

        completed_options.push_back(*existing_option_iter);
        for (const auto* selected_case : selected_cases) {
            for (const auto& active_option : selected_case->option) {
                if (!ensure_option(active_option)) {
                    return false;
                }
            }
        }

        return true;
    };

    for (const auto& option_name : option_names) {
        if (!ensure_option(option_name)) {
            return false;
        }
    }

    config_options = std::move(completed_options);
    return true;
}

bool Interactor::ensure_task_options()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    auto& config = config_.configuration();

    for (auto& config_task : config.task) {
        const auto data_task_iter =
            std::ranges::find(config_.interface_data().task, config_task.name, std::mem_fn(&InterfaceData::Task::name));
        if (data_task_iter == config_.interface_data().task.end()) {
            continue;
        }
        if (!data_task_iter->controller.empty()
            && std::ranges::find(data_task_iter->controller, config.controller.name) == data_task_iter->controller.end()) {
            continue;
        }
        if (!data_task_iter->resource.empty()
            && std::ranges::find(data_task_iter->resource, config.resource) == data_task_iter->resource.end()) {
            continue;
        }

        const std::string task_display_name = get_display_name(data_task_iter->name, data_task_iter->label);
        if (!ensure_declared_option_tree(data_task_iter->option, task_display_name, config_task.option, /*auto_accept_default=*/true)) {
            return false;
        }
    }

    return true;
}

bool Interactor::ensure_pretask_options()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& current_resource = config_.configuration().resource;
    const auto& current_controller = config_.configuration().controller.name;

    for (const auto& data_pretask : Parser::flatten_pretask(config_.interface_data().pretask)) {
        if (!data_pretask.resource.empty() && std::ranges::find(data_pretask.resource, current_resource) == data_pretask.resource.end()) {
            continue;
        }
        if (!data_pretask.controller.empty()
            && std::ranges::find(data_pretask.controller, current_controller) == data_pretask.controller.end()) {
            continue;
        }
        const std::string identifier = data_pretask.name.empty() ? data_pretask.exec : data_pretask.name;
        if (config_.configuration().enabled_pretask
            && std::ranges::find(*config_.configuration().enabled_pretask, identifier) == config_.configuration().enabled_pretask->end()) {
            continue;
        }
        if (data_pretask.option.empty()) {
            continue;
        }

        const std::string display_name = get_display_name(identifier, data_pretask.label);
        auto& config_pretasks = config_.configuration().pretask;
        auto config_pretask_iter =
            std::ranges::find_if(config_pretasks, [&](const auto& config_pretask) { return config_pretask.name == identifier; });

        if (config_pretask_iter == config_pretasks.end()) {
            Configuration::Pretask config_pretask;
            config_pretask.name = identifier;
            if (!ensure_declared_option_tree(data_pretask.option, display_name, config_pretask.option, /*auto_accept_default=*/true)) {
                return false;
            }
            config_pretasks.emplace_back(std::move(config_pretask));
            continue;
        }

        if (!ensure_declared_option_tree(data_pretask.option, display_name, config_pretask_iter->option, /*auto_accept_default=*/true)) {
            return false;
        }
    }

    return true;
}

bool Interactor::save_config()
{
    if (config_.save(user_path_)) {
        return true;
    }

    LogError << "Failed to save configuration" << VAR(user_path_);
    std::cout << "\nFailed to save configuration.\n\n";
    return false;
}

bool Interactor::mpause()
{
    auto line = read_line("\nPress Enter to continue...");
    if (!line) {
        input_aborted_ = true;
        return false;
    }
    return true;
}

std::vector<const MAA_PROJECT_INTERFACE_NS::InterfaceData::Preset*> Interactor::applicable_presets() const
{
    std::vector<const MAA_PROJECT_INTERFACE_NS::InterfaceData::Preset*> presets;
    const auto& controller = config_.configuration().controller.name;
    for (const auto& preset : config_.interface_data().preset) {
        if (preset.controller.empty() || std::ranges::find(preset.controller, controller) != preset.controller.end()) {
            presets.emplace_back(&preset);
        }
    }
    return presets;
}

bool Interactor::apply_preset()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto presets = applicable_presets();
    if (presets.empty()) {
        std::cout << "No presets available.\n\n";
        return false;
    }

    std::cout << "### Apply preset ###\n\n";
    for (size_t i = 0; i < presets.size(); ++i) {
        const auto& p = *presets[i];
        std::string display_name = get_display_name(p.name, p.label);
        std::cout << MAA_NS::utf8_to_crt(std::format("\t{}. {}\n", i + 1, display_name));
        if (!p.description.empty()) {
            std::string desc_text = read_text_content(p.description);
            std::cout << "\t   " << MAA_NS::utf8_to_crt(desc_text) << "\n";
        }
    }
    std::cout << "\n";

    auto selected = input(presets.size());
    if (!selected) {
        input_aborted_ = true;
        return false;
    }
    const auto& preset = *presets.at(static_cast<size_t>(*selected - 1));

    std::optional<std::vector<std::string>> preset_enabled_pretasks;
    std::vector<Configuration::Pretask> preset_pretask_config;
    if (preset.pretask) {
        const auto declared_pretasks = Parser::flatten_pretask(config_.interface_data().pretask);
        preset_enabled_pretasks.emplace();
        std::unordered_set<std::string> seen_pretasks;
        for (const auto& preset_pretask : *preset.pretask) {
            if (!seen_pretasks.emplace(preset_pretask.name).second) {
                LogError << "Duplicate pretask in preset" << VAR(preset_pretask.name);
                std::cout << "Failed to apply preset: duplicate pretask \"" << MAA_NS::utf8_to_crt(preset_pretask.name) << "\".\n\n";
                return false;
            }
            auto declared = std::ranges::find_if(declared_pretasks, [&](const auto& item) {
                return (item.name.empty() ? item.exec : item.name) == preset_pretask.name;
            });
            if (declared == declared_pretasks.end()) {
                LogError << "Preset references unknown pretask" << VAR(preset_pretask.name);
                std::cout << "Failed to apply preset: unknown pretask \"" << MAA_NS::utf8_to_crt(preset_pretask.name) << "\".\n\n";
                return false;
            }
            if ((!declared->resource.empty()
                 && std::ranges::find(declared->resource, config_.configuration().resource) == declared->resource.end())
                || (!declared->controller.empty()
                    && std::ranges::find(declared->controller, config_.configuration().controller.name) == declared->controller.end())) {
                continue;
            }
            if (!preset_pretask.enabled) {
                continue;
            }

            Configuration::Pretask item;
            item.name = preset_pretask.name;
            for (const auto& [option_name, option_value] : preset_pretask.option) {
                auto definition = config_.interface_data().option.find(option_name);
                if (definition == config_.interface_data().option.end()) {
                    LogError << "Preset pretask references unknown option" << VAR(preset_pretask.name) << VAR(option_name);
                    std::cout << "Failed to apply preset: unknown option \"" << MAA_NS::utf8_to_crt(option_name) << "\".\n\n";
                    return false;
                }
                const auto& data_option = definition->second;
                if ((!data_option.resource.empty()
                     && std::ranges::find(data_option.resource, config_.configuration().resource) == data_option.resource.end())
                    || (!data_option.controller.empty()
                        && std::ranges::find(data_option.controller, config_.configuration().controller.name)
                               == data_option.controller.end())) {
                    LogError << "Preset pretask references inapplicable option" << VAR(preset_pretask.name) << VAR(option_name);
                    std::cout << "Failed to apply preset: option \"" << MAA_NS::utf8_to_crt(option_name)
                              << "\" is unavailable for the selected resource or controller.\n\n";
                    return false;
                }
                Configuration::Option option;
                option.name = option_name;
                switch (definition->second.type) {
                case InterfaceData::Option::Type::Select:
                case InterfaceData::Option::Type::Switch:
                    if (!option_value.is_string()
                        || std::ranges::none_of(data_option.cases, [&](const auto& c) { return c.name == option_value.as_string(); })) {
                        LogError << "Invalid preset option value" << VAR(preset_pretask.name) << VAR(option_name);
                        std::cout << "Failed to apply preset: invalid value for option \"" << MAA_NS::utf8_to_crt(option_name) << "\".\n\n";
                        return false;
                    }
                    option.value = option_value.as_string();
                    break;
                case InterfaceData::Option::Type::Checkbox:
                    if (!option_value.is_array()) {
                        LogError << "Invalid preset checkbox value" << VAR(preset_pretask.name) << VAR(option_name);
                        return false;
                    }
                    {
                        std::unordered_set<std::string> selected_values;
                        for (const auto& value : option_value.as_array()) {
                            if (!value.is_string()
                                || std::ranges::none_of(data_option.cases, [&](const auto& c) { return c.name == value.as_string(); })) {
                                LogError << "Invalid preset checkbox case" << VAR(preset_pretask.name) << VAR(option_name);
                                return false;
                            }
                            if (!selected_values.emplace(value.as_string()).second) {
                                LogError << "Duplicate preset checkbox case" << VAR(preset_pretask.name) << VAR(option_name);
                                return false;
                            }
                            option.values.emplace_back(value.as_string());
                        }
                        if ((data_option.min_count && option.values.size() < *data_option.min_count)
                            || (data_option.max_count && option.values.size() > *data_option.max_count)) {
                            LogError << "Invalid preset checkbox count" << VAR(preset_pretask.name) << VAR(option_name);
                            return false;
                        }
                    }
                    break;
                case InterfaceData::Option::Type::Input:
                    if (!option_value.is_object()) {
                        LogError << "Invalid preset input value" << VAR(preset_pretask.name) << VAR(option_name);
                        return false;
                    }
                    for (const auto& [key, value] : option_value.as_object()) {
                        auto input = std::ranges::find(data_option.inputs, key, &InterfaceData::Option::Input::name);
                        if (input == data_option.inputs.end() || input->password || !value.is_string()) {
                            LogError << "Invalid or secret preset input" << VAR(preset_pretask.name) << VAR(option_name) << VAR(key);
                            return false;
                        }
                        if (!input->verify.empty()) {
                            if (auto pattern = MAA_NS::regex_valid(MAA_NS::to_u16(input->verify))) {
                                if (!boost::regex_match(MAA_NS::to_u16(value.as_string()), *pattern)) {
                                    LogError << "Preset input does not match its validation pattern" << VAR(preset_pretask.name)
                                             << VAR(option_name) << VAR(key);
                                    return false;
                                }
                            }
                        }
                        option.inputs.emplace(key, value.as_string());
                    }
                    break;
                case InterfaceData::Option::Type::Hotkey:
                    if (!option_value.is_object()) {
                        LogError << "Invalid preset hotkey value" << VAR(preset_pretask.name) << VAR(option_name);
                        return false;
                    }
                    for (const auto& [key, value] : option_value.as_object()) {
                        auto hotkey = std::ranges::find(data_option.hotkeys, key, &InterfaceData::Option::Hotkey::name);
                        if (hotkey == data_option.hotkeys.end() || !value.is_string()) {
                            LogError << "Invalid preset hotkey" << VAR(preset_pretask.name) << VAR(option_name) << VAR(key);
                            return false;
                        }
                        option.hotkeys.emplace(key, value.as_string());
                    }
                    if (!MaaPiCliHotkey::normalize_hotkeys(
                            data_option,
                            option,
                            MaaPiCliHotkey::keycode_set(config_.interface_data(), config_.configuration()))) {
                        LogError << "Invalid preset hotkey combo" << VAR(preset_pretask.name) << VAR(option_name);
                        return false;
                    }
                    break;
                }
                item.option.emplace_back(std::move(option));
            }

            if (!ensure_declared_option_tree(declared->option, get_display_name(item.name, declared->label), item.option, true)) {
                return false;
            }
            for (const auto& [option_name, _] : preset_pretask.option) {
                if (std::ranges::none_of(item.option, [&](const auto& option) { return option.name == option_name; })) {
                    LogError << "Preset pretask option is inactive or unavailable" << VAR(preset_pretask.name) << VAR(option_name);
                    std::cout << "Failed to apply preset: option \"" << MAA_NS::utf8_to_crt(option_name)
                              << "\" is inactive or unavailable.\n\n";
                    return false;
                }
            }
            preset_enabled_pretasks->emplace_back(item.name);
            preset_pretask_config.emplace_back(std::move(item));
        }
    }

    std::vector<Configuration::Task> preset_tasks;
    for (const auto& preset_task : preset.task) {
        if (!preset_task.enabled) {
            continue;
        }

        auto data_iter = std::ranges::find(config_.interface_data().task, preset_task.name, std::mem_fn(&InterfaceData::Task::name));
        if (data_iter == config_.interface_data().task.end()) {
            LogWarn << "Preset references unknown task" << VAR(preset_task.name);
            continue;
        }

        Configuration::Task config_task;
        config_task.name = preset_task.name;

        if (preset_task.option.empty() && !data_iter->option.empty()) {
            std::string preset_task_display = get_display_name(data_iter->name, data_iter->label);
            for (const auto& option_name : data_iter->option) {
                if (!process_option(option_name, preset_task_display, config_task.option, /*auto_accept_default=*/true)) {
                    LogError << "Failed to process option for preset task" << VAR(preset_task.name) << VAR(option_name);
                    std::cout << "Failed to apply preset: cannot configure option \"" << MAA_NS::utf8_to_crt(option_name)
                              << "\" for task \"" << MAA_NS::utf8_to_crt(preset_task.name) << "\".\n"
                              << "Preset application aborted; existing configuration is unchanged.\n\n";
                    return false;
                }
            }
        }

        for (const auto& [opt_name, opt_value] : preset_task.option) {
            auto opt_iter = config_.interface_data().option.find(opt_name);
            if (opt_iter == config_.interface_data().option.end()) {
                continue;
            }

            Configuration::Option config_opt;
            config_opt.name = opt_name;

            switch (opt_iter->second.type) {
            case InterfaceData::Option::Type::Select:
            case InterfaceData::Option::Type::Switch:
                if (opt_value.is_string()) {
                    config_opt.value = opt_value.as_string();
                }
                break;
            case InterfaceData::Option::Type::Checkbox:
                if (opt_value.is_array()) {
                    for (const auto& v : opt_value.as_array()) {
                        if (v.is_string()) {
                            config_opt.values.emplace_back(v.as_string());
                        }
                    }
                }
                break;
            case InterfaceData::Option::Type::Input:
                if (opt_value.is_object()) {
                    for (const auto& [k, v] : opt_value.as_object()) {
                        if (v.is_string()) {
                            config_opt.inputs[k] = v.as_string();
                        }
                    }
                }
                break;
            case InterfaceData::Option::Type::Hotkey:
                if (!opt_value.is_object()) {
                    LogError << "Invalid preset hotkey value" << VAR(preset_task.name) << VAR(opt_name);
                    return false;
                }
                for (const auto& [key, value] : opt_value.as_object()) {
                    const auto field = std::ranges::find(opt_iter->second.hotkeys, key, &InterfaceData::Option::Hotkey::name);
                    if (field == opt_iter->second.hotkeys.end() || !value.is_string()) {
                        LogError << "Invalid preset hotkey field" << VAR(preset_task.name) << VAR(opt_name) << VAR(key);
                        return false;
                    }
                    config_opt.hotkeys[key] = value.as_string();
                }
                if (!MaaPiCliHotkey::normalize_hotkeys(
                        opt_iter->second,
                        config_opt,
                        MaaPiCliHotkey::keycode_set(config_.interface_data(), config_.configuration()))) {
                    LogError << "Invalid preset hotkey combo" << VAR(preset_task.name) << VAR(opt_name);
                    return false;
                }
                break;
            }

            config_task.option.emplace_back(std::move(config_opt));
        }

        preset_tasks.emplace_back(std::move(config_task));
    }

    Configuration preset_config;
    preset_config.resource = config_.configuration().resource;
    preset_config.controller = config_.configuration().controller;
    preset_config.pretask = preset.pretask ? std::move(preset_pretask_config) : config_.configuration().pretask;
    preset_config.enabled_pretask = preset.pretask ? std::move(preset_enabled_pretasks) : config_.configuration().enabled_pretask;
    preset_config.task = std::move(preset_tasks);
    if (!Parser::check_configuration(config_.interface_data(), preset_config)) {
        LogError << "Preset configuration failed validation" << VAR(preset.name);
        std::cout << "Failed to apply preset: its configuration is invalid. Existing configuration is unchanged.\n\n";
        return false;
    }

    config_.configuration().pretask = std::move(preset_config.pretask);
    config_.configuration().enabled_pretask = std::move(preset_config.enabled_pretask);
    config_.configuration().task = std::move(preset_config.task);
    std::string preset_display = get_display_name(preset.name, preset.label);
    std::cout << "Applied preset: " << MAA_NS::utf8_to_crt(preset_display) << "\n\n";

    return true;
}

std::string Interactor::get_display_name(const std::string& name, const std::string& label) const
{
    if (label.empty()) {
        return name;
    }
    // 翻译 label（如果以 $ 开头会被翻译）
    return config_.translate(label);
}

std::string Interactor::display_input_value(const std::string& option_name, const std::string& input_name, const std::string& value) const
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const auto& options = config_.interface_data().option;
    auto option_iter = options.find(option_name);
    if (option_iter == options.end()) {
        return value;
    }

    const auto is_password =
        std::ranges::any_of(option_iter->second.inputs, [&](const auto& input) { return input.name == input_name && input.password; });
    return is_password ? "********" : value;
}

std::string Interactor::read_text_content(const std::string& text) const
{
    if (text.empty()) {
        return { };
    }

    // 先翻译文本（如果以 $ 开头）
    std::string translated = config_.translate(text);

    // 只读取资源目录内的相对路径；翻译后的路径也必须通过边界校验。
    const auto relative_path = MAA_NS::path(translated);
    constexpr size_t kMaxPath = 255;
    if (relative_path.has_root_path() || translated.find('\0') != std::string::npos
        || MAA_NS::path_to_utf8_string(config_.resource_dir() / relative_path).size() >= kMaxPath) {
        return translated;
    }

    std::error_code ec;
    const auto resource_dir = std::filesystem::weakly_canonical(config_.resource_dir(), ec);
    if (ec) {
        return translated;
    }
    const auto file_path = std::filesystem::weakly_canonical(resource_dir / relative_path, ec);
    if (ec) {
        return translated;
    }
    // 按目录组件比较，避免 resource-other 被当作 resource 的子目录；归一化会解析符号链接。
    const auto [root_end, file_end] = std::mismatch(resource_dir.begin(), resource_dir.end(), file_path.begin(), file_path.end());
    if (root_end != resource_dir.end()) {
        return translated;
    }

    if (auto content = MaaPiCliText::read_canonical_file(file_path)) {
        return std::move(*content);
    }

    // 不是文件，直接返回翻译后的文本
    return translated;
}
