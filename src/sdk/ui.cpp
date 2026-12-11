#include <Acolyte/ui.h>
#include <Acolyte/resources.h>
#include <Acolyte/utils.h>
#include <Vagante/client.h>
#include "game_memory.h"
#include <sdk_registry.h>
#include <safetyhook.hpp>
#include <new>
#include <algorithm>
#include <cmath>
#include <sstream>
#include "multiplayer/multiplayer.h"

static uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

using ButtonConstructorFn = GuiButton*(__thiscall*)(GuiButton* buttonThis, int x, int y, int w, int h, bool background, std::string text, std::string tooltip);
using CheckboxConstructorFn = GuiCheckbox*(__thiscall*)(GuiCheckbox* checkboxThis, int x, int y, bool checked, std::string text, std::string tooltip);
using SliderConstructorFn = GuiSlider*(__vectorcall*)(GuiSlider*, void*, float, float, float, float value, int x, int y, std::string label);
using SelectConstructorFn = GuiSelect*(__vectorcall*)(GuiSelect*, void*, float, float x, float y, int unusedStack);
using SetEntriesFn = void(__thiscall*)(GuiSelect*, std::vector<std::string> entries);
using LabelConstructorFn = GuiLabel*(__thiscall*)(GuiLabel* labelThis, std::string text, int x, int y);
using TextConstructorFn = GuiTextContainer*(__vectorcall*)(GuiTextContainer* textThis, int unusedEDX, float unusedXMM0, float x, float y, float width, int unusedStack);
using AddLineFn = void(__thiscall*)(GuiTextContainer* textThis, sf::Color color, sf::Style style, std::string text);
using GetDefaultFontFn = sf::Font*(__cdecl*)();
using GetGlyphFn = sf::Glyph&(__thiscall*)(sf::Font* font, uint character, uint size, bool bold, float outline);
using GetKerningFn = float(__thiscall*)(sf::Font* font, uint previous, uint character, uint size);
using ElementConstructorFn = GuiElement*(__thiscall*)(GuiElement* elementThis, GuiElementType type, int x, int y, int w, int h);
using PollActionFn = bool(__thiscall*)(GuiButton* buttonThis);
using ClientUpdateFn = void(__thiscall*)(Client* clientThis);
using GetViewFn = sf::View*(__thiscall*)(sf::RenderTarget* targetThis);
using SetViewFn = void(__thiscall*)(sf::RenderTarget* targetThis, sf::View* view);
using DrawVerticesFn = void(__thiscall*)(sf::RenderTarget* targetThis, sf::Vertex* vertices, uint count, sf::PrimitiveType type, sf::RenderStates* states);

static ButtonConstructorFn ButtonConstructor = nullptr;
static CheckboxConstructorFn CheckboxConstructor = nullptr;
static SliderConstructorFn SliderConstructor;
static SelectConstructorFn SelectConstructor;
static SetEntriesFn SetEntries;
static LabelConstructorFn LabelConstructor = nullptr;
static TextConstructorFn TextConstructor = nullptr;
static AddLineFn AddLine = nullptr;
static GetDefaultFontFn GetDefaultFont = nullptr;
static GetGlyphFn GetGlyph = nullptr;
static GetKerningFn GetKerning = nullptr;
static ElementConstructorFn ElementConstructor = nullptr;
static GetViewFn GetView = nullptr;
static SetViewFn SetView = nullptr;
static DrawVerticesFn DrawVertices = nullptr;
static sf::RenderStates* DefaultRenderStates = nullptr;
static thread_local uint drawCallCount;

static void countDrawCall(SafetyHookContext&) {
    drawCallCount++;
}

PollActionFn pOriginalPollAction = nullptr;
bool __fastcall pollActionDetour(GuiButton* buttonThis, void*) {
    bool pressed = pOriginalPollAction(buttonThis);
    if (pressed) sdk::UI::OnButtonPressed(buttonThis);
    return pressed;
}

ClientUpdateFn pOriginalClientStep = nullptr;
void __fastcall clientStepDetour(Client* clientThis, void*) {
    pOriginalClientStep(clientThis);
    sdk::UI::OnStep(clientThis, clientThis->input);
}

ClientUpdateFn pOriginalClientDestroy = nullptr;
void __fastcall clientDestroyDetour(Client* clientThis, void*) {
    sdk::UI::OnClientDestroyed(clientThis);
    pOriginalClientDestroy(clientThis);
}

void drawUIDetour(SafetyHookContext& ctx) {
    sdk::UI::OnDraw(reinterpret_cast<Client*>(ctx.esi), reinterpret_cast<sf::RenderTarget*>(ctx.edi));
}

namespace sdk::UI {
    sigslot::signal<PlayerHud&> OnDrawPlayerHud;
    sigslot::signal<GuiButton*> OnButtonPressed;
    sigslot::signal<Client*, Input*> OnStep;
    sigslot::signal<Client*, sf::RenderTarget*> OnDraw;
    sigslot::signal<Client*> OnClientDestroyed;

    GuiButton* CreateButton(int x, int y, int w, int h, std::string text, bool background) {
        auto button = ConstructGameObject<GuiButton>(moduleBaseAddress, ButtonConstructor, x, y, w, h, background, std::string{}, std::string{});
        SetText(button, std::move(text));
        return button;
    }

    GuiCheckbox* CreateCheckbox(int x, int y, std::string text, bool checked) {
        auto checkbox = ConstructGameObject<GuiCheckbox>(moduleBaseAddress, CheckboxConstructor, x, y, checked, std::string{}, std::string{});
        SetText(checkbox, std::move(text));
        return checkbox;
    }

    GuiSlider* CreateSlider(int x, int y, std::string text, float value) {
        // GuiSlider takes its value in XMM3, x and y are on the stack
        auto slider = ConstructGameObject<GuiSlider>(moduleBaseAddress, SliderConstructor, nullptr,
            0.f, 0.f, 0.f, std::clamp(value, 0.f, 1.f), x, y, std::string{});
        SetText(slider, std::move(text));
        return slider;
    }

    GuiSelect* CreateSelect(int x, int y, std::vector<std::string> entries, int selected) {
        if (selected < 0 || size_t(selected) >= entries.size()) return nullptr;
        auto select = ConstructGameObject<GuiSelect>(moduleBaseAddress, SelectConstructor, nullptr, 0.f, float(x), float(y), 0);
        SetEntries(select, std::move(entries));
        select->selected[selected] = true;
        select->cursor = select->hoverIndex = selected;
        return select;
    }

    GuiLabel* CreateLabel(int x, int y, std::string text) {
        auto label = ConstructGameObject<GuiLabel>(moduleBaseAddress, LabelConstructor, std::string{}, x, y);
        SetText(label, std::move(text));
        return label;
    }

    GuiTextContainer* CreateText(int x, int y, int width, std::string text) {
        // The constructor takes x, y and width in XMM1 through XMM3
        auto container = ConstructGameObject<GuiTextContainer>(moduleBaseAddress, TextConstructor, 0,
            0.f, float(x), float(y), float(width), 0);
        SetText(container, std::move(text));
        return container;
    }

    GuiWindow* CreatePanel(int x, int y, int w, int h, bool background) {
        auto window = ConstructGameObject<GuiWindow>(moduleBaseAddress, ElementConstructor, GuiElementType::WINDOW, x, y, w, h);
        window->vtable = reinterpret_cast<GuiElementVTable*>(moduleBaseAddress + 0x71d158);
        new (&window->elements) std::vector<GuiElement*>();
        window->hasBg = background;
        return window;
    }

    void Destroy(GuiElement* element) {
        if (!element) return;
        element->vtable->destroy(element, 1);
    }

    void AddElement(std::vector<GuiElement*>& elements, GuiElement* element) {
        elements.push_back(element);
    }

    void AddElement(GuiWindow* window, GuiElement* element) {
        AddElement(window->elements, element);
    }

    static void SetWrappedText(GuiTextContainer* container, std::string& text) {
        if (container->reverseYAnchor) container->y += container->h - 1;
        container->buffer.clear();
        container->h = 1;
        // addLine wraps text, but doesn't give blank lines their own height
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) {
                container->buffer.push_back({{}, {255, 255, 255, 255}, sf::Regular, 10.0f, 1.0f});
                container->h += 10;
                if (container->reverseYAnchor) container->y -= 10;
            }
            else AddLine(container, {255, 255, 255, 255}, sf::Regular, line);
        }
    }

    void SetText(GuiElement* element, std::string text) {
        std::string* destination;
        switch (element->type) {
        case GuiElementType::BUTTON:
            destination = &static_cast<GuiButton*>(element)->name;
            break;
        case GuiElementType::CHECKBOX:
            destination = &static_cast<GuiCheckbox*>(element)->label;
            break;
        case GuiElementType::LABEL:
            destination = &static_cast<GuiLabel*>(element)->label;
            break;
        case GuiElementType::SLIDER:
            destination = &static_cast<GuiSlider*>(element)->label;
            break;
        case GuiElementType::TEXTBOX:
            destination = &static_cast<GuiTextBox*>(element)->label;
            break;
        case GuiElementType::TEXT_CONTAINER:
            SetWrappedText(static_cast<GuiTextContainer*>(element), text);
            return;
        default:
            return;
        }
        *destination = std::move(text);
    }

    void SetTooltip(GuiElement* element, std::string text) {
        element->tooltip = text;
    }

    float GetLineWidth(sf::String& text) {
        auto font = GetDefaultFont();
        if (!font) return 0;
        float width = 0;
        uint previous = 0;
        // GuiLabel and GuiTextContainer use the default font at size 16 and half scale
        for (auto character : text.m_string) {
            width += GetKerning(font, previous, character, 16);
            if (character == '\t') width += GetGlyph(font, ' ', 16, false, 0).advance * 4;
            else width += GetGlyph(font, character, 16, false, 0).advance;
            previous = character;
        }
        return width * 0.5f;
    }

    void Action(GuiElement* element, bool down) {
        if (element->hidden || element->disabled) return;
        element->vtable->action(element, down);
    }

    void MouseAction(GuiElement* element, int x, int y, bool down, bool leftButton) {
        if (element->hidden || element->disabled) return;
        element->vtable->mouseAction(element, x, y, down, leftButton);
    }

    void Step(GuiElement* element, int mouseX, int mouseY) {
        if (element->hidden) return;
        element->vtable->step(element, mouseX, mouseY);
    }

    void AfterStep(GuiElement* element, bool leftHeld, bool rightHeld) {
        if (element->hidden) return;
        element->vtable->afterStep(element, leftHeld, rightHeld);
    }

    void Draw(GuiElement* element, sf::RenderTarget* target) {
        if (element->hidden) return;
        element->vtable->draw(element, target);
    }

    void Draw(GuiElement* element, sf::RenderTarget* target, sf::View& view) {
        sf::View previous = *GetView(target);
        SetView(target, &view);
        Draw(element, target);
        SetView(target, &previous);
    }

    bool EnableDrawCallCounter() {
        // Count at glDrawArrays, RenderTarget::draw can return before it draws anything
        static auto hook = SafetyHookMid::create(reinterpret_cast<void*>(moduleBaseAddress + 0x413FC1), countDrawCall);
        return hook.has_value();
    }

    uint GetDrawCallCount() {
        return drawCallCount;
    }

    static void DrawRectangle(sf::RenderTarget* target, sf::Vector2<float> position, sf::Vector2<float> size, sf::Color color) {
        sf::Vertex vertices[] = {
            {position, color, {}},
            {{position.x + size.x, position.y}, color, {}},
            {{position.x, position.y + size.y}, color, {}},
            {{position.x + size.x, position.y + size.y}, color, {}}
        };
        DrawVertices(target, vertices, 4, sf::TriangleStrip, DefaultRenderStates);
    }

    std::optional<sf::Rect<float>> PlayerHud::Place(sf::Rect<float> anchor, Side side, sf::Vector2<float> size, float gap) {
        if (!(size.x > 0 && size.y > 0 && gap >= 0)) return {};
        sf::Rect<float> box{anchor.left, anchor.top, size.x, size.y};
        auto movePast = [&](sf::Rect<float> other) {
            switch (side) {
            case Side::Above: box.top = other.top - size.y - gap; break;
            case Side::Below: box.top = other.top + other.height + gap; break;
            case Side::Left: box.left = other.left - size.x - gap; break;
            case Side::Right: box.left = other.left + other.width + gap; break;
            }
        };
        movePast(anchor);
        for (size_t i = 0; i < occupied.size();) {
            auto other = occupied[i++];
            if (box.left < other.left + other.width && box.left + size.x > other.left &&
                box.top < other.top + other.height && box.top + size.y > other.top) {
                movePast(other);
                // The new position can overlap a row we already checked
                i = 0;
            }
        }
        float left = view.m_center.x - view.m_size.x / 2;
        float top = view.m_center.y - view.m_size.y / 2;
        if (!(box.left >= left && box.top >= top && box.left + size.x <= left + view.m_size.x &&
              box.top + size.y <= top + view.m_size.y)) return {};
        occupied.push_back(box);
        return box;
    }

    void PlayerHud::DrawMeter(sf::Rect<float> bounds, float fraction, sf::Color fill) {
        auto& sprite = menu.healthBgSprite;
        if (!sprite.texture || !(bounds.width > 4 && bounds.height > 6) || !std::isfinite(fraction)) return;
        // hud_player and hud_player_net both draw the 122x7 fill at (18, 30)
        float u = sprite.vertices[0].texCoords.x + 16;
        float v = sprite.vertices[0].texCoords.y + 27;
        float srcX[] = {u, u + 2, u + 124, u + 126};
        float srcY[] = {v, v + 3, v + 10, v + 13};
        float right = bounds.left + bounds.width;
        float bottom = bounds.top + bounds.height;
        float dstX[] = {bounds.left, bounds.left + 2, right - 2, right};
        float dstY[] = {bounds.top, bounds.top + 3, bottom - 3, bottom};
        sf::Vertex frame[36];
        sf::Color white{255, 255, 255, 255};
        int i = 0;
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) {
                frame[i++] = {{dstX[x], dstY[y]}, white, {srcX[x], srcY[y]}};
                frame[i++] = {{dstX[x + 1], dstY[y]}, white, {srcX[x + 1], srcY[y]}};
                frame[i++] = {{dstX[x + 1], dstY[y + 1]}, white, {srcX[x + 1], srcY[y + 1]}};
                frame[i++] = {{dstX[x], dstY[y + 1]}, white, {srcX[x], srcY[y + 1]}};
            }
        }
        auto states = *DefaultRenderStates;
        states.texture = sprite.texture;
        DrawVertices(target, frame, 36, sf::Quads, &states);
        float width = std::round((bounds.width - 4) * std::clamp(fraction, 0.f, 1.f));
        if (width > 0) DrawRectangle(target, {dstX[1], dstY[1]}, {width, bounds.height - 6}, fill);
    }

    static void drawPlayerHudDetour(SafetyHookContext& ctx) {
        if (!OnDrawPlayerHud.slot_count()) return;
        // drawHud has drawn the HP and equipment here, drawMenu goes over them afterwards
        auto& menu = *reinterpret_cast<PlayerMenu*>(ctx.edi);
        auto target = reinterpret_cast<sf::RenderTarget*>(ctx.esi);
        PlayerHud hud{menu, *menu.player, target, *GetView(target)};
        hud.health = {menu.hpBarPos.x - 2, menu.hpBarPos.y - 3, 126, 13};
        hud.portrait = {menu.barSpritePos.x, menu.barSpritePos.y + 24, 16, 16};
        hud.occupied = {hud.health, hud.portrait};
        if (!menu.player->gameOver) {
            float equipmentOffsetY = *reinterpret_cast<float*>(ctx.ebp - 0x340);
            hud.equipment = sf::Rect<float>{menu.equipmentPos.x + 30, menu.equipmentPos.y + equipmentOffsetY - 7, 85, 22};
            hud.occupied.push_back(*hud.equipment);
        }
        OnDrawPlayerHud(hud);
    }

    void DrawRectangle(sf::RenderTarget* target, sf::Vector2<float> position, sf::Vector2<float> size, sf::Color color, sf::View& view) {
        auto previous = *GetView(target);
        SetView(target, &view);
        DrawRectangle(target, position, size, color);
        SetView(target, &previous);
    }

    void DrawBackdrop(sf::RenderTarget* target, sf::View& view, sf::Color color) {
        DrawRectangle(target, {view.m_center.x - view.m_size.x / 2, view.m_center.y - view.m_size.y / 2}, view.m_size, color, view);
    }

    static void DrawScrollArrow(sf::RenderTarget* target, sf::Vector2<float> position, bool down, sf::Color color) {
        for (int row = 0; row < 3; row++) {
            int width = down ? 5 - row * 2 : 1 + row * 2;
            DrawRectangle(target, {position.x - width / 2, position.y + row}, {static_cast<float>(width), 1}, color);
        }
    }

    static void DrawScrollbarFrame(sf::RenderTarget* target, sf::Texture* texture, sf::Vector2<float> position, float width, int frame) {
        float u = static_cast<float>((frame % 3) * 8);
        float v = static_cast<float>((frame / 3) * 16);
        sf::Color white = {255, 255, 255, 255};
        // Turn gui_slider's frames sideways, the bottom four pixels are empty
        sf::Vertex vertices[] = {
            {position, white, {u, v + 12}},
            {{position.x + width, position.y}, white, {u, v}},
            {{position.x, position.y + 8}, white, {u + 8, v + 12}},
            {{position.x + width, position.y + 8}, white, {u + 8, v}}
        };
        sf::RenderStates states = *DefaultRenderStates;
        states.texture = texture;
        DrawVertices(target, vertices, 4, sf::TriangleStrip, &states);
    }

    void DrawScrollbar(sf::RenderTarget* target, sf::Vector2<float> position, sf::Vector2<float> size, int firstRow, int visibleRows, int rows) {
        if (rows <= visibleRows || visibleRows <= 0 || size.x < 7 || size.y < 32) return;

        auto texture = sdk::Resources::GetTexture("gui/gui_slider.png", false);
        if (!texture) return;

        firstRow = std::clamp(firstRow, 0, rows - visibleRows);
        sf::Color active = {120, 154, 150, 255};
        sf::Color inactive = {53, 80, 84, 255};
        float centerX = position.x + static_cast<int>(size.x / 2);
        DrawScrollArrow(target, {centerX, position.y + 2}, false, firstRow > 0 ? active : inactive);
        DrawScrollArrow(target, {centerX, position.y + size.y - 5}, true, firstRow + visibleRows < rows ? active : inactive);

        position.y += 8;
        int pieces = static_cast<int>((size.y - 16) / 8);
        for (int piece = 0; piece < pieces; piece++) {
            int frame = piece == 0 ? 0 : (piece == pieces - 1 ? 2 : 1);
            DrawScrollbarFrame(target, texture, {position.x, position.y + piece * 8}, size.x, frame);
        }
        position.y += (pieces - 1) * 8 * firstRow / (rows - visibleRows);
        DrawScrollbarFrame(target, texture, position, size.x, 3);
    }

    bool PollAction(GuiButton* button) {
        return pollActionDetour(button, nullptr);
    }

    void DrawTexture(sf::RenderTarget* target, sf::Texture* texture, sf::Vector2<float> position, sf::Vector2<float> size, sf::View& view) {
        if (!texture) return;
        sf::Color white = {255, 255, 255, 255};
        float width = static_cast<float>(texture->m_size.x);
        float height = static_cast<float>(texture->m_size.y);
        sf::Vertex vertices[] = {
            {position, white, {0, 0}},
            {{position.x + size.x, position.y}, white, {width, 0}},
            {{position.x, position.y + size.y}, white, {0, height}},
            {{position.x + size.x, position.y + size.y}, white, {width, height}}
        };
        sf::RenderStates states = *DefaultRenderStates;
        states.texture = texture;
        auto previous = *GetView(target);
        SetView(target, &view);
        DrawVertices(target, vertices, 4, sf::TriangleStrip, &states);
        SetView(target, &previous);
    }

    void InitUI() {
        ButtonConstructor = reinterpret_cast<ButtonConstructorFn>(moduleBaseAddress + 0x1e4b70);
        CheckboxConstructor = reinterpret_cast<CheckboxConstructorFn>(moduleBaseAddress + 0x1e58c0);
        SliderConstructor = reinterpret_cast<SliderConstructorFn>(moduleBaseAddress + 0x1E93D0);
        SelectConstructor = reinterpret_cast<SelectConstructorFn>(moduleBaseAddress + 0x1E68F0);
        SetEntries = reinterpret_cast<SetEntriesFn>(moduleBaseAddress + 0x1E76C0);
        LabelConstructor = reinterpret_cast<LabelConstructorFn>(moduleBaseAddress + 0x1e65f0);
        TextConstructor = reinterpret_cast<TextConstructorFn>(moduleBaseAddress + 0x1EA8B0);
        AddLine = reinterpret_cast<AddLineFn>(moduleBaseAddress + 0x1EAA70);
        GetDefaultFont = reinterpret_cast<GetDefaultFontFn>(moduleBaseAddress + 0x34D8F0);
        GetGlyph = reinterpret_cast<GetGlyphFn>(moduleBaseAddress + 0x41A8A0);
        GetKerning = reinterpret_cast<GetKerningFn>(moduleBaseAddress + 0x41AA40);
        ElementConstructor = reinterpret_cast<ElementConstructorFn>(moduleBaseAddress + 0x1e64f0);
        GetView = reinterpret_cast<GetViewFn>(moduleBaseAddress + 0x414120);
        SetView = reinterpret_cast<SetViewFn>(moduleBaseAddress + 0x414530);
        DrawVertices = reinterpret_cast<DrawVerticesFn>(moduleBaseAddress + 0x413D80);
        DefaultRenderStates = reinterpret_cast<sf::RenderStates*>(moduleBaseAddress + 0x78D648);
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x1e57f0),
            &pollActionDetour, reinterpret_cast<void**>(&pOriginalPollAction));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x15e500),
            &clientStepDetour, reinterpret_cast<void**>(&pOriginalClientStep));
        Utils::CreateHook(reinterpret_cast<void*>(moduleBaseAddress + 0x14ae70),
            &clientDestroyDetour, reinterpret_cast<void**>(&pOriginalClientDestroy));
        static SafetyHookMid drawHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x163222), drawUIDetour);
        static SafetyHookMid drawPlayerHudHook = Utils::CreateMidHook(reinterpret_cast<void*>(moduleBaseAddress + 0x30F375), drawPlayerHudDetour);
        if (!pOriginalPollAction || !pOriginalClientStep || !pOriginalClientDestroy)
            Multiplayer::FailInitialization();
    }
    SDK_REGISTER(InitUI);
}
