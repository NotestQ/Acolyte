#pragma once
#include <Acolyte/exports.h>
#include <Vagante/ui.h>
#include <sigslot/signal.hpp>
#include <string>

namespace sdk::Settings {
    struct HostSetting {
    protected:
        HostSetting() = default;
    public:
        HostSetting(const HostSetting&) = delete;
        HostSetting& operator=(const HostSetting&) = delete;
        // Set changes your local preference, Get returns the host's value while connected
        ACOLYTE_API std::string Get();
        ACOLYTE_API void Set(std::string value);
        sigslot::signal<std::string> OnChange;
    };
    ACOLYTE_API HostSetting* RegisterHostSetting(std::string name, std::string localValue);

    struct ModSettings {
        std::string name;
        GuiWindow* content = nullptr;
        // The panel owns the controls you add, use menu coordinates x 20 to 620 and y 74 to 292
        sigslot::signal<GuiWindow*> OnCreate;
        // Read your current values into the controls on the first visit each time the settings menu opens
        sigslot::signal<> OnOpen;
        // Save your settings here, Restart also calls OnApply
        sigslot::signal<> OnApply;
        std::string modName;
    };

    // Register before opening the menu, OnCreate waits until the tab is first opened
    ACOLYTE_API ModSettings* Register(std::string name);
    // Looks in the calling mod unless you give another mod's manifest name
    ACOLYTE_API ModSettings* GetByName(std::string name);
    ACOLYTE_API ModSettings* GetByName(std::string modName, std::string name);
    ACOLYTE_API bool IsOpen();
}
