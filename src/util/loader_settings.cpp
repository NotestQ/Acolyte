#include "loader_settings.h"
#include "toml.hpp"
#include <Acolyte/utils.h>
#include <fstream>
#include <algorithm>
#include <cwchar>

namespace fs = std::filesystem;

namespace Loader {
    LoaderSettings settings;
    LoaderSettings savedSettings;
    std::vector<ModManifest> availableMods;
    std::string settingsError;

    std::string GetCallingModName() {
        auto module = Utils::GetCallingModule();
        if (!module) return {};
        auto folder = fs::path(*module).parent_path();
        for (auto& mod : availableMods) {
            std::error_code error;
            if (fs::equivalent(mod.manifest_path.parent_path(), folder, error)) return mod.name;
        }
        return {};
    }

    static std::vector<std::string> ReadList(toml::node_view<toml::node> node) {
        std::vector<std::string> result;
        auto list = node.as_array();
        if (!list) return result;
        for (auto& entry : *list) {
            auto text = entry.value<std::string>();
            if (text && std::find(result.begin(), result.end(), *text) == result.end())
                result.push_back(*text);
        }
        return result;
    }

    std::vector<ModManifest> GetMods(LoaderSettings& value, bool enabledOnly) {
        auto mods = availableMods;
        std::stable_sort(mods.begin(), mods.end(), [&](auto& first, auto& second) {
            return std::find(value.modOrder.begin(), value.modOrder.end(), first.name) <
                std::find(value.modOrder.begin(), value.modOrder.end(), second.name);
        });
        if (enabledOnly) {
            std::erase_if(mods, [&](auto& mod) {
                return std::find(value.disabledMods.begin(), value.disabledMods.end(), mod.name) != value.disabledMods.end() ||
                    mod.name == "MultiplayerExtendedFixed" || mod.name == "MultiplayerExtended" || mod.name == "MoreMultiplayer";
            });
        }
        return mods;
    }

    void ReadSettings() {
        availableMods = ReadMods(fs::current_path() / "Acolyte/mods");
        auto path = fs::current_path() / "Acolyte/config/loader.toml";
        if (fs::exists(path)) {
            try {
                auto data = toml::parse_file(path.string());
                settings.disabledMods = ReadList(data["disabled_mods"]);
                settings.modOrder = ReadList(data["mod_order"]);
                settings.packs = ReadList(data["resource_packs"]);
            }
            catch (toml::parse_error&) {
                settingsError = "Couldn't read Acolyte/config/loader.toml";
            }
        }
        auto mods = GetMods(settings, false);
        if (settings.modOrder.empty()) SortMods(mods, settingsError);
        settings.modOrder.clear();
        for (auto& mod : mods) settings.modOrder.push_back(mod.name);
        savedSettings = settings;
    }

    static bool IsResourcePack(fs::path path) {
        return _wcsicmp(path.extension().c_str(), L".vra") == 0;
    }

    bool SaveSettings(LoaderSettings& value, std::string& error) {
        auto mods = GetMods(value, true);
        if (!CheckModOrder(mods, error)) return false;
        for (auto& pack : value.packs) {
            if (!fs::is_regular_file(pack) || !IsResourcePack(pack)) {
                error = "Resource pack not found: " + pack;
                return false;
            }
        }
        toml::array disabled, order, packs;
        for (auto& name : value.disabledMods) disabled.push_back(name);
        for (auto& name : value.modOrder) order.push_back(name);
        for (auto& name : value.packs) packs.push_back(name);
        toml::table data{{"disabled_mods", std::move(disabled)}, {"mod_order", std::move(order)}, {"resource_packs", std::move(packs)}};
        auto temporary = Utils::CreateTemporaryFile("Acolyte/config");
        if (!temporary) {
            error = "Couldn't create settings file.";
            return false;
        }
        std::ofstream output(*temporary, std::ios::binary);
        output << data;
        output.close();
        if (!output || !MoveFileExA(temporary->c_str(), "Acolyte/config/loader.toml", MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            fs::remove(*temporary);
            error = "Couldn't save Acolyte/config/loader.toml";
            return false;
        }
        savedSettings = value;
        return true;
    }

    std::vector<std::string> FindPacks() {
        std::vector<std::string> packs;
        auto gameDirectory = fs::current_path();
        for (auto& entry : fs::directory_iterator(gameDirectory)) {
            if (entry.is_regular_file() && IsResourcePack(entry.path()) && _wcsicmp(entry.path().filename().c_str(), L"data.vra") != 0)
                packs.push_back(entry.path().filename().generic_string());
        }
        auto directory = gameDirectory / "Acolyte/packs";
        if (fs::is_directory(directory)) {
            for (auto& entry : fs::recursive_directory_iterator(directory)) {
                if (entry.is_regular_file() && IsResourcePack(entry.path()))
                    packs.push_back(fs::relative(entry.path(), gameDirectory).generic_string());
            }
        }
        std::sort(packs.begin(), packs.end());
        return packs;
    }

    void WaitForRestart() {
        char value[32]{};
        if (!GetEnvironmentVariableA("ACOLYTE_RESTART_PID", value, sizeof(value))) return;
        SetEnvironmentVariableA("ACOLYTE_RESTART_PID", nullptr);
        auto process = OpenProcess(SYNCHRONIZE, false, std::strtoul(value, nullptr, 10));
        if (!process) return;
        // Wait before main reads the saves or opens Steam again
        auto result = WaitForSingleObject(process, 30000);
        CloseHandle(process);
        if (result != WAIT_OBJECT_0) ExitProcess(1);
    }

    bool Restart(std::string& error) {
        wchar_t executable[32768]{};
        GetModuleFileNameW(nullptr, executable, 32768);
        std::wstring command = GetCommandLineW();
        auto pid = std::to_string(GetCurrentProcessId());
        SetEnvironmentVariableA("ACOLYTE_RESTART_PID", pid.c_str());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        bool started = CreateProcessW(executable, command.data(), nullptr, nullptr, false, 0, nullptr, nullptr, &startup, &process);
        if (!started) error = "Couldn't restart: Windows error " + std::to_string(GetLastError());
        SetEnvironmentVariableA("ACOLYTE_RESTART_PID", nullptr);
        if (!started) return false;
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return true;
    }
}
