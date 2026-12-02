#include "scope_view.hpp"

#include <algorithm>
#include <array>

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {

enum class KeyAction { Character, Backspace, Clear, Caps, Space, Enter, Close };

struct KeyboardKey {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 40;
    char character = '\0';
    const char* label = nullptr;
    KeyAction action = KeyAction::Character;
};

constexpr int kKeyboardWidth = 1760;
constexpr int kKeyboardHeight = 216;
constexpr int kKeyboardX = (kScreenW - kKeyboardWidth) / 2;
constexpr int kKeyboardY = kSignalBarY - kKeyboardHeight;
constexpr int kKeyboardRowHeight = 40;
constexpr int kKeyboardRowGap = 4;

std::size_t buildKeyRow(int row, std::array<KeyboardKey, 13>& keys)
{
    std::size_t count = 0;
    if(row == 0) {
        for(int i = 0; i < 10; ++i) {
            const char digit = i == 9 ? '0' : static_cast<char>('1' + i);
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, digit, nullptr, KeyAction::Character};
        }
        keys[count++] = {0, 0, 170, kKeyboardRowHeight, '\0', "Backspace", KeyAction::Backspace};
    }
    else if(row == 1) {
        constexpr char letters[] = "QWERTYUIOP";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, letter, nullptr, KeyAction::Character};
        }
    }
    else if(row == 2) {
        constexpr char letters[] = "ASDFGHJKL";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, letter, nullptr, KeyAction::Character};
        }
        keys[count++] = {0, 0, 150, kKeyboardRowHeight, '\0', "Clear", KeyAction::Clear};
    }
    else {
        keys[count++] = {0, 0, 120, kKeyboardRowHeight, '\0', "Caps", KeyAction::Caps};
        constexpr char letters[] = "ZXCVBNM";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 82, kKeyboardRowHeight, letter, nullptr, KeyAction::Character};
        }
        keys[count++] = {0, 0, 70, kKeyboardRowHeight, ',', nullptr, KeyAction::Character};
        keys[count++] = {0, 0, 70, kKeyboardRowHeight, '.', nullptr, KeyAction::Character};
        keys[count++] = {0, 0, 260, kKeyboardRowHeight, '\0', "Space", KeyAction::Space};
        keys[count++] = {0, 0, 150, kKeyboardRowHeight, '\0', "Enter", KeyAction::Enter};
    }

    int totalWidth = static_cast<int>(count) - 1;
    for(std::size_t i = 0; i < count; ++i) totalWidth += keys[i].width;
    int x = (kScreenW - totalWidth) / 2;
    const int y = kKeyboardY + 32 + row * (kKeyboardRowHeight + kKeyboardRowGap);
    for(std::size_t i = 0; i < count; ++i) {
        keys[i].x = x;
        keys[i].y = y;
        x += keys[i].width + 1;
    }
    return count;
}

bool inRect(const lv_point_t& point, int x, int y, int width, int height)
{
    return point.x >= x && point.x < x + width && point.y >= y && point.y < y + height;
}

} // namespace

void ScopeView::keyboardInput(lv_event_t* event)
{
    auto* view = static_cast<ScopeView*>(lv_event_get_user_data(event));
    const auto code = lv_event_get_code(event);
    view->onKeyboardInput(code, pointerOf(event), lv_event_get_key(event));
}

void ScopeView::drawKeyboard(lv_layer_t* layer)
{
    const int x2 = kKeyboardX + kKeyboardWidth - 1;
    const int y2 = kKeyboardY + kKeyboardHeight - 1;
    fillRect(layer, kKeyboardX, kKeyboardY, x2, y2, deepSlate());
    fillRect(layer, kKeyboardX, kKeyboardY, x2, kKeyboardY + 27, wellSlate());
    drawText(layer, keyboardBuffer_, kKeyboardX + 18, kKeyboardY + 5, kKeyboardWidth - 92,
             font(FontSize::Small), textPrimary());
    const int closeX = x2 - 40;
    fillRect(layer, closeX, kKeyboardY + 3, x2 - 4, kKeyboardY + 24, slateSteel());
    drawIcon(layer, Icon::Close, closeX + 18, kKeyboardY + 14, textPrimary(), 0.5);

    for(int row = 0; row < 4; ++row) {
        std::array<KeyboardKey, 13> keys{};
        const std::size_t count = buildKeyRow(row, keys);
        for(std::size_t i = 0; i < count; ++i) {
            const KeyboardKey& key = keys[i];
            const bool enter = key.action == KeyAction::Enter;
            const bool caps = key.action == KeyAction::Caps && keyboardCaps_;
            const lv_color_t fill = enter ? accent() : (caps ? accent() : slateSteel());
            fillRect(layer, key.x, key.y, key.x + key.width - 1, key.y + key.height - 1, fill);
            strokeRect(layer, key.x, key.y, key.x + key.width - 1, key.y + key.height - 1,
                       deepSlate(), 1);
            if(key.character != '\0') {
                char label[2]{key.character, '\0'};
                drawText(layer, std::string_view(label, 1), key.x, key.y + 10, key.width,
                         font(FontSize::Body, true), textPrimary(), LV_TEXT_ALIGN_CENTER);
            }
            else {
                const char* label = key.label;
                if(key.action == KeyAction::Caps && keyboardCaps_) label = "CAPS";
                drawText(layer, label != nullptr ? std::string_view(label) : std::string_view{},
                         key.x + 4, key.y + 11, key.width - 8, font(FontSize::Small, true),
                         textPrimary(), LV_TEXT_ALIGN_CENTER);
            }
        }
    }
}

void ScopeView::onKeyboardInput(lv_event_code_t code, const lv_point_t& point, std::uint32_t key)
{
    if(!keyboardOpen_) return;
    if(code == LV_EVENT_KEY) {
        if(key == LV_KEY_ENTER) closeKeyboard(true);
        else if(key == LV_KEY_ESC) closeKeyboard(false);
        else if(key == LV_KEY_BACKSPACE || key == LV_KEY_DEL) {
            if(!keyboardBuffer_.empty()) keyboardBuffer_ = keyboardBuffer_.view().substr(0, keyboardBuffer_.size() - 1);
        }
        else if(key >= 32U && key <= 126U) appendKeyboardText(static_cast<char>(key));
        lv_obj_invalidate(keyboard_);
        refresh();
        return;
    }
    if(code != LV_EVENT_RELEASED) return;

    const int navHalf = (kNavArea.x2 - kNavArea.x1) / 2;
    const int keyboardNavTop = kNavArea.y2 - 84 + 6;
    if(point.x >= kNavArea.x1 && point.x < kNavArea.x1 + navHalf &&
       point.y >= keyboardNavTop && point.y < keyboardNavTop + 70) {
        toggleKeyboard();
        return;
    }

    if(inRect(point, kKeyboardX + kKeyboardWidth - 41, kKeyboardY + 2, 38, 24)) {
        closeKeyboard(false);
        return;
    }
    for(int row = 0; row < 4; ++row) {
        std::array<KeyboardKey, 13> keys{};
        const std::size_t count = buildKeyRow(row, keys);
        for(std::size_t i = 0; i < count; ++i) {
            const KeyboardKey& pressed = keys[i];
            if(!inRect(point, pressed.x, pressed.y, pressed.width, pressed.height)) continue;
            switch(pressed.action) {
                case KeyAction::Character: appendKeyboardText(pressed.character); break;
                case KeyAction::Backspace:
                    if(!keyboardBuffer_.empty()) {
                        keyboardBuffer_ = keyboardBuffer_.view().substr(0, keyboardBuffer_.size() - 1);
                    }
                    break;
                case KeyAction::Clear: keyboardBuffer_.clear(); break;
                case KeyAction::Caps: keyboardCaps_ = !keyboardCaps_; break;
                case KeyAction::Space: appendKeyboardText(' '); break;
                case KeyAction::Enter: closeKeyboard(true); break;
                case KeyAction::Close: closeKeyboard(false); break;
            }
            break;
        }
    }
    lv_obj_invalidate(keyboard_);
    refresh();
}

void ScopeView::appendKeyboardText(char value)
{
    if(value >= 'a' && value <= 'z') {
        value = keyboardCaps_ ? static_cast<char>(value - 'a' + 'A') : value;
    }
    else if(value >= 'A' && value <= 'Z' && !keyboardCaps_) {
        value = static_cast<char>(value - 'A' + 'a');
    }
    const char text[2]{value, '\0'};
    keyboardBuffer_.append(std::string_view(text, 1));
    lv_obj_invalidate(keyboard_);
}

void ScopeView::openKeyboard(int tileIndex)
{
    const auto& dialog = model_.dialog();
    if(tileIndex < 0 || static_cast<std::size_t>(tileIndex) >= dialog.tiles.size() ||
       dialog.tiles[static_cast<std::size_t>(tileIndex)].kind != TileKind::Text) return;
    keyboardTileIndex_ = tileIndex;
    keyboardBuffer_ = dialog.tiles[static_cast<std::size_t>(tileIndex)].value.view();
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
    lv_obj_invalidate(nav_);
}

void ScopeView::openHostIpKeyboard()
{
    keyboardTileIndex_ = -2;
    keyboardBuffer_ = hostBadge_.hostIp;
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
}

void ScopeView::closeKeyboard(bool commit)
{
    if(!keyboardOpen_) return;
    if(commit && keyboardTileIndex_ >= 0) {
        model_.setTileText(keyboardTileIndex_, keyboardBuffer_.view());
    }
    else if(commit && keyboardTileIndex_ == -2 && hostActionHandler_ != nullptr) {
        hostActionHandler_(HostUiEvent::SetHostIp, keyboardBuffer_.c_str(), hostActionContext_);
    }
    keyboardOpen_ = false;
    keyboardTileIndex_ = -1;
    lv_obj_add_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(diagram_);
    lv_obj_invalidate(diagram_);
    lv_obj_invalidate(nav_);
    lv_obj_invalidate(dialog_);
    refresh();
}

void ScopeView::toggleKeyboard()
{
    if(keyboardOpen_) {
        closeKeyboard(false);
        return;
    }
    if(!model_.menuOpen()) return;
    const auto findTextTile = [this]() {
        const auto& dialog = model_.dialog();
        for(std::size_t i = 0; i < dialog.tiles.size(); ++i) {
            if(dialog.tiles[i].kind == TileKind::Text && dialog.tiles[i].title == "Label") {
                return static_cast<int>(i);
            }
        }
        for(std::size_t i = 0; i < dialog.tiles.size(); ++i) {
            if(dialog.tiles[i].kind == TileKind::Text) return static_cast<int>(i);
        }
        return -1;
    };
    int tileIndex = findTextTile();
    if(tileIndex < 0) {
        model_.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
        model_.dispatch(UiAction::SelectSection, 0);
        tileIndex = findTextTile();
    }
    if(tileIndex >= 0) openKeyboard(tileIndex);
    refresh();
}

} // namespace freescope
