#include "core.h"
#include "Acolyte/logger.h"
#include "loader_settings.h"
#include "sdk_registry.h"
#include "gameplay_patches.h"
#include "mod_net.h"
#include "MinHook.h"
#include "windows.h"
#include <string>
#include <filesystem>
#include <algorithm>
#include <cwchar>

namespace fs = std::filesystem;

std::vector<ModManifest> loadedMods;
std::map<std::string, std::string> failedMods;
std::string modLoadError;
static Logger mainLogger("Acolyte");
static const fs::path cwd = fs::current_path();

// Could be a define but eh.
void EnsureFolder(fs::path parentPath, std::string folderName) {
    if (!fs::exists(parentPath / folderName))
        fs::create_directory(parentPath / folderName);
}

void SetFolders() {
    const fs::path acolyteFolder = cwd / "Acolyte";
    EnsureFolder(cwd, "Acolyte");
    EnsureFolder(acolyteFolder, "mods");
    EnsureFolder(acolyteFolder, "config");
    EnsureFolder(acolyteFolder, "logs");
    EnsureFolder(acolyteFolder, "packs");
}

int DisplayRiskBox() {
    HWND hWnd = GetActiveWindow();
    int msgboxID = MessageBox(
        hWnd,
        (LPCSTR)"You are about to run a modded version of Vagante!\n"\
                "Only run mods you trust, they may be malicious!",
        (LPCSTR)"Warning",
        MB_OKCANCEL | MB_ICONWARNING
    );
    return msgboxID;
}

static void LoadMod(ModManifest& manifest) {
    for (auto& dependency : manifest.dependencies) {
        if (!FindMod(loadedMods, dependency)) {
            failedMods[manifest.name] = "Requires " + dependency + ", which failed to load.";
            mainLogger.LogError("Skipping " + manifest.name + ". " + failedMods[manifest.name]);
            return;
        }
    }

    mainLogger.LogDebug("Loading " + manifest.name);
    std::vector<fs::path> dlls;
    for (auto& dll : fs::directory_iterator(manifest.manifest_path.parent_path())) {
        if (dll.is_regular_file() && _wcsicmp(dll.path().extension().c_str(), L".dll") == 0)
            dlls.push_back(dll.path());
    }
    std::sort(dlls.begin(), dlls.end());
    if (dlls.empty()) {
        failedMods[manifest.name] = "No DLLs found in the mod folder.";
        mainLogger.LogError("Skipping " + manifest.name + ". " + failedMods[manifest.name]);
        return;
    }

    for (auto& dll : dlls) {
        auto module = LoadLibraryW(dll.c_str());
        if (!module) {
            mainLogger.LogError("Could not load " + dll.generic_string() + ": Windows error " + std::to_string(GetLastError()));
            failedMods[manifest.name] = "Couldn't load " + dll.filename().string() + ".";
            if (dll != dlls.front()) {
                // Earlier DLLs can already have hooks in the game
                failedMods[manifest.name] += " Fix or disable the mod and restart to play multiplayer.";
                if (modLoadError.empty()) modLoadError = manifest.name + ": " + failedMods[manifest.name];
            }
            return;
        }
        try {
            LoadGameplayPatches(module, manifest.name + "/" + dll.filename().string());
        } catch (const std::exception& error) {
            failedMods[manifest.name] = dll.filename().string() + ": " + error.what();
            modLoadError = manifest.name + ": " + failedMods[manifest.name];
            mainLogger.LogError(modLoadError);
            return;
        }
    }
    ModNet::Enable();
    loadedMods.push_back(manifest);
}

extern "C" IMAGE_DOS_HEADER __ImageBase;

DWORD WINAPI init() {
    Loader::WaitForRestart();
    // TODO: Settings and log and cache so this warning doesn't display every time
    // It's annoying as hell
    // Not needed for now as there is only one mod, plus big notice in the GitHub
    //int boxResult = DisplayRiskBox();
    //if (boxResult == 2)
    //    return 0;
    AllocConsole(); // TODO: Read from config to not display a console, logs should still work though
    FILE* conOutStr;
    FILE* conErrStr;
    freopen_s(&conOutStr, "CONOUT$", "w", stdout);
    freopen_s(&conErrStr, "CONOUT$", "wb", stderr);

    mainLogger.Log("Acolyte has loaded.");

    SetFolders();
    Loader::ReadSettings();

    if (MH_Initialize() != MH_OK) {
        mainLogger.LogError("MinHook couldn't initialize!");
        return 0;
    }
    mainLogger.LogDebug("Attempting to init all SDK components");
    InitAllSDKComponents(); // SDK vs API vs Library go fight
    LoadGameplayPatches(reinterpret_cast<HMODULE>(&__ImageBase));

    auto loadOrder = Loader::GetMods(Loader::settings, true);
    if (!CheckModOrder(loadOrder, Loader::settingsError)) {
        mainLogger.LogError(Loader::settingsError);
        return 0;
    }

    for (auto& manifest : loadOrder) LoadMod(manifest);
    if (failedMods.empty()) mainLogger.Log("Mods loaded, have fun!");
    else mainLogger.LogWarning("Some mods failed to load. Check the Mods tab in Settings.");
    return 0;
}
