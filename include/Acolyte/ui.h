#pragma once
#include <Vagante/ui.h>
#include <Acolyte/exports.h>
#include <sigslot/signal.hpp>
#include <optional>

namespace sdk::UI {
    enum class Side { Above, Below, Left, Right };

    struct PlayerHud {
        PlayerMenu& menu;
        ::Player& player;
        sf::RenderTarget* target;
        sf::View view;
        sf::Rect<float> health;
        sf::Rect<float> portrait;
        std::optional<sf::Rect<float>> equipment; // Hidden on game-over
        std::vector<sf::Rect<float>> occupied;

        // Reserves the space for this draw, returns empty if it won't fit on that side
        ACOLYTE_API std::optional<sf::Rect<float>> Place(sf::Rect<float> anchor, Side side, sf::Vector2<float> size, float gap = 1);
        // Uses this player's HP frame, the bounds need to be wider than 4 and taller than 6
        ACOLYTE_API void DrawMeter(sf::Rect<float> bounds, float fraction, sf::Color fill);
    };

    ACOLYTE_API extern sigslot::signal<PlayerHud&> OnDrawPlayerHud;
    // Create elements from OnResourceInitialized or OnStep
    ACOLYTE_API GuiButton* CreateButton(int x, int y, int w, int h, std::string text, bool background = true);
    ACOLYTE_API GuiCheckbox* CreateCheckbox(int x, int y, std::string text, bool checked = false);
    // Slider values run from 0 to 1
    ACOLYTE_API GuiSlider* CreateSlider(int x, int y, std::string text, float value = 0);
    // Give at least one entry, selected is its index
    ACOLYTE_API GuiSelect* CreateSelect(int x, int y, std::vector<std::string> entries, int selected = 0);
    ACOLYTE_API GuiLabel* CreateLabel(int x, int y, std::string text);
    ACOLYTE_API GuiTextContainer* CreateText(int x, int y, int width, std::string text);
    ACOLYTE_API GuiWindow* CreatePanel(int x, int y, int w, int h, bool background = true);

    // Only use this for an unattached element, the window or menu deletes the ones you added to it
    ACOLYTE_API void Destroy(GuiElement* element);
    // Elements keep their absolute coordinates when added to a window
    ACOLYTE_API void AddElement(std::vector<GuiElement*>& elements, GuiElement* element);
    ACOLYTE_API void AddElement(GuiWindow* window, GuiElement* element);
    ACOLYTE_API void SetText(GuiElement* element, std::string text);
    ACOLYTE_API float GetLineWidth(sf::String& text);
    ACOLYTE_API void SetTooltip(GuiElement* element, std::string text);

    ACOLYTE_API void Action(GuiElement* element, bool down);
    // Mouse coordinates are in the current view, the menu handles focus and hit testing
    ACOLYTE_API void MouseAction(GuiElement* element, int x, int y, bool down, bool leftButton);
    ACOLYTE_API void Step(GuiElement* element, int mouseX, int mouseY);
    ACOLYTE_API void AfterStep(GuiElement* element, bool leftHeld, bool rightHeld);
    ACOLYTE_API void Draw(GuiElement* element, sf::RenderTarget* target);
    ACOLYTE_API void Draw(GuiElement* element, sf::RenderTarget* target, sf::View& view);
    ACOLYTE_API void DrawBackdrop(sf::RenderTarget* target, sf::View& view, sf::Color color);
    ACOLYTE_API void DrawRectangle(sf::RenderTarget* target, sf::Vector2<float> position, sf::Vector2<float> size, sf::Color color, sf::View& view);
    ACOLYTE_API void DrawScrollbar(sf::RenderTarget* target, sf::Vector2<float> position, sf::Vector2<float> size, int firstRow, int visibleRows, int rows);
    ACOLYTE_API void DrawTexture(sf::RenderTarget* target, sf::Texture* texture, sf::Vector2<float> position, sf::Vector2<float> size, sf::View& view);
    // Call once before counting draw calls
    ACOLYTE_API bool EnableDrawCallCounter();
    // Read before and after drawing in the same callback to count its draws, including child elements
    ACOLYTE_API uint GetDrawCallCount();
    ACOLYTE_API bool PollAction(GuiButton* button);

    // Fires when PollAction reports a press, including on the game's own buttons
    // Don't use this to destroy a button in NetMenu::guiElements, NetMenu::step can still write its alphaModifier this frame
    // If you need to destroy it just leave it, NetMenu::~NetMenu deletes it with the other buttons
    ACOLYTE_API extern sigslot::signal<GuiButton*> OnButtonPressed;
    ACOLYTE_API extern sigslot::signal<Client*, Input*> OnStep;
    ACOLYTE_API extern sigslot::signal<Client*, sf::RenderTarget*> OnDraw;
    ACOLYTE_API extern sigslot::signal<Client*> OnClientDestroyed;
}
