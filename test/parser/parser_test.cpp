#include "ProjectInterface/Parser.h"

#include "HotkeyMap.h"

#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace
{
int failures = 0;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << "\n";
        ++failures;
    }
}

template <typename T, typename Member>
std::vector<std::string> names(const std::vector<T>& values, Member member)
{
    std::vector<std::string> result;
    result.reserve(values.size());
    for (const auto& value : values) {
        result.push_back(value.*member);
    }
    return result;
}

bool same_names(const std::vector<std::string>& actual, const std::vector<std::string>& expected, const std::string& message)
{
    bool equal = actual == expected;
    require(equal, message);
    if (!equal) {
        std::cerr << "  expected:";
        for (const auto& name : expected) {
            std::cerr << ' ' << name;
        }
        std::cerr << "\n  actual:  ";
        for (const auto& name : actual) {
            std::cerr << ' ' << name;
        }
        std::cerr << '\n';
    }
    return equal;
}
} // namespace

int main()
{
    using namespace MAA_PROJECT_INTERFACE_NS;

    const std::filesystem::path fixture_dir = MAAPICLI_TEST_FIXTURE_DIR;
    {
        // An omitted platform policy must not become an explicit single-platform declaration.
        auto data = json::parse(R"({"interface_version":2,"mirrorchyan_rid":"Example","controller":[],"resource":[]})").value();
        for (auto policy : { std::optional<bool> { }, std::optional<bool> { false }, std::optional<bool> { true } }) {
            if (policy.has_value()) {
                data["mirrorchyan_multiplatform"] = *policy;
            }
            const auto parsed = Parser::parse_interface(data);
            require(
                parsed && parsed->mirrorchyan_rid == "Example" && parsed->mirrorchyan_multiplatform == policy,
                "MirrorChyan PI metadata");
        }
    }
    {
        // Configuration saves must preserve the difference between legacy defaults,
        // explicitly disabling all pretasks, and selecting named pretasks.
        const std::vector<std::optional<std::vector<std::string>>> selections {
            std::nullopt,
            std::vector<std::string> { },
            std::vector<std::string> { "prepare" },
        };
        for (const auto& selection : selections) {
            Configuration config;
            config.enabled_pretask = selection;
            const auto serialized = json::parse(config.to_json().dumps());
            require(serialized.has_value(), "serialized configuration should be valid JSON");
            if (!serialized) {
                continue;
            }
            try {
                const auto restored = Parser::parse_config(*serialized);
                require(restored.has_value(), "pretask selections should survive configuration serialization");
                if (restored) {
                    require(restored->enabled_pretask == selection, "configuration round-trip should preserve pretask selection state");
                }
            }
            catch (const std::exception& error) {
                require(false, std::string("configuration round-trip should not throw: ") + error.what());
            }
        }

        auto legacy = Configuration().to_json();
        legacy.erase("enabled_pretask");
        const auto restored_legacy = Parser::parse_config(legacy);
        require(restored_legacy && !restored_legacy->enabled_pretask, "legacy configurations should keep all pretasks enabled");

        auto invalid = legacy;
        invalid["enabled_pretask"] = "prepare";
        require(!Parser::parse_config(invalid), "a non-array pretask selection should be rejected");
    }
    {
        InterfaceData data;
        data.interface_version = 2;
        data.resource.emplace_back().name = "default-resource";
        data.controller.emplace_back().name = "default-controller";
        data.option["valid-option"].cases.emplace_back().name = "fast";
        auto& checkbox = data.option["valid-checkbox"];
        checkbox.type = InterfaceData::Option::Type::Checkbox;
        checkbox.cases.emplace_back().name = "one";
        checkbox.cases.emplace_back().name = "two";
        checkbox.min_count = 1;
        checkbox.max_count = 1;
        checkbox.default_case = std::vector<std::string> { "one" };
        data.option["valid-input"].type = InterfaceData::Option::Type::Input;
        data.option["valid-input"].inputs.emplace_back().name = "current";
        data.pretask = std::vector<InterfaceData::Pretask> {
            InterfaceData::Pretask { .exec = "first-pretask", .name = "ordered-first", .option = { "valid-option", "valid-input" } }
        };

        Configuration config;
        config.resource = "default-resource";
        config.controller.name = "default-controller";
        config.controller.type = InterfaceData::Controller::Type::Adb;
        config.controller_option = {
            Configuration::Option { .name = "valid-checkbox", .values = { "stale-case", "one" } },
            Configuration::Option { .name = "valid-option", .value = "fast" },
        };
        config.pretask.emplace_back();
        config.pretask.front().name = "ordered-first";
        config.pretask.front().option = { Configuration::Option { .name = "stale-option" },
                                          Configuration::Option { .name = "valid-option", .value = "fast" },
                                          Configuration::Option { .name = "valid-input",
                                                                  .inputs = { { "stale-input", "old" }, { "current", "new" } } } };

        require(!Parser::check_configuration(data, config), "an invalid pretask option should mark the configuration as changed");
        require(config.pretask.size() == 1, "an invalid pretask option should not remove the entire pretask");
        require(config.pretask.front().option.size() == 2, "an invalid pretask option should be removed while valid options are retained");
        require(
            config.pretask.front().option.back().inputs.size() == 1 && config.pretask.front().option.back().inputs.contains("current"),
            "a stale input should be removed while current inputs are retained");

        config.controller_option.insert(
            config.controller_option.begin(),
            Configuration::Option { .name = "valid-checkbox", .values = { "stale-case", "one" } });
        require(!Parser::check_configuration(data, config), "an invalid checkbox count should mark the configuration as changed");
        require(config.controller_option.size() == 1, "an invalid checkbox option should be removed");
        require(
            config.controller_option.front().name == "valid-option" && config.controller_option.front().value == "fast",
            "valid controller options should be retained while checkbox constraints are cleaned up");
    }

    {
        InterfaceData data;
        data.interface_version = 2;
        data.resource.emplace_back().name = "default-resource";
        data.controller.emplace_back().name = "default-controller";
        auto& checkbox = data.option["duplicate-checkbox"];
        checkbox.type = InterfaceData::Option::Type::Checkbox;
        checkbox.cases.emplace_back().name = "one";
        checkbox.cases.emplace_back().name = "two";
        checkbox.min_count = 1;
        checkbox.max_count = 2;
        auto& duplicate_task = data.task.emplace_back();
        duplicate_task.name = "preset-task";
        duplicate_task.option = { "duplicate-checkbox" };

        Configuration config;
        config.resource = "default-resource";
        config.controller.name = "default-controller";
        config.controller.type = InterfaceData::Controller::Type::Adb;
        config.controller_option = { Configuration::Option { .name = "duplicate-checkbox", .values = { "one", "one" } } };
        config.task = { Configuration::Task {
            .name = "preset-task",
            .option = { Configuration::Option { .name = "duplicate-checkbox", .values = { "two", "two" } } } } };

        require(!Parser::check_configuration(data, config), "duplicate checkbox selections should mark the configuration as changed");
        require(config.controller_option.size() == 1, "a duplicated valid checkbox selection should be retained");
        require(
            config.controller_option.front().values == std::vector<std::string> { "one" },
            "checkbox selections should be normalized to unique names");
        require(config.task.size() == 1, "a duplicated valid task checkbox selection should be retained");
        require(
            config.task.front().option.size() == 1 && config.task.front().option.front().values == std::vector<std::string> { "two" },
            "task checkbox selections should be normalized to unique names");
        config.controller_option.clear();
        config.task.front().option.front().values = { "two", "two" };
        require(
            !Parser::check_configuration(data, config),
            "a duplicated task checkbox selection should mark only the task option as changed");
        require(
            config.task.front().option.front().values == std::vector<std::string> { "two" },
            "task checkbox selections should remain normalized without unrelated configuration changes");
        require(Parser::check_configuration(data, config), "normalized checkbox selections should be valid");
    }

    {
        InterfaceData data;
        data.interface_version = 2;
        data.resource.emplace_back().name = "default-resource";
        data.controller.emplace_back().name = "default-controller";
        data.task.emplace_back().name = "preset-task";
        auto& checkbox = data.option["task-checkbox"];
        checkbox.type = InterfaceData::Option::Type::Checkbox;
        checkbox.cases.emplace_back().name = "one";
        checkbox.cases.emplace_back().name = "two";
        checkbox.cases.emplace_back().name = "three";
        checkbox.min_count = 2;
        checkbox.max_count = 2;
        checkbox.cases.front().option = { "one-child" };
        data.option["stale-child"].type = InterfaceData::Option::Type::Input;
        data.option["one-child"].type = InterfaceData::Option::Type::Input;
        auto& valid_option = data.option["valid-option"];
        valid_option.cases.emplace_back().name = "fast";
        data.task.front().option = { "task-checkbox", "valid-option" };

        Configuration config;
        config.resource = "default-resource";
        config.controller.name = "default-controller";
        config.controller.type = InterfaceData::Controller::Type::Adb;
        auto& config_task = config.task.emplace_back();
        config_task.name = "preset-task";

        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one" } },
                               Configuration::Option { .name = "stale-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "an insufficient task checkbox count should mark configuration changed");
        require(config.task.size() == 1 && config.task.front().name == "preset-task", "an invalid checkbox count should retain the task");
        require(
            config_task.option.size() == 1 && config_task.option.front().name == "valid-option",
            "an invalid checkbox parent should remove its nested subtree while retaining later options");

        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one", "two", "three" } },
                               Configuration::Option { .name = "stale-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "an excessive task checkbox count should mark configuration changed");
        require(
            config.task.size() == 1 && config_task.option.size() == 1 && config_task.option.front().name == "valid-option",
            "an invalid checkbox count should retain the task");

        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one", "two" } },
                               Configuration::Option { .name = "stale-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "a stale child under a valid parent should mark configuration changed");
        require(config.task.size() == 1 && config_task.name == "preset-task", "a stale child should retain the task");
        require(
            config_task.option.size() == 1 && config_task.option.front().name == "valid-option",
            "a stale child should remove its parent subtree while retaining later options");

        config_task.option = { Configuration::Option { .name = "one-child" },
                               Configuration::Option { .name = "task-checkbox", .values = { "one", "two" } },
                               Configuration::Option { .name = "one-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "a nested option at task level should mark configuration changed");
        require(
            config_task.option.size() == 3 && config_task.option.front().name == "task-checkbox"
                && config_task.option.at(1).name == "one-child",
            "a nested option at task level should be removed while its parent subtree is retained");

        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one", "two" } },
                               Configuration::Option { .name = "one-child" },
                               Configuration::Option { .name = "stale-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "an extra stale child should mark configuration changed");
        require(
            config_task.option.size() == 1 && config_task.option.front().name == "valid-option",
            "an extra stale child should invalidate the preceding task option subtree");

        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one", "two" } },
                               Configuration::Option { .name = "one-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(Parser::check_configuration(data, config), "a valid task checkbox selection should pass");
        require(
            config.task.front().option.size() == 3 && config.task.front().option.at(1).name == "one-child",
            "a valid task checkbox subtree should be retained");

        data.option["stale-child"].controller = { "other-controller" };
        config_task.option = { Configuration::Option { .name = "task-checkbox", .values = { "one", "two" } },
                               Configuration::Option { .name = "stale-child" },
                               Configuration::Option { .name = "one-child" },
                               Configuration::Option { .name = "valid-option", .value = "fast" } };
        require(!Parser::check_configuration(data, config), "an inapplicable stale child should mark configuration changed");
        require(
            config.task.front().option.size() == 3 && config.task.front().option.at(0).name == "task-checkbox"
                && config.task.front().option.at(1).name == "one-child" && config.task.front().option.at(2).name == "valid-option",
            "an inapplicable stale child should be removed without discarding the valid parent subtree");
    }

    {
        InterfaceData data;
        data.interface_version = 2;
        data.resource.emplace_back().name = "default-resource";
        data.controller.emplace_back().name = "default-controller";
        auto& inactive_task = data.task.emplace_back();
        inactive_task.name = "inactive-task";
        inactive_task.controller = { "other-controller" };
        inactive_task.option = { "inactive-option" };
        data.option["inactive-option"].type = InterfaceData::Option::Type::Checkbox;
        data.option["inactive-option"].cases.emplace_back().name = "invalid-case";
        data.option["inactive-option"].min_count = 1;

        Configuration config;
        config.resource = "default-resource";
        config.controller.name = "default-controller";
        config.controller.type = InterfaceData::Controller::Type::Adb;
        config.task = { Configuration::Task {
            .name = "inactive-task",
            .option = { Configuration::Option { .name = "inactive-option", .values = { "stale-case" } } } } };

        require(Parser::check_configuration(data, config), "an inactive task should not mark the configuration as changed");
        require(
            config.task.size() == 1 && config.task.front().option.size() == 1
                && config.task.front().option.front().values == std::vector<std::string> { "stale-case" },
            "an inactive task and its saved options should be preserved");
    }

    auto interface = Parser::parse_interface(fixture_dir / "interface.json");
    require(interface.has_value(), "valid interface with imports should parse");
    if (interface) {
        same_names(
            names(interface->task, &InterfaceData::Task::name),
            { "main-task", "first-import-task", "second-import-task" },
            "tasks should append in main-first import order");

        same_names(
            names(interface->preset, &InterfaceData::Preset::name),
            { "main-preset", "first-preset", "second-preset" },
            "presets should append in main-first import order");

        same_names(
            names(interface->setting, &InterfaceData::Setting::name),
            { "main-setting", "first-setting", "second-setting" },
            "settings should append in main-first import order");

        same_names(
            interface->global_option,
            { "first-global", "shared-global", "first-only-global", "second-global", "second-only-global" },
            "global options should append and retain the first occurrence");

        require(
            interface->resource.size() == 1 && interface->resource.front().hash == "Expected-Resource-Hash",
            "resource hash should parse");

        same_names(
            names(interface->group, &InterfaceData::Group::name),
            { "main-group", "first-group", "first-only-group", "second-only-group" },
            "groups should append and retain the first occurrence");

        auto shared_option = interface->option.find("shared-option");
        require(
            shared_option != interface->option.end() && shared_option->second.cases.size() == 1
                && shared_option->second.cases.front().label == "second-import-label",
            "later imports should override options with the same name");
        require(interface->option.contains("first-import-option"), "main task should be able to reference an imported option");

        auto password_option = interface->option.find("password-option");
        require(
            password_option != interface->option.end() && password_option->second.inputs.size() == 2
                && password_option->second.inputs.front().password && !password_option->second.inputs.back().password,
            "input fields should parse the password flag");

        auto constrained_option = interface->option.find("checkbox-constrained");
        require(
            constrained_option != interface->option.end() && constrained_option->second.min_count == 1u
                && constrained_option->second.max_count == 2u,
            "checkbox count constraints should parse");

        require(interface->pretask.has_value(), "merged pretask should be present");
        if (interface->pretask) {
            const auto* pretasks = std::get_if<std::vector<InterfaceData::Pretask>>(&*interface->pretask);
            require(pretasks != nullptr, "merged pretask should use the array variant");
            if (pretasks) {
                same_names(
                    names(*pretasks, &InterfaceData::Pretask::name),
                    { "main-first", "main-second", "first-single-object", "second-first", "second-second" },
                    "object and array pretasks should flatten in main-first import order");
            }
        }
    }

    require(
        !Parser::parse_interface(fixture_dir / "invalid_option.json").has_value(),
        "a missing merged option reference should be rejected");
    require(
        !Parser::parse_interface(fixture_dir / "invalid_group.json").has_value(),
        "a missing merged group reference should be rejected");
    require(
        !Parser::parse_interface(fixture_dir / "invalid_option_constraints.json").has_value(),
        "invalid checkbox bounds should be rejected");
    require(
        !Parser::parse_interface(fixture_dir / "invalid_option_defaults.json").has_value(),
        "invalid or unknown checkbox defaults should be rejected");

    // v2.8.0: hotkey options are supported and should round-trip through imports.
    auto hotkey_interface = Parser::parse_interface(fixture_dir / "hotkey.json");
    require(hotkey_interface.has_value(), "a hotkey option in an import should be accepted");
    if (hotkey_interface) {
        const auto hotkey_option = hotkey_interface->option.find("unsupported-hotkey");
        require(hotkey_option != hotkey_interface->option.end(), "imported hotkey option should be present");
        if (hotkey_option != hotkey_interface->option.end()) {
            require(
                hotkey_option->second.type == InterfaceData::Option::Type::Hotkey,
                "imported hotkey option should keep the hotkey type");
            require(
                hotkey_option->second.hotkeys.size() == 1 && hotkey_option->second.hotkeys.front().name == "attack"
                    && hotkey_option->second.hotkeys.front().default_ == "E",
                "imported hotkey fields should be preserved");
        }
    }

    if (auto fixture = json::open(fixture_dir / "hotkey_runtime/interface.json")) {
        auto definition = *fixture;
        auto& fields = definition["option"]["shortcut"]["hotkeys"].as_array();
        const auto duplicate = fields.at(0);
        fields.emplace_back(duplicate);
        require(!Parser::parse_interface(definition), "duplicate hotkey field names should be rejected");
        fields[1]["name"] = "combo.primary";
        require(!Parser::parse_interface(definition), "a field name must not alias another field's primary key");
        fields[1]["name"] = "second-shortcut";
        require(Parser::parse_interface(definition).has_value(), "distinct hotkey fields should remain valid");
    }

    if (auto fixture = Parser::parse_interface(fixture_dir / "hotkey_runtime/interface.json")) {
        for (bool nested : { false, true }) {
            auto data = *fixture;
            Configuration config;
            config.controller.name = "controller";
            config.resource = "resource";
            Configuration::Option shortcut;
            shortcut.name = "shortcut";
            shortcut.hotkeys = { { "combo", "Ctrl+Alt+A" }, { "obsolete", "F1" } };
            Configuration::Task task;
            task.name = "task";
            if (nested) {
                InterfaceData::Option parent;
                parent.cases.emplace_back().name = "on";
                parent.cases.front().option = { "shortcut" };
                data.option["parent"] = parent;
                data.task.front().option = { "parent" };
                Configuration::Option selection;
                selection.name = "parent";
                selection.value = "on";
                task.option.emplace_back(selection);
            }
            task.option.emplace_back(shortcut);
            config.task.emplace_back(task);
            require(!Parser::check_configuration(data, config), "removing stale task hotkeys should report a configuration change");
            const auto& cleaned = config.task.front().option.back().hotkeys;
            require(
                cleaned.size() == 1 && cleaned.at("combo") == "Ctrl+Alt+A",
                "only removed fields should be pruned, including nested options");
            require(Parser::check_configuration(data, config), "task hotkey cleanup should be idempotent");
            auto saved = Parser::parse_config(config.to_json());
            require(saved.has_value(), "cleaned task configuration should round-trip");
            if (saved) {
                data.option.at("shortcut").hotkeys.emplace_back(InterfaceData::Option::Hotkey { .name = "obsolete", .default_ = "E" });
                auto& option = saved->task.front().option.back();
                require(
                    MaaPiCliHotkey::normalize_hotkeys(data.option.at("shortcut"), option, MaaPiCliHotkey::KeycodeSet::Android),
                    "reintroduced fields should accept their current default");
                require(option.hotkeys.at("obsolete") == "E", "reintroduced fields must not restore the removed shortcut");
            }
        }
    }

    {
        auto project = json::parse(R"({"interface_version":2,"controller":[{"name":"device","type":"Custom"}],"resource":[]})").value();
        auto& controller = project["controller"][0];
        require(!Parser::parse_interface(project), "Custom controllers require a custom declaration");
        for (const auto& invalid : {
                 R"({})",
                 R"({"library":""})",
                 R"({"library":"/outside/library"})",
                 R"({"library":"device.so\u0000ignored"})",
                 R"({"library":"device.so","config":[]})",
             }) {
            controller["custom"] = json::parse(invalid).value();
            require(!Parser::parse_interface(project), "Custom controllers require a relative library path and an object config");
        }
        controller["custom"] = json::object { { "library", "controllers/device.so" } };
        const auto parsed = Parser::parse_interface(project);
        require(
            parsed && parsed->controller.front().custom && parsed->controller.front().custom->config.empty(),
            "omitted Custom controller config should default to an empty object");

        for (const auto* invalid : { R"([])", R"(["linux","linux"])", R"(["Android"])", R"("linux")", R"([1])" }) {
            controller["platforms"] = json::parse(std::string(R"({"platforms":)") + invalid + "}").value().at("platforms");
            require(!Parser::parse_interface(project), "invalid Custom platform lists must be rejected");
        }
#if defined(__ANDROID__)
        const std::string host = "android";
#elif defined(_WIN32)
        const std::string host = "windows";
#elif defined(__APPLE__)
        const std::string host = "macos";
#else
        const std::string host = "linux";
#endif
        for (const auto* platform : { "windows", "macos", "linux", "android" }) {
            controller["platforms"] = json::array { platform };
            const auto filtered = Parser::parse_interface(project);
            require(
                filtered && filtered->controller.size() == (host == platform ? 1 : 0),
                "only matching Custom controllers are available");
        }
        auto overlapping = project;
        overlapping["controller"][0]["platforms"] = json::array { host };
        const auto duplicate = overlapping["controller"][0];
        overlapping["controller"].as_array().emplace_back(duplicate);
        require(!Parser::parse_interface(overlapping), "matching controller names must resolve uniquely");
        controller["type"] = "Adb";
        require(!Parser::parse_interface(project), "only Custom controllers can declare platforms");
    }

    auto zero_max_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{ "name": "default-controller", "type": "Adb" }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }],
            "agent": [{ "child_exec": "agent-server" }],
            "option": {
                "empty-checkbox": {
                    "type": "checkbox",
                    "cases": [{ "name": "one" }],
                    "max_count": 0
                }
            }
        })json");
    require(zero_max_json.has_value(), "zero checkbox maximum fixture should parse as JSON");
    require(
        zero_max_json && Parser::parse_interface(*zero_max_json).has_value(),
        "max_count zero should accept an empty checkbox selection");

    auto interception_keyboard_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "win32-controller",
                "type": "Win32",
                "win32": {
                    "keyboard": "Interception"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(interception_keyboard_json.has_value(), "Interception keyboard fixture should parse as JSON");
    auto interception_keyboard = interception_keyboard_json ? Parser::parse_interface(*interception_keyboard_json) : std::nullopt;
    require(interception_keyboard.has_value(), "the v5.14.0 Win32 keyboard method should parse");
    require(
        interception_keyboard && interception_keyboard->controller.front().win32.keyboard == "Interception",
        "the Interception keyboard method should be preserved");

    {
        auto single_welcome_json = json::parse(
            R"json({
                "interface_version": 2,
                "controller": [{ "name": "default-controller", "type": "Adb" }],
                "resource": [{ "name": "default-resource", "path": ["resource"] }],
                "welcome": "welcome"
            })json");
        require(single_welcome_json.has_value(), "single welcome fixture should parse as JSON");
        auto single_welcome = single_welcome_json ? Parser::parse_interface(*single_welcome_json) : std::nullopt;
        require(single_welcome.has_value(), "a legacy string welcome should parse");
        require(
            single_welcome && Parser::welcome_items(single_welcome->welcome) == std::vector<std::string> { "welcome" },
            "a legacy string welcome should flatten to one ordered item");

        auto empty_welcome_string_json = json::parse(
            R"json({
                "interface_version": 2,
                "controller": [{ "name": "default-controller", "type": "Adb" }],
                "resource": [{ "name": "default-resource", "path": ["resource"] }],
                "welcome": ""
            })json");
        require(empty_welcome_string_json.has_value(), "empty legacy welcome fixture should parse as JSON");
        auto empty_welcome_string = empty_welcome_string_json ? Parser::parse_interface(*empty_welcome_string_json) : std::nullopt;
        require(empty_welcome_string.has_value(), "an empty legacy string welcome should parse");
        require(
            empty_welcome_string && Parser::welcome_items(empty_welcome_string->welcome).empty(),
            "an empty legacy string welcome should flatten to no items");

        auto multiple_welcome_json = json::parse(
            R"json({
                "interface_version": 2,
                "controller": [{ "name": "default-controller", "type": "Adb" }],
                "resource": [{ "name": "default-resource", "path": ["resource"] }],
                "welcome": ["first", "second"]
            })json");
        require(multiple_welcome_json.has_value(), "multiple welcome fixture should parse as JSON");
        auto multiple_welcome = multiple_welcome_json ? Parser::parse_interface(*multiple_welcome_json) : std::nullopt;
        require(multiple_welcome.has_value(), "an ordered welcome array should parse");
        require(
            multiple_welcome && Parser::welcome_items(multiple_welcome->welcome) == std::vector<std::string> { "first", "second" },
            "welcome items should retain declaration order");

        auto empty_welcome_json = json::parse(
            R"json({
                "interface_version": 2,
                "controller": [{ "name": "default-controller", "type": "Adb" }],
                "resource": [{ "name": "default-resource", "path": ["resource"] }],
                "welcome": []
            })json");
        require(empty_welcome_json.has_value(), "empty welcome fixture should parse as JSON");
        require(
            !(empty_welcome_json && Parser::parse_interface(*empty_welcome_json).has_value()),
            "an empty welcome array should be rejected");
    }

    auto linux_interface_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "linux",
                "display_expand": [1280, 720],
                "linux": {
                    "screencap": "PipeWire",
                    "input": "UInput",
                    "pipewire_source": "Portal",
                    "use_win32_vk_code": true
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }],
            "agent": [{ "child_exec": "agent-server" }]
        })json");
    require(linux_interface_json.has_value(), "Linux interface fixture should parse as JSON");
    auto linux_interface = linux_interface_json ? Parser::parse_interface(*linux_interface_json) : std::nullopt;
    require(linux_interface.has_value(), "Linux interface fields should parse");
    if (linux_interface) {
        const auto& linux_controller = linux_interface->controller.front();
        require(linux_controller.type == InterfaceData::Controller::Type::Linux, "Linux controller type should parse");
        require(
            linux_controller.lnx.screencap == "PipeWire" && linux_controller.lnx.input == "UInput"
                && linux_controller.lnx.pipewire_source == "Portal" && linux_controller.lnx.use_win32_vk_code,
            "Linux controller settings should use the linux JSON key");
        require(
            linux_controller.display_expand.has_value() && (*linux_controller.display_expand)[0] == 1280
                && (*linux_controller.display_expand)[1] == 720,
            "display_expand should parse");
    }

    auto invalid_pipewire_source_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "Linux",
                "linux": {
                    "screencap": "PipeWire",
                    "pipewire_source": "portal"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(invalid_pipewire_source_json.has_value(), "invalid PipeWire source fixture should parse as JSON");
    require(
        !(invalid_pipewire_source_json && Parser::parse_interface(*invalid_pipewire_source_json).has_value()),
        "an unsupported PipeWire source should be rejected");

    auto invalid_linux_screencap_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "Linux",
                "linux": {
                    "screencap": "Pipewire",
                    "input": "UInput"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(invalid_linux_screencap_json.has_value(), "invalid Linux screencap fixture should parse as JSON");
    require(
        !(invalid_linux_screencap_json && Parser::parse_interface(*invalid_linux_screencap_json).has_value()),
        "an unknown Linux screencap method should be rejected");

    auto invalid_linux_input_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "Linux",
                "linux": {
                    "screencap": "PipeWire",
                    "input": "Uinput"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(invalid_linux_input_json.has_value(), "invalid Linux input fixture should parse as JSON");
    require(
        !(invalid_linux_input_json && Parser::parse_interface(*invalid_linux_input_json).has_value()),
        "an unknown Linux input method should be rejected");

    auto wlr_with_pipewire_source_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "Linux",
                "linux": {
                    "screencap": "Wlr",
                    "wlr_socket_path": "wayland-0",
                    "input": "UInput",
                    "pipewire_source": "portal"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(wlr_with_pipewire_source_json.has_value(), "Wlr controller with PipeWire source fixture should parse as JSON");
    require(
        wlr_with_pipewire_source_json && Parser::parse_interface(*wlr_with_pipewire_source_json).has_value(),
        "PipeWire source should be ignored by a Wlr controller");

    if (wlr_with_pipewire_source_json) {
        auto& settings = (*wlr_with_pipewire_source_json)["controller"][0]["linux"];
        settings.erase("wlr_socket_path");
        require(!Parser::parse_interface(*wlr_with_pipewire_source_json), "explicit Wlr capture needs a socket");
        settings["screencap"] = "ExtImage";
        require(!Parser::parse_interface(*wlr_with_pipewire_source_json), "explicit ExtImage capture needs a socket");
        settings["screencap"] = "PipeWire";
        settings["pipewire_source"] = "Portal";
        settings["input"] = "Wlr";
        require(!Parser::parse_interface(*wlr_with_pipewire_source_json), "explicit Wlr input needs a socket");
    }

    auto invalid_display_expand_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "default-controller",
                "type": "Adb",
                "display_expand": [0, -1]
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(invalid_display_expand_json.has_value(), "invalid display expand fixture should parse as JSON");
    require(
        !(invalid_display_expand_json && Parser::parse_interface(*invalid_display_expand_json).has_value()),
        "non-positive display expand dimensions should be rejected");

    auto conflicting_display_options_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "default-controller",
                "type": "Adb",
                "display_short_side": 720,
                "display_raw": true
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(conflicting_display_options_json.has_value(), "conflicting display option fixture should parse as JSON");
    require(
        !(conflicting_display_options_json && Parser::parse_interface(*conflicting_display_options_json).has_value()),
        "conflicting display options should be rejected");

    auto cyclic_options_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{ "name": "default-controller", "type": "Adb" }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }],
            "option": {
                "option-a": {
                    "type": "select",
                    "cases": [{ "name": "one", "option": ["option-b"] }]
                },
                "option-b": {
                    "type": "select",
                    "cases": [{ "name": "one", "option": ["option-a"] }]
                }
            }
        })json");
    require(cyclic_options_json.has_value(), "cyclic option fixture should parse as JSON");
    require(
        !(cyclic_options_json && Parser::parse_interface(*cyclic_options_json).has_value()),
        "a cyclic option graph should be rejected");

    auto legacy_wlroots_interface_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": [{
                "name": "linux-controller",
                "type": "WlRoots",
                "wlroots": {
                    "screencap": "Wlr",
                    "wlr_socket_path": "wayland-0",
                    "input": "UInput"
                }
            }],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    auto non_object_controller_json = json::parse(
        R"json({
            "interface_version": 2,
            "controller": ["bad"],
            "resource": [{ "name": "default-resource", "path": ["resource"] }]
        })json");
    require(non_object_controller_json.has_value(), "non-object controller fixture should parse as JSON");
    require(
        !(non_object_controller_json && Parser::parse_interface(*non_object_controller_json).has_value()),
        "a non-object controller entry should be rejected without throwing");

    require(legacy_wlroots_interface_json.has_value(), "legacy WlRoots interface fixture should parse as JSON");
    auto legacy_wlroots_interface = legacy_wlroots_interface_json ? Parser::parse_interface(*legacy_wlroots_interface_json) : std::nullopt;
    require(legacy_wlroots_interface.has_value(), "a legacy WlRoots interface should migrate");
    if (legacy_wlroots_interface) {
        const auto& controller = legacy_wlroots_interface->controller.front();
        require(controller.type == InterfaceData::Controller::Type::Linux, "a legacy WlRoots controller should become Linux");
        require(
            controller.lnx.screencap == "Wlr" && controller.lnx.input == "UInput",
            "legacy WlRoots controller settings should migrate to linux");
    }

    auto welcome_config_json = json::parse(
        R"json({
            "controller": { "name": "default-controller" },
            "resource": "",
            "task": [],
            "last_welcome": ["first", "second"],
            "last_resolved_welcome": ["First", "Second"]
        })json");
    require(welcome_config_json.has_value(), "welcome config fixture should parse as JSON");
    auto welcome_config = welcome_config_json ? Parser::parse_config(*welcome_config_json) : std::nullopt;
    require(welcome_config.has_value(), "ordered welcome snapshots should parse");
    if (welcome_config) {
        require(
            welcome_config->last_welcome == std::vector<std::string> { "first", "second" }
                && welcome_config->last_resolved_welcome == std::vector<std::string> { "First", "Second" },
            "welcome snapshots should retain order");
        auto roundtrip = welcome_config->to_json();
        const auto serialized_items = [](const json::value& value) {
            std::vector<std::string> items;
            for (const auto& item : value.as_array()) {
                items.push_back(item.as_string());
            }
            return items;
        };
        require(
            roundtrip.contains("last_welcome") && roundtrip.contains("last_resolved_welcome")
                && serialized_items(roundtrip["last_welcome"]) == std::vector<std::string> { "first", "second" }
                && serialized_items(roundtrip["last_resolved_welcome"]) == std::vector<std::string> { "First", "Second" },
            "ordered welcome snapshots should serialize exactly");
    }

    auto null_welcome_config_json = json::parse(
        R"json({
            "controller": { "name": "default-controller" },
            "resource": "",
            "task": [],
            "last_welcome": null,
            "last_resolved_welcome": null
        })json");
    require(null_welcome_config_json.has_value(), "null welcome config fixture should parse as JSON");
    auto null_welcome_config = null_welcome_config_json ? Parser::parse_config(*null_welcome_config_json) : std::nullopt;
    require(
        null_welcome_config && null_welcome_config->last_welcome.empty() && null_welcome_config->last_resolved_welcome.empty(),
        "null welcome snapshots should parse as empty");

    auto string_welcome_config_json = json::parse(
        R"json({
            "controller": { "name": "default-controller" },
            "resource": "",
            "task": [],
            "last_welcome": "single-welcome",
            "last_resolved_welcome": "Single welcome"
        })json");
    require(string_welcome_config_json.has_value(), "string welcome config fixture should parse as JSON");
    auto string_welcome_config = string_welcome_config_json ? Parser::parse_config(*string_welcome_config_json) : std::nullopt;
    require(
        string_welcome_config && string_welcome_config->last_welcome == std::vector<std::string> { "single-welcome" }
            && string_welcome_config->last_resolved_welcome == std::vector<std::string> { "Single welcome" },
        "single-string welcome snapshots should parse as single-element vectors");

    auto legacy_empty_welcome_config_json = json::parse(
        R"json({
            "controller": { "name": "default-controller" },
            "resource": "",
            "task": [],
            "last_welcome": [],
            "last_resolved_welcome": []
        })json");
    require(legacy_empty_welcome_config_json.has_value(), "legacy empty welcome config fixture should parse as JSON");
    auto legacy_empty_welcome_config =
        legacy_empty_welcome_config_json ? Parser::parse_config(*legacy_empty_welcome_config_json) : std::nullopt;
    require(
        legacy_empty_welcome_config && legacy_empty_welcome_config->last_welcome.empty()
            && legacy_empty_welcome_config->last_resolved_welcome.empty(),
        "legacy empty welcome arrays should remain readable");

    auto linux_config_json = json::parse(
        R"json({
            "controller": { "name": "linux-controller", "type": "linux" },
            "resource": "",
            "task": [],
            "linux": {
                "wlr_socket_path": "/run/user/1000/wayland-0",
                "uinput_screen_width": 1280,
                "uinput_screen_height": 720,
                "eis_socket_path": "/run/user/1000/gamescope-0-ei"
            }
        })json");
    require(linux_config_json.has_value(), "Linux configuration fixture should parse as JSON");
    auto linux_config = linux_config_json ? Parser::parse_config(*linux_config_json) : std::nullopt;
    require(linux_config.has_value(), "Linux configuration fields should parse");
    if (linux_config) {
        require(
            linux_config->lnx.wlr_socket_path == "/run/user/1000/wayland-0" && linux_config->lnx.uinput_screen_width == 1280
                && linux_config->lnx.uinput_screen_height == 720 && linux_config->lnx.eis_socket_path == "/run/user/1000/gamescope-0-ei",
            "Linux user configuration should use the linux JSON key");

        auto roundtrip = linux_config->to_json();
        require(roundtrip.contains("linux"), "Linux user configuration should serialize as linux");
        require(!roundtrip.contains("wlroots"), "Linux user configuration should not serialize the legacy key");
    }

    {
        auto legacy_linux_config_json = json::parse(
            R"json({
            "controller": { "name": "linux-controller" },
            "resource": "",
            "task": [],
            "wlroots": {
                "wlr_socket_path": "/run/user/1000/wayland-0",
                "uinput_screen_width": 1280,
                "uinput_screen_height": 720,
                "eis_socket_path": "/run/user/1000/gamescope-0-ei"
            }
        })json");
        require(legacy_linux_config_json.has_value(), "legacy Linux configuration fixture should parse as JSON");
        auto legacy_linux_config = legacy_linux_config_json ? Parser::parse_config(*legacy_linux_config_json) : std::nullopt;
        require(legacy_linux_config.has_value(), "a legacy Linux user configuration should migrate");
        if (legacy_linux_config) {
            require(
                legacy_linux_config->lnx.wlr_socket_path == "/run/user/1000/wayland-0"
                    && legacy_linux_config->lnx.uinput_screen_width == 1280 && legacy_linux_config->lnx.uinput_screen_height == 720
                    && legacy_linux_config->lnx.eis_socket_path == "/run/user/1000/gamescope-0-ei",
                "legacy wlroots user configuration values should migrate to linux");
            auto legacy_roundtrip = legacy_linux_config->to_json();
            require(
                legacy_roundtrip.contains("linux") && !legacy_roundtrip.contains("wlroots"),
                "migrated Linux configuration should serialize only linux");
        }
    }

    {
        using namespace MaaPiCliHotkey;
        // Key code tables per controller family.
        auto vk_a = find_keycode("a", KeycodeSet::Win32Vk);
        require(vk_a && *vk_a == 0x41, "Win32 VK table should map A to 0x41");
        auto android_a = find_keycode("A", KeycodeSet::Android);
        require(android_a && *android_a == 29, "Android table should map A to 29");
        auto mac_a = find_keycode("a", KeycodeSet::MacVirtual);
        require(mac_a && *mac_a == 0x00, "macOS table should map A to 0x00");
        auto evdev_a = find_keycode("a", KeycodeSet::LinuxEvdev);
        require(evdev_a && *evdev_a == 30, "Linux evdev table should map A to 30");

        // Modifiers resolve through aliases.
        auto ctrl = find_keycode("Control", KeycodeSet::Win32Vk);
        require(ctrl && *ctrl == 0x11, "Win32 VK table should resolve Control to VK_CONTROL");
        auto option_key = find_keycode("Option", KeycodeSet::MacVirtual);
        require(option_key && *option_key == 0x3A, "macOS table should resolve Option");
        auto android_ctrl = find_keycode("Ctrl", KeycodeSet::Android);
        require(android_ctrl && *android_ctrl == 113, "Android table should map Ctrl to KEYCODE_CTRL_LEFT (113)");

        // Combos: modifiers first, primary last, at most two modifiers.
        auto hdc = parse("A", KeycodeSet::HarmonyOS);
        require(hdc && hdc->primary == 29 && !parse("Ctrl+A", KeycodeSet::HarmonyOS), "HDC accepts single Android keys only");
        auto combo = parse("Ctrl+Shift+A", KeycodeSet::Win32Vk);
        require(
            combo && combo->canonical == "Ctrl+Shift+A" && combo->primary == 0x41 && combo->modifiers.size() == 2
                && combo->modifiers[0] == 0x11 && combo->modifiers[1] == 0x10,
            "combo parsing should split modifiers and primary key");
        auto single = parse("f5", KeycodeSet::Win32Vk);
        require(
            single && single->canonical == "F5" && single->primary == 0x74 && single->modifiers.empty(),
            "single-key combos should normalize case and resolve function keys");
        auto android_combo = parse("Meta+E", KeycodeSet::Android);
        require(
            android_combo && android_combo->primary == 33 && android_combo->modifiers.size() == 1 && android_combo->modifiers[0] == 117,
            "Android table should map Meta+E to keycode 117 + 33");
        require(!parse("Ctrl+", KeycodeSet::Win32Vk), "empty combo tokens should be rejected");
        require(!parse("A+B+C+D", KeycodeSet::Win32Vk), "more than two modifiers should be rejected");
        require(!parse("Ctrl+A+B", KeycodeSet::Win32Vk), "non-modifier tokens before the primary key should be rejected");
        require(!find_keycode("NoSuchKey", KeycodeSet::Win32Vk), "unknown keys should not resolve");
        // Keys unavailable on a platform should not resolve on it.
        require(!find_keycode("Insert", KeycodeSet::MacVirtual), "macOS table has no Insert key");
        require(find_keycode("Insert", KeycodeSet::Win32Vk).has_value(), "Win32 VK table has an Insert key");
    }

    if (failures != 0) {
        std::cerr << failures << " parser test assertion(s) failed\n";
        return 1;
    }

    std::cout << "MaaPiCli parser tests passed\n";
    return 0;
}
