#include <Acolyte/settings.h>
#include <Acolyte/ui.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Vagante/client.h>
#include "core.h"
#include "loader_settings.h"
#include "sdk_registry.h"
#include <algorithm>
#include <span>
#include <deque>

namespace UI = sdk::UI;
namespace fs = std::filesystem;
static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);
static std::deque<sdk::Settings::ModSettings> modTabs;
static std::vector<sdk::Settings::ModSettings*> visitedTabs;
static bool open;
static Client* currentClient;
static MainMenu* mainMenu;
static GuiButton* settingsButton;
static GuiWindow* window;
static GuiWindow* listPanel;
static GuiWindow* details;
static constexpr int tabsPerPage = 4;
static constexpr int rowsPerPage = 8;
static GuiButton* tabs[tabsPerPage];
static GuiButton* rows[rowsPerPage];
static GuiCheckbox* enabled[rowsPerPage];
static GuiWindow* enabledHeading;
static GuiWindow* orderHeading;
static GuiWindow* listPage;
static GuiWindow* emptyList;
static GuiButton* tabPrevious;
static GuiButton* tabNext;
static GuiButton* previous;
static GuiButton* next;
static GuiButton* moveUp;
static GuiButton* moveDown;
static GuiButton* sort;
static GuiButton* descriptionPrevious;
static GuiButton* descriptionNext;
static GuiButton* apply;
static GuiButton* restart;
static GuiButton* back;
static GuiTextContainer* wrap;
static GuiWindow* title;
static GuiWindow* selectedRow;
static GuiWindow* state;
static GuiWindow* notice;
static GuiWindow* description;
static GuiWindow* dependencies;
static std::string noticeText;
static sf::Texture preview{};
static bool previewCreated;
static bool previewLoaded;
static LoaderSettings pending;
static std::vector<ModManifest> mods;
static std::vector<std::string> packs;
static std::vector<FancyText> descriptionLines;
static std::vector<FancyText> dependencyLines;
static int activeTab;
static int firstTab;
static int selected;
static int lastRow[2];
static int firstRow;
static int detailPage;
static GuiElement* focus;
static bool mouseLeft;
static bool mouseRight;
static sf::Vector2<float> mousePosition;

using MenuResetFn = void(__thiscall*)(MainMenu* menuThis, bool intro, bool keepMusic);
using MenuStepFn = void(__thiscall*)(MainMenu* menuThis);
using MenuDrawFn = void(__thiscall*)(MainMenu* menuThis, sf::RenderTarget* target);
using DrawBackgroundFn = void(__vectorcall*)(MainMenu* menuThis, int unusedEDX, float unusedXMM0, float unusedXMM1, float fade, sf::RenderTarget* target);
using MenuActionFn = void(__thiscall*)(MainMenu* menuThis, bool down);
using MouseHeldFn = bool(__cdecl*)(int button);
using InputActionFn = bool(__thiscall*)(Input* inputThis, InputAction action, uint controller);
using CloseWindowFn = void(__thiscall*)(sf::Window* windowThis);
static MouseHeldFn MouseHeld;
static InputActionFn ActionPressed;
static InputActionFn ActionReleased;
static InputActionFn ActionHeld;
static CloseWindowFn CloseGameWindow;
static DrawBackgroundFn DrawBackground;

static bool Contains(std::vector<std::string>& names, std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

static void RefreshPacks() {
    auto found = Loader::FindPacks();
    found.insert(found.end(), Loader::loadedPacks.begin(), Loader::loadedPacks.end());
    // Leave missing packs in the list if they're enabled so you can still turn them off
    std::erase_if(packs, [&](auto& pack) {
        return !Contains(found, pack) && !Contains(pending.packs, pack);
    });
    for (auto& pack : found) {
        if (!Contains(packs, pack)) packs.push_back(pack);
    }
}

static int RowCount() {
    return activeTab == 0 ? mods.size() : packs.size();
}

static std::string PackName(std::string filename) {
    fs::path path(filename);
    return path.stem() == "data" ? path.parent_path().filename().string() : path.stem().string();
}

static bool SettingsDiffer(LoaderSettings& other) {
    return pending.modOrder != other.modOrder || pending.packs != other.packs ||
        !std::is_permutation(pending.disabledMods.begin(), pending.disabledMods.end(), other.disabledMods.begin(), other.disabledMods.end());
}

static void UpdateActions() {
    bool changed = SettingsDiffer(Loader::savedSettings);
    apply->hidden = visitedTabs.empty() && !changed;
    restart->hidden = visitedTabs.empty() && failedMods.empty() && !SettingsDiffer(Loader::settings);
    UI::SetText(back, changed ? "Discard & back" : "Back");
}

static GuiWindow* TextArea(GuiWindow* parent, int x, int width) {
    auto area = UI::CreatePanel(x, 0, width, 0, false);
    UI::AddElement(parent, area);
    return area;
}

static std::vector<FancyText> WrapText(int width, std::string text) {
    wrap->w = width;
    UI::SetText(wrap, text);
    return std::move(wrap->buffer);
}

static void SetLines(GuiWindow* area, std::span<FancyText> lines, int scale = 1) {
    area->h = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i == area->elements.size()) {
            auto line = UI::CreateText(0, 0, area->w, "");
            line->padding = 0;
            UI::AddElement(area, line);
        }
        auto line = static_cast<GuiTextContainer*>(area->elements[i]);
        auto& entry = lines[i];
        int width = static_cast<int>(UI::GetLineWidth(entry.s) * entry.overflow * scale + 0.5f);
        line->x = area->x + (area->w - width) / 2;
        line->y = area->y + area->h;
        line->w = area->w / scale;
        line->h = static_cast<int>(entry.height);
        line->scale = static_cast<float>(scale);
        line->buffer.assign(1, entry);
        area->h += line->h * scale;
    }
    // GuiTextContainer::draw doesn't check hidden, take the spare lines out of the window
    while (area->elements.size() > lines.size()) {
        auto line = area->elements.back();
        area->elements.pop_back();
        UI::Destroy(line);
    }
}

static void SetCaption(GuiWindow* area, std::string text) {
    auto lines = WrapText(area->w, text);
    SetLines(area, lines);
}

static void PlaceText(GuiWindow* area, int y) {
    for (auto line : area->elements) line->y += y - area->y;
    area->y = y;
}

static void LayoutMenu() {
    if (activeTab < 2) {
        int count = RowCount();
        int visible = (std::min)(rowsPerPage, count);
        int pitch = rows[0]->h + 4;
        int pageHeight = count > rowsPerPage ? next->h + 4 : 0;
        int listHeight = 18 + visible * pitch + pageHeight + sort->h + 4;
        int body = listPanel->y + (listPanel->h - (std::max)(144, listHeight)) / 2;
        details->y = body;
        details->h = listPanel->y + listPanel->h - body;
        listPanel->w = count ? 224 : 576;
        PlaceText(enabledHeading, body);
        PlaceText(orderHeading, body);
        for (int i = 0; i < rowsPerPage; i++) {
            enabled[i]->y = rows[i]->y = body + 18 + i * pitch;
        }
        if (count) PlaceText(selectedRow, rows[selected - firstRow]->y + (rows[0]->h - selectedRow->h) / 2);
        int emptyActions = sort->hidden ? 0 : sort->h + 6;
        PlaceText(emptyList, listPanel->y + (listPanel->h - emptyList->h - emptyActions) / 2);
        int listEnd = rows[0]->y + visible * pitch;
        previous->y = next->y = listEnd;
        PlaceText(listPage, next->y + (next->h - listPage->h) / 2);
        moveUp->y = moveDown->y = sort->y = count ? listEnd + pageHeight + 4 : emptyList->y + emptyList->h + 6;
        sort->x = count ? 183 : (640 - sort->w) / 2;
    }
    back->x = 44;
    restart->x = 516;
    apply->x = restart->hidden ? restart->x : restart->x - 86;
    notice->x = back->x + back->w + 6;
    int noticeEnd = 596;
    if (!apply->hidden) noticeEnd = apply->x;
    else if (!restart->hidden) noticeEnd = restart->x;
    int width = noticeEnd - 6 - notice->x;
    if (notice->w != width) {
        notice->w = width;
        SetCaption(notice, noticeText);
    }
    PlaceText(notice, back->y + (back->h - notice->h) / 2);
}

static void ShowNotice(std::string text) {
    if (text.empty() && SettingsDiffer(Loader::settings)) text = "Mod and pack changes take effect after restarting.";
    noticeText = text;
    SetCaption(notice, text);
    LayoutMenu();
}

static GuiButton* AddButton(GuiWindow* parent, int x, int y, int width, std::string text) {
    auto button = UI::CreateButton(x, y, width, 16, text);
    UI::AddElement(parent, button);
    return button;
}

static bool RowEnabled(int index) {
    if (activeTab == 0) return !Contains(pending.disabledMods, mods[index].name);
    return Contains(pending.packs, packs[index]);
}

static bool RowLoaded(int index) {
    if (activeTab == 1) return Loader::loadedPacks.contains(packs[index]);
    return FindMod(loadedMods, mods[index].name) != nullptr;
}

static void ShowLines(GuiWindow* text, std::vector<FancyText>& lines, int perPage) {
    int count = static_cast<int>(lines.size());
    int page = (std::min)(detailPage, (std::max)(0, count - 1) / perPage);
    int first = page * perPage;
    SetLines(text, std::span(lines).subspan(first, (std::min)(perPage, count - first)));
}

static void CenterArrows(GuiButton* left, GuiButton* right, int center, int space) {
    int start = center - ((left->hidden ? 0 : left->w) + space + (right->hidden ? 0 : right->w)) / 2;
    left->x = start;
    right->x = start + (left->hidden ? 0 : left->w) + space;
}

static void ShowDetailPage() {
    PlaceText(title, details->y);
    PlaceText(state, title->y + title->h + 4);
    int textTop = state->y + state->h + 6;
    PlaceText(description, textTop);
    int bottom = details->y + details->h;
    int lines = (std::max)(1, (bottom - 41 - textTop) / 11);
    int lastPage = (std::max)((static_cast<int>(descriptionLines.size()) - 1) / lines, (static_cast<int>(dependencyLines.size()) - 1) / 3);
    detailPage = (std::min)(detailPage, lastPage);
    ShowLines(description, descriptionLines, lines);
    ShowLines(dependencies, dependencyLines, 3);
    int below = (std::max)(description->y + description->h, details->y + (previewLoaded ? 96 : 0)) + 8;
    PlaceText(dependencies, below);
    descriptionPrevious->y = descriptionNext->y = below;
    descriptionPrevious->hidden = detailPage == 0;
    descriptionNext->hidden = detailPage == lastPage;
    CenterArrows(descriptionPrevious, descriptionNext, 304, !descriptionPrevious->hidden && !descriptionNext->hidden ? 4 : 0);
}

static std::string LoadPreview(ModManifest& mod) {
    auto path = mod.manifest_path.parent_path() / mod.preview;
    std::error_code error;
    if (mod.preview.empty() || !fs::is_regular_file(path, error)) return {};
    sf::Image image{};
    auto filename = path.string();
    if (!sdk::Resources::LoadImageFromFile(&image, &filename)) return {};
    if (image.m_size.x != 512 || image.m_size.y != 512) return "Preview must be 512x512";
    if (!previewCreated) {
        sdk::Resources::TextureConstructor(&preview);
        previewCreated = true;
    }
    sf::Rect<int> rect{};
    previewLoaded = sdk::Resources::LoadTextureFromImage(&preview, &image, &rect);
    return {};
}

static void UpdateList() {
    int count = RowCount();
    selected = std::clamp(selected, 0, (std::max)(0, count - 1));
    firstRow = selected / rowsPerPage * rowsPerPage;
    for (int i = 0; i < rowsPerPage; i++) {
        int index = firstRow + i;
        rows[i]->hidden = enabled[i]->hidden = index >= count;
        if (index >= count) continue;
        UI::SetText(rows[i], activeTab == 0 ? mods[index].name : PackName(packs[index]));
        enabled[i]->checked = RowEnabled(index);
    }
    enabledHeading->hidden = orderHeading->hidden = selectedRow->hidden = details->hidden = count == 0;
    SetCaption(orderHeading, activeTab == 0 ? "Load order" : "Pack priority");
    previous->hidden = firstRow == 0;
    next->hidden = firstRow + rowsPerPage >= count;
    listPage->hidden = count <= rowsPerPage;
    if (!listPage->hidden) {
        CenterArrows(previous, next, rows[0]->x + rows[0]->w / 2, listPage->w);
        listPage->x = next->x - listPage->w;
        int page = firstRow / rowsPerPage + 1;
        int pages = (count + rowsPerPage - 1) / rowsPerPage;
        SetCaption(listPage, std::to_string(page) + " / " + std::to_string(pages));
    }
    moveUp->hidden = moveDown->hidden = count < 2;
    moveUp->disabled = selected == 0;
    moveDown->disabled = selected + 1 >= count;
    sort->hidden = activeTab == 0 && count < 2;
    emptyList->hidden = count != 0;
    if (!count) SetCaption(emptyList, activeTab == 0 ? "No mods installed\nPut mods in Acolyte/mods." : "No resource packs found\nPut .vra packs in Acolyte/packs, then choose Rescan.");
    LayoutMenu();
}

static void UpdateState() {
    bool loaded = RowLoaded(selected);
    bool failed = activeTab == 0 && failedMods.contains(mods[selected].name);
    std::string status = loaded ? "Loaded" : "Not loaded";
    if (failed) status = "Load failed";
    if ((loaded || failed) && !RowEnabled(selected)) status += "  /  Off next start";
    if (!loaded && !failed && RowEnabled(selected)) status += "  /  Enabled on next start";
    if (activeTab == 0 && !mods[selected].version.empty()) status = mods[selected].version + "   " + status;
    auto lines = WrapText(state->w, status);
    for (auto& line : lines) line.color = {169, 181, 169, 255};
    SetLines(state, lines);
}

static void UpdateDetails() {
    if (details->hidden) return;
    previewLoaded = false;
    if (activeTab == 0) {
        auto& mod = mods[selected];
        auto error = LoadPreview(mod);
        description->w = previewLoaded ? 208 : 320;
        auto text = mod.description;
        if (!error.empty()) text = error + "\n" + text;
        auto failed = failedMods.find(mod.name);
        if (failed != failedMods.end()) text = failed->second + "\n" + text;
        descriptionLines = WrapText(description->w, text);
        std::vector<std::string> names(mod.dependencies.begin(), mod.dependencies.end());
        std::sort(names.begin(), names.end());
        std::string list;
        for (auto& name : names) list += (list.empty() ? "" : ", ") + name;
        dependencyLines = WrapText(dependencies->w, list.empty() ? "" : "Dependencies: " + list);
    }
    else {
        auto& path = packs[selected];
        dependencyLines.clear();
        description->w = 320;
        descriptionLines = WrapText(description->w, path + "\n\nOnly files added or changed from data.vra count. If two packs change the same file, the higher pack wins.");
    }
    auto name = activeTab == 0 ? mods[selected].name : PackName(packs[selected]);
    title->w = state->w = description->w;
    auto lines = WrapText(title->w / 2, name);
    if (lines.size() == 1) SetLines(title, lines, 2);
    else SetCaption(title, name);
    UpdateState();
    detailPage = 0;
    ShowDetailPage();
}

static void SelectTab(int index) {
    if (activeTab < 2) lastRow[activeTab] = selected;
    activeTab = index;
    details->hidden = true;
    firstTab = index / tabsPerPage * tabsPerPage;
    int count = 2 + modTabs.size();
    int visible = (std::min)(tabsPerPage, count - firstTab);
    tabPrevious->hidden = firstTab == 0;
    tabNext->hidden = firstTab + tabsPerPage >= count;
    int tabWidth = visible * 120 - 8;
    int gap = 8;
    CenterArrows(tabPrevious, tabNext, 320, tabWidth + (tabPrevious->hidden ? 0 : gap) + (tabNext->hidden ? 0 : gap));
    int x = tabPrevious->x + (tabPrevious->hidden ? 0 : tabPrevious->w + gap);
    for (int i = 0; i < tabsPerPage; i++) {
        int tab = firstTab + i;
        tabs[i]->hidden = tab >= count;
        tabs[i]->x = x + i * 120;
        if (tabs[i]->hidden) continue;
        if (tab == 0) UI::SetText(tabs[i], "Mods");
        else if (tab == 1) UI::SetText(tabs[i], "Resource packs");
        else UI::SetText(tabs[i], modTabs[tab - 2].name);
        UI::SetTooltip(tabs[i], tab >= 2 ? modTabs[tab - 2].modName : "");
    }
    listPanel->hidden = index >= 2;
    for (auto& tab : modTabs)
        if (tab.content) tab.content->hidden = true;
    if (index < 2) {
        selected = lastRow[index];
        UI::SetText(sort, index == 0 ? "Sort" : "Rescan");
        UpdateList();
        UpdateDetails();
    }
    else {
        auto& tab = modTabs[index - 2];
        if (!tab.content) {
            tab.content = UI::CreatePanel(20, 74, 600, 218, false);
            UI::AddElement(window, tab.content);
            tab.OnCreate(tab.content);
        }
        tab.content->hidden = false;
        if (std::find(visitedTabs.begin(), visitedTabs.end(), &tab) == visitedTabs.end()) {
            visitedTabs.push_back(&tab);
            tab.OnOpen();
        }
    }
    UpdateActions();
    LayoutMenu();
    focus = tabs[index - firstTab];
}

static void BuildMenu() {
    window = UI::CreatePanel(0, 0, 640, 360, false);
    wrap = UI::CreateText(0, 0, 320, "");
    wrap->padding = 0;
    auto tabBar = UI::CreatePanel(40, 18, 560, 20, false);
    UI::AddElement(window, tabBar);
    tabPrevious = AddButton(tabBar, 52, 20, 24, "<");
    tabNext = AddButton(tabBar, 564, 20, 24, ">");
    for (auto& tab : tabs) tab = AddButton(tabBar, 0, 20, 112, "");
    listPanel = UI::CreatePanel(32, 64, 224, 240, false);
    UI::AddElement(window, listPanel);
    emptyList = TextArea(listPanel, 170, 300);
    enabledHeading = TextArea(listPanel, 33, 42);
    SetCaption(enabledHeading, "Enabled");
    orderHeading = TextArea(listPanel, 80, 168);
    selectedRow = TextArea(listPanel, 63, 17);
    SetCaption(selectedRow, ">");
    for (int i = 0; i < rowsPerPage; i++) {
        enabled[i] = UI::CreateCheckbox(45, 0, "");
        enabled[i]->w = 18;
        UI::AddElement(listPanel, enabled[i]);
        rows[i] = AddButton(listPanel, 80, 0, 168, "");
    }
    previous = AddButton(listPanel, 80, 0, 32, "<");
    next = AddButton(listPanel, 216, 0, 32, ">");
    listPage = TextArea(listPanel, 0, 54);
    moveUp = AddButton(listPanel, 45, 0, 64, "Move up");
    moveDown = AddButton(listPanel, 113, 0, 66, "Move down");
    sort = AddButton(listPanel, 183, 0, 65, "Sort");

    details = UI::CreatePanel(264, listPanel->y, 328, listPanel->h, false);
    UI::AddElement(window, details);
    title = TextArea(details, 268, 320);
    state = TextArea(details, 268, 320);
    description = TextArea(details, 268, 320);
    dependencies = TextArea(details, 352, 236);
    descriptionPrevious = AddButton(details, 268, 0, 32, "<");
    descriptionNext = AddButton(details, 304, 0, 32, ">");
    notice = TextArea(window, 130, 294);
    back = AddButton(window, 44, 320, 80, "Back");
    apply = AddButton(window, 430, 320, 80, "Apply");
    restart = AddButton(window, 516, 320, 80, "Restart game");
}

static void ClearMainMenuHighlight(MainMenu* menu) {
    for (auto element : menu->guiElements) element->hover = false;
    menu->guiCursor.target = nullptr;
}

static void OpenSettings() {
    if (!currentClient || !currentClient->mainMenu->open) return;
    if (!window) BuildMenu();
    pending = Loader::savedSettings;
    mods = Loader::GetMods(pending, false);
    packs = pending.packs;
    RefreshPacks();
    selected = lastRow[0] = lastRow[1] = 0;
    open = true;
    visitedTabs.clear();
    mainMenu->hasFocus = false;
    ClearMainMenuHighlight(mainMenu);
    mouseLeft = MouseHeld(0);
    mouseRight = MouseHeld(1);
    SelectTab(0);
    ShowNotice(Loader::settingsError);
}

static void SaveOrder() {
    if (activeTab == 0) {
        pending.modOrder.clear();
        for (auto& mod : mods) pending.modOrder.push_back(mod.name);
    }
    else {
        auto enabledPacks = pending.packs;
        pending.packs.clear();
        for (auto& pack : packs) {
            if (Contains(enabledPacks, pack)) pending.packs.push_back(pack);
        }
    }
}

static void SelectRow(int index) {
    if (index == selected) return;
    selected = index;
    UpdateList();
    UpdateDetails();
}

static void CheckEnabled(int i) {
    int index = firstRow + i;
    if (enabled[i]->hidden || enabled[i]->checked == RowEnabled(index)) return;
    auto& list = activeTab == 0 ? pending.disabledMods : pending.packs;
    auto& name = activeTab == 0 ? mods[index].name : packs[index];
    if (Contains(list, name)) std::erase(list, name);
    else list.push_back(name);
    if (activeTab == 1) SaveOrder();
    if (index != selected) SelectRow(index);
    else {
        UpdateState();
        ShowDetailPage();
    }
    UpdateActions();
    ShowNotice("");
}

static bool ApplySettings() {
    std::string error;
    if (!Loader::SaveSettings(pending, error)) {
        ShowNotice(error);
        return false;
    }
    for (auto tab : visitedTabs) tab->OnApply();
    UpdateActions();
    ShowNotice(SettingsDiffer(Loader::settings) ? "Saved. Restart to load these changes." : "Settings saved.");
    return true;
}

static void GoBack() {
    open = false;
    mainMenu->hasFocus = true;
}

static void ButtonPressed(GuiButton* button) {
    if (button == settingsButton) {
        OpenSettings();
        return;
    }
    if (!open) return;
    if (button == back) {
        GoBack();
        return;
    }
    if (button == apply) {
        ApplySettings();
        return;
    }
    if (button == restart) {
        if (!ApplySettings()) return;
        std::string error;
        if (Loader::Restart(error))
            CloseGameWindow(reinterpret_cast<sf::Window*>(currentClient->window));
        else ShowNotice(error);
        return;
    }
    if (button == tabPrevious || button == tabNext) {
        SelectTab(button == tabNext ? firstTab + tabsPerPage : firstTab - tabsPerPage);
        return;
    }
    for (int i = 0; i < tabsPerPage; i++) {
        if (button != tabs[i]) continue;
        if (activeTab != firstTab + i) SelectTab(firstTab + i);
        return;
    }
    if (activeTab >= 2) return;
    if (button == descriptionPrevious || button == descriptionNext) {
        detailPage += button == descriptionPrevious ? -1 : 1;
        ShowDetailPage();
        if (button->hidden) focus = detailPage ? descriptionPrevious : descriptionNext;
        return;
    }
    if (button == previous || button == next) {
        SelectRow(button == previous ? firstRow - rowsPerPage : firstRow + rowsPerPage);
        focus = rows[selected - firstRow];
        return;
    }
    for (int i = 0; i < rowsPerPage; i++) {
        if (button == rows[i]) {
            SelectRow(firstRow + i);
            focus = rows[i];
            return;
        }
    }
    if (button == moveUp || button == moveDown) {
        int other = selected + (button == moveUp ? -1 : 1);
        if (activeTab == 0) std::swap(mods[selected], mods[other]);
        else std::swap(packs[selected], packs[other]);
        selected = other;
        SaveOrder();
    }
    else if (button == sort) {
        if (activeTab == 0) {
            std::string error;
            auto name = mods[selected].name;
            if (!SortMods(mods, error)) {
                ShowNotice(error);
                return;
            }
            auto entry = std::find_if(mods.begin(), mods.end(), [&](auto& mod) { return mod.name == name; });
            selected = static_cast<int>(entry - mods.begin());
            SaveOrder();
        }
        else {
            auto name = packs.empty() ? "" : packs[selected];
            RefreshPacks();
            auto entry = std::find(packs.begin(), packs.end(), name);
            if (entry != packs.end()) selected = static_cast<int>(entry - packs.begin());
            UpdateList();
            UpdateDetails();
            return;
        }
    }
    else return;
    UpdateList();
    if (button->disabled) focus = rows[selected - firstRow];
    UpdateActions();
    ShowNotice("");
}

static void OnButtonPressed(GuiButton* button) {
    try {
        ButtonPressed(button);
    }
    catch (fs::filesystem_error& error) {
        if (notice) ShowNotice(error.what());
    }
}

static bool KeyPressed(Input* input, sf::Keyboard::Key key) {
    return input->keys.size() > static_cast<uint>(key) && input->keys[key] && !input->prevKeys[key];
}

static bool KeyReleased(Input* input, sf::Keyboard::Key key) {
    return input->keys.size() > static_cast<uint>(key) && !input->keys[key] && input->prevKeys[key];
}

static bool ControllerAction(Input* input, InputAction action, InputActionFn check) {
    for (uint i = 0; i < input->controllers.size(); i++) {
        if (input->controllers[i].enabled && check(input, action, i)) return true;
    }
    return false;
}

static void GetControls(GuiWindow* panel, std::vector<GuiElement*>& controls) {
    for (auto element : panel->elements) {
        if (element->hidden || element->disabled) continue;
        if (element->type == GuiElementType::WINDOW) GetControls(static_cast<GuiWindow*>(element), controls);
        else if (element->type == GuiElementType::BUTTON || element->type == GuiElementType::CHECKBOX ||
            element->type == GuiElementType::SELECT || element->type == GuiElementType::SLIDER || element->type == GuiElementType::TEXTBOX)
            controls.push_back(element);
    }
}

static void MoveFocus(std::vector<GuiElement*>& controls, int dx, int dy) {
    auto from = focus;
    if (dy && activeTab < 2) {
        for (int i = 0; i < rowsPerPage; i++) {
            if (from != rows[i] && from != enabled[i]) continue;
            int index = firstRow + i + dy;
            if (index < 0 || index >= RowCount()) break;
            SelectRow(index);
            int row = selected - firstRow;
            focus = from == rows[i] ? static_cast<GuiElement*>(rows[row]) : enabled[row];
            return;
        }
    }
    if (dy && from->type == GuiElementType::SELECT) {
        auto select = static_cast<GuiSelect*>(from);
        int row = int(select->hoverIndex) + dy;
        if (row >= 0 && size_t(row) < select->entries.size()) {
            select->hoverIndex = row;
            return;
        }
    }
    if (dx && from->type == GuiElementType::SLIDER) {
        auto slider = static_cast<GuiSlider*>(from);
        slider->value = std::clamp(slider->value + dx / 11.0f, 0.0f, 1.0f);
        slider->doAction = true;
        return;
    }
    // Stay in the same row or column if there's another control in it
    int bestLane = INT_MAX, bestDistance = INT_MAX, bestOffset = INT_MAX;
    for (auto to : controls) {
        int x = (to->x + to->w / 2) - (from->x + from->w / 2);
        int y = (to->y + to->h / 2) - (from->y + from->h / 2);
        if (dy ? y * dy <= 0 : x * dx <= 0) continue;
        int lane = dy ? (to->x >= from->x + from->w || from->x >= to->x + to->w) : (y != 0);
        int distance = std::abs(dy ? y : x);
        int offset = std::abs(dy ? x : y);
        if (std::tie(lane, distance, offset) < std::tie(bestLane, bestDistance, bestOffset)) {
            bestLane = lane;
            bestDistance = distance;
            bestOffset = offset;
            focus = to;
        }
    }
}

static void StepSettings(Client* client, Input* input) {
    currentClient = client;
    if (!open) return;
    if (KeyPressed(input, sf::Keyboard::Escape) || ControllerAction(input, ACTION_PAUSE, ActionPressed)) {
        GoBack();
        return;
    }
    auto position = mainMenu->mousePos;
    std::vector<GuiElement*> controls;
    GetControls(window, controls);
    if (controls.empty()) return;
    std::stable_sort(controls.begin(), controls.end(), [](auto first, auto second) {
        int firstY = first->y + first->h / 2;
        int secondY = second->y + second->h / 2;
        return firstY == secondY ? first->x < second->x : firstY < secondY;
    });
    if (std::find(controls.begin(), controls.end(), focus) == controls.end()) focus = controls.front();
    bool left = MouseHeld(0);
    bool right = MouseHeld(1);
    bool mouseChanged = position.x != mousePosition.x || position.y != mousePosition.y || left != mouseLeft || right != mouseRight;
    GuiElement* mouseFocus = nullptr;
    for (auto element : controls) {
        if (mouseChanged && position.x >= element->x && position.x < element->x + element->w &&
            position.y >= element->y && position.y < element->y + element->h) mouseFocus = element;
        element->hover = false;
    }
    if (mouseFocus) focus = mouseFocus;
    mousePosition = position;
    auto beforeKeys = focus;
    if (KeyPressed(input, sf::Keyboard::Up) || ControllerAction(input, ACTION_UP, ActionPressed)) MoveFocus(controls, 0, -1);
    if (KeyPressed(input, sf::Keyboard::Down) || ControllerAction(input, ACTION_DOWN, ActionPressed)) MoveFocus(controls, 0, 1);
    if (KeyPressed(input, sf::Keyboard::Left) || ControllerAction(input, ACTION_LEFT, ActionPressed)) MoveFocus(controls, -1, 0);
    if (KeyPressed(input, sf::Keyboard::Right) || ControllerAction(input, ACTION_RIGHT, ActionPressed)) MoveFocus(controls, 1, 0);
    if (KeyPressed(input, sf::Keyboard::Tab)) {
        auto it = std::find(controls.begin(), controls.end(), focus);
        focus = it == controls.end() || ++it == controls.end() ? controls.front() : *it;
    }
    if (focus != beforeKeys && activeTab < 2) {
        for (int i = 0; i < rowsPerPage; i++) {
            if (focus != rows[i] && focus != enabled[i]) continue;
            SelectRow(firstRow + i);
            break;
        }
    }
    focus->hover = true;
    auto select = focus->type == GuiElementType::SELECT ? static_cast<GuiSelect*>(focus) : nullptr;
    uint row = select ? select->hoverIndex : 0;
    UI::Step(window, static_cast<int>(position.x), static_cast<int>(position.y));
    // GuiSelect::step reads the row under the mouse even when we moved there with a controller
    if (select && mouseFocus != select) select->hoverIndex = row;
    if (left != mouseLeft) UI::MouseAction(window, static_cast<int>(position.x), static_cast<int>(position.y), left, true);
    if (right != mouseRight) UI::MouseAction(window, static_cast<int>(position.x), static_cast<int>(position.y), right, false);
    mouseLeft = left;
    mouseRight = right;
    if (KeyPressed(input, sf::Keyboard::Return) || ControllerAction(input, ACTION_MELEE, ActionPressed)) UI::Action(focus, true);
    if (KeyReleased(input, sf::Keyboard::Return) || ControllerAction(input, ACTION_MELEE, ActionReleased)) UI::Action(focus, false);
    bool held = input->keys[sf::Keyboard::Return] || ControllerAction(input, ACTION_MELEE, ActionHeld);
    UI::AfterStep(window, left || held, right);
    if (activeTab < 2) {
        for (int i = 0; i < rowsPerPage; i++) CheckEnabled(i);
    }
    // Poll after the window finishes using its children, a tab callback can add more controls
    for (auto element : controls) {
        if (element->type == GuiElementType::BUTTON && UI::PollAction(static_cast<GuiButton*>(element))) break;
    }
}

static void DrawSettings(Client*, sf::RenderTarget* target) {
    if (!open || !window) return;
    auto& view = mainMenu->view;
    UI::DrawBackdrop(target, view, {14, 23, 55, 213});
    UI::Draw(window, target, view);
    auto tab = tabs[activeTab - firstTab];
    UI::DrawRectangle(target, {float(tab->x + 6), float(tab->y + tab->h + 1)}, {float(tab->w - 12), 1}, {143, 167, 148, 255}, view);
    if (!details->hidden && previewLoaded) UI::DrawTexture(target, &preview, {492, float(details->y)}, {96, 96}, view);
}

static void DestroySettings(Client*) {
    open = false;
    UI::Destroy(window);
    UI::Destroy(wrap);
    window = nullptr;
    wrap = nullptr;
    if (previewCreated) sdk::Resources::TextureDestructor(&preview);
    previewCreated = previewLoaded = false;
    for (auto& tab : modTabs) tab.content = nullptr;
    currentClient = nullptr;
    mainMenu = nullptr;
    settingsButton = nullptr;
}

MenuResetFn pOriginalSettingsMenuReset;
void __fastcall settingsMenuResetDetour(MainMenu* menuThis, void*, bool intro, bool keepMusic) {
    pOriginalSettingsMenuReset(menuThis, intro, keepMusic);
    mainMenu = menuThis;
    if (settingsButton) return;
    auto options = menuThis->optionsButton;
    settingsButton = UI::CreateButton(options->x, options->y + 20, options->w, options->h, "Mod settings");
    menuThis->exitButton->y += 20;
    auto exit = std::find(menuThis->guiElements.begin(), menuThis->guiElements.end(), menuThis->exitButton);
    menuThis->guiElements.insert(exit, settingsButton);
}

MenuStepFn pOriginalSettingsMenuStep;
void __fastcall settingsMenuStepDetour(MainMenu* menuThis, void*) {
    if (open) menuThis->hasFocus = false;
    pOriginalSettingsMenuStep(menuThis);
    // MainMenu::step highlights the selected button even if the menu lost focus
    if (open) ClearMainMenuHighlight(menuThis);
}

MenuDrawFn pOriginalSettingsMenuDraw;
void __fastcall settingsMenuDrawDetour(MainMenu* menuThis, void*, sf::RenderTarget* target) {
    if (open && menuThis == mainMenu) {
        // Keep the caravan scene, MainMenu::draw adds the title and buttons after drawBackground
        DrawBackground(menuThis, 0, 0, 0, 1, target);
        return;
    }
    pOriginalSettingsMenuDraw(menuThis, target);
}

MenuStepFn pOriginalSettingsMenuDown;
void __fastcall settingsMenuDownDetour(MainMenu* menuThis, void*) {
    if (!settingsButton) {
        pOriginalSettingsMenuDown(menuThis);
        return;
    }
    if (menuThis->directionPressedThisFrame[1] || !menuThis->hasFocus) return;
    menuThis->directionPressedThisFrame[1] = true;
    if (menuThis->cursorIndex + 1 < menuThis->guiElements.size()) menuThis->cursorIndex++;
}

MenuActionFn pOriginalSettingsMenuAction;
void __fastcall settingsMenuActionDetour(MainMenu* menuThis, void*, bool down) {
    if (!settingsButton || !menuThis->hasFocus || (!menuThis->skipIntro && menuThis->introTimer < 400)) {
        pOriginalSettingsMenuAction(menuThis, down);
        return;
    }
    if (!menuThis->fadingOut && menuThis->cursorIndex < menuThis->guiElements.size())
        UI::Action(menuThis->guiElements[menuThis->cursorIndex], down);
}

namespace sdk::Settings {
    ModSettings* Register(std::string name) {
        auto modName = Loader::GetCallingModName();
        if (name.empty() || modName.empty()) return nullptr;
        if (auto tab = GetByName(modName, name)) return tab;
        auto& tab = modTabs.emplace_back();
        tab.name = name;
        tab.modName = modName;
        return &tab;
    }

    ModSettings* GetByName(std::string name) {
        return GetByName(Loader::GetCallingModName(), name);
    }

    ModSettings* GetByName(std::string modName, std::string name) {
        for (auto& tab : modTabs) {
            if (tab.modName == modName && tab.name == name) return &tab;
        }
        return nullptr;
    }

    bool IsOpen() { return open; }

    void InitSettings() {
        MouseHeld = reinterpret_cast<MouseHeldFn>(moduleBaseAddress + 0x42BC20);
        ActionPressed = reinterpret_cast<InputActionFn>(moduleBaseAddress + 0x1FB430);
        ActionReleased = reinterpret_cast<InputActionFn>(moduleBaseAddress + 0x1FB490);
        ActionHeld = reinterpret_cast<InputActionFn>(moduleBaseAddress + 0x1FB3F0);
        CloseGameWindow = reinterpret_cast<CloseWindowFn>(moduleBaseAddress + 0x42BD80);
        DrawBackground = reinterpret_cast<DrawBackgroundFn>(moduleBaseAddress + 0x2A4BA0);
        UI::OnButtonPressed.connect(&OnButtonPressed);
        UI::OnStep.connect(&StepSettings);
        UI::OnDraw.connect(&DrawSettings);
        UI::OnClientDestroyed.connect(&DestroySettings);
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2A6550),
            &settingsMenuResetDetour, reinterpret_cast<void**>(&pOriginalSettingsMenuReset));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2A4390),
            &settingsMenuStepDetour, reinterpret_cast<void**>(&pOriginalSettingsMenuStep));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2A5B50),
            &settingsMenuDrawDetour, reinterpret_cast<void**>(&pOriginalSettingsMenuDraw));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2A67D0),
            &settingsMenuDownDetour, reinterpret_cast<void**>(&pOriginalSettingsMenuDown));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x2A6810),
            &settingsMenuActionDetour, reinterpret_cast<void**>(&pOriginalSettingsMenuAction));
    }
    SDK_REGISTER(InitSettings);
}
