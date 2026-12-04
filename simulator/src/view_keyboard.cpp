#include "scope_view.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "ui_draw.hpp"

namespace freescope {
using namespace ui;

namespace {

enum class KeyAction { Character, Backspace, Clear, Caps, Space, Enter, Close, Negate, UnitCommit };

struct KeyboardKey {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 40;
    char character = '\0';
    const char* label = nullptr;
    KeyAction action = KeyAction::Character;
    double unitMultiplier = 1.0;
};

constexpr int kKeyboardWidth = 1760;
constexpr int kKeyboardHeight = 216;
constexpr int kKeyboardX = (kScreenW - kKeyboardWidth) / 2;
constexpr int kKeyboardY = kSignalBarY - kKeyboardHeight;
constexpr int kKeyboardRowHeight = 40;
constexpr int kKeyboardRowGap = 4;

/* Compact MXO5 Numeric + Unit Keypad geometry (UI-008). */
constexpr int kNumPadW = 540;
constexpr int kNumPadH = 264;
constexpr int kNumPadX = kDialogArea.x1 + (kDialogW - kNumPadW) / 2;
constexpr int kNumPadY = kSignalBarY - kNumPadH - 12;

std::size_t buildKeyRow(int row, std::array<KeyboardKey, 13>& keys)
{
    std::size_t count = 0;
    if(row == 0) {
        for(int i = 0; i < 10; ++i) {
            const char digit = i == 9 ? '0' : static_cast<char>('1' + i);
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, digit, nullptr, KeyAction::Character, 1.0};
        }
        keys[count++] = {0, 0, 170, kKeyboardRowHeight, '\0', "Backspace", KeyAction::Backspace, 1.0};
    }
    else if(row == 1) {
        constexpr char letters[] = "QWERTYUIOP";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, letter, nullptr, KeyAction::Character, 1.0};
        }
    }
    else if(row == 2) {
        constexpr char letters[] = "ASDFGHJKL";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 100, kKeyboardRowHeight, letter, nullptr, KeyAction::Character, 1.0};
        }
        keys[count++] = {0, 0, 150, kKeyboardRowHeight, '\0', "Clear", KeyAction::Clear, 1.0};
    }
    else {
        keys[count++] = {0, 0, 120, kKeyboardRowHeight, '\0', "Caps", KeyAction::Caps, 1.0};
        constexpr char letters[] = "ZXCVBNM";
        for(const char letter : letters) {
            if(letter == '\0') break;
            keys[count++] = {0, 0, 82, kKeyboardRowHeight, letter, nullptr, KeyAction::Character, 1.0};
        }
        keys[count++] = {0, 0, 70, kKeyboardRowHeight, ',', nullptr, KeyAction::Character, 1.0};
        keys[count++] = {0, 0, 70, kKeyboardRowHeight, '.', nullptr, KeyAction::Character, 1.0};
        keys[count++] = {0, 0, 260, kKeyboardRowHeight, '\0', "Space", KeyAction::Space, 1.0};
        keys[count++] = {0, 0, 150, kKeyboardRowHeight, '\0', "Enter", KeyAction::Enter, 1.0};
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

std::size_t buildNumericPad(ValueUnitKind unitKind, std::array<KeyboardKey, 20>& keys)
{
    std::size_t n = 0;
    constexpr int kKeyW = 84;
    constexpr int kKeyH = 48;
    constexpr int kGap = 6;
    const int x0 = kNumPadX + 14;
    const int y0 = kNumPadY + 46;

    const char digits[4][3] = {
        {'7', '8', '9'},
        {'4', '5', '6'},
        {'1', '2', '3'},
        {'-', '0', '.'},
    };
    for(int r = 0; r < 4; ++r) {
        for(int c = 0; c < 3; ++c) {
            const int x = x0 + c * (kKeyW + kGap);
            const int y = y0 + r * (kKeyH + kGap);
            const char ch = digits[r][c];
            if(ch == '-') {
                keys[n++] = {x, y, kKeyW, kKeyH, '\0', "+/-", KeyAction::Negate, 1.0};
            }
            else {
                keys[n++] = {x, y, kKeyW, kKeyH, ch, nullptr, KeyAction::Character, 1.0};
            }
        }
    }

    const int col3 = x0 + 3 * (kKeyW + kGap) + 6;
    const int col4 = col3 + 114 + kGap;
    constexpr int kActW = 114;
    keys[n++] = {col3, y0 + 0 * (kKeyH + kGap), kActW, kKeyH, '\0', "Bksp", KeyAction::Backspace, 1.0};
    keys[n++] = {col3, y0 + 1 * (kKeyH + kGap), kActW, kKeyH, '\0', "Clear", KeyAction::Clear, 1.0};
    keys[n++] = {col3, y0 + 2 * (kKeyH + kGap), kActW, kKeyH, '\0', "Cancel", KeyAction::Close, 1.0};
    keys[n++] = {col3, y0 + 3 * (kKeyH + kGap), kActW, kKeyH, '\0', "Enter", KeyAction::Enter, 1.0};

    constexpr int kUnitW = 114;
    switch(unitKind) {
        case ValueUnitKind::Voltage:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "V", KeyAction::UnitCommit, 1.0};
            keys[n++] = {col4, y0 + 1 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "mV", KeyAction::UnitCommit, 1e-3};
            keys[n++] = {col4, y0 + 2 * (kKeyH + kGap), kUnitW, kKeyH, '\0', u8"\u00B5V", KeyAction::UnitCommit, 1e-6};
            break;
        case ValueUnitKind::Time:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "s", KeyAction::UnitCommit, 1.0};
            keys[n++] = {col4, y0 + 1 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "ms", KeyAction::UnitCommit, 1e-3};
            keys[n++] = {col4, y0 + 2 * (kKeyH + kGap), kUnitW, kKeyH, '\0', u8"\u00B5s", KeyAction::UnitCommit, 1e-6};
            keys[n++] = {col4, y0 + 3 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "ns", KeyAction::UnitCommit, 1e-9};
            break;
        case ValueUnitKind::Frequency:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "MHz", KeyAction::UnitCommit, 1e6};
            keys[n++] = {col4, y0 + 1 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "kHz", KeyAction::UnitCommit, 1e3};
            keys[n++] = {col4, y0 + 2 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "Hz", KeyAction::UnitCommit, 1.0};
            break;
        case ValueUnitKind::Divisions:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "div", KeyAction::UnitCommit, 1.0};
            break;
        case ValueUnitKind::Percent:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "%", KeyAction::UnitCommit, 1.0};
            break;
        default:
            keys[n++] = {col4, y0 + 0 * (kKeyH + kGap), kUnitW, kKeyH, '\0', "Apply", KeyAction::UnitCommit, 1.0};
            break;
    }
    return n;
}

bool inRect(const lv_point_t& point, int x, int y, int width, int height)
{
    return point.x >= x && point.x < x + width && point.y >= y && point.y < y + height;
}

bool parseNumericBuffer(std::string_view text, double multiplier, double& outValue)
{
    if(text.empty()) return false;
    char buf[64]{};
    const std::size_t n = std::min(text.size(), sizeof(buf) - 1);
    for(std::size_t i = 0; i < n; ++i) buf[i] = text[i];
    buf[n] = '\0';
    char* end = nullptr;
    const double parsed = std::strtod(buf, &end);
    if(end == buf || !std::isfinite(parsed)) return false;
    outValue = parsed * multiplier;
    return std::isfinite(outValue);
}

bool matchNavSearchPage(std::string_view query, MenuPage& outPage)
{
    if(query.empty()) return false;
    char lower[32]{};
    const std::size_t n = std::min(query.size(), sizeof(lower) - 1);
    for(std::size_t i = 0; i < n; ++i) {
        lower[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(query[i])));
    }
    const std::string_view q(lower, n);
    struct Entry { const char* key; MenuPage page; };
    constexpr Entry kEntries[] = {
        {"vertical", MenuPage::Vertical}, {"ch", MenuPage::Vertical}, {"probe", MenuPage::Vertical},
        {"horizontal", MenuPage::Horizontal}, {"time", MenuPage::Horizontal}, {"zoom", MenuPage::Horizontal},
        {"trigger", MenuPage::Trigger}, {"edge", MenuPage::Trigger}, {"pulse", MenuPage::Trigger},
        {"acquisition", MenuPage::Acquisition}, {"sample", MenuPage::Acquisition}, {"average", MenuPage::Acquisition},
        {"measurement", MenuPage::Measurement}, {"freq", MenuPage::Measurement}, {"vpp", MenuPage::Measurement},
        {"cursor", MenuPage::Cursor}, {"delta", MenuPage::Cursor},
        {"spectrum", MenuPage::Spectrum}, {"fft", MenuPage::Spectrum}, {"span", MenuPage::Spectrum},
        {"math", MenuPage::Math}, {"bus", MenuPage::Bus},
        {"settings", MenuPage::Settings}, {"display", MenuPage::Settings}, {"persist", MenuPage::Settings},
        {"save", MenuPage::SaveRecall}, {"recall", MenuPage::SaveRecall}, {"slot", MenuPage::SaveRecall},
    };
    for(const auto& e : kEntries) {
        if(std::string_view(e.key).find(q) != std::string_view::npos ||
           q.find(e.key) != std::string_view::npos) {
            outPage = e.page;
            return true;
        }
    }
    return false;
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
    if(keyboardNumericMode_) {
        const int x2 = kNumPadX + kNumPadW - 1;
        const int y2 = kNumPadY + kNumPadH - 1;
        fillRect(layer, kNumPadX, kNumPadY, x2, y2, wellSlate());
        strokeRect(layer, kNumPadX, kNumPadY, x2, y2, accent(), 2);
        fillRect(layer, kNumPadX, kNumPadY, x2, kNumPadY + 36, inkSlate());
        const auto& dialog = model_.dialog();
        std::string_view title = "Numeric Input";
        if(keyboardTileIndex_ >= 0 && static_cast<std::size_t>(keyboardTileIndex_) < dialog.tiles.size()) {
            title = dialog.tiles[static_cast<std::size_t>(keyboardTileIndex_)].title.view();
        }
        drawText(layer, title, kNumPadX + 14, kNumPadY + 9, 200, font(FontSize::Tiny), textSecondary());
        drawText(layer, keyboardBuffer_.empty() ? std::string_view("0") : keyboardBuffer_.view(),
                 kNumPadX + 216, kNumPadY + 7, kNumPadW - 266, font(FontSize::Body, true),
                 textPrimary(), LV_TEXT_ALIGN_RIGHT);
        const int closeX = x2 - 38;
        fillRect(layer, closeX, kNumPadY + 5, x2 - 6, kNumPadY + 31, slateSteel());
        drawIcon(layer, Icon::Close, closeX + 16, kNumPadY + 18, textPrimary(), 0.5);

        std::array<KeyboardKey, 20> keys{};
        const std::size_t count = buildNumericPad(keyboardUnitKind_, keys);
        for(std::size_t i = 0; i < count; ++i) {
            const KeyboardKey& k = keys[i];
            const bool isAccent = k.action == KeyAction::Enter || k.action == KeyAction::UnitCommit;
            const lv_color_t fill = k.action == KeyAction::UnitCommit ? accent()
                                                                      : (isAccent ? pressedBlue() : slateSteel());
            fillRect(layer, k.x, k.y, k.x + k.width - 1, k.y + k.height - 1, fill);
            strokeRect(layer, k.x, k.y, k.x + k.width - 1, k.y + k.height - 1, deepSlate(), 1);
            if(k.character != '\0') {
                char txt[2]{k.character, '\0'};
                drawText(layer, std::string_view(txt, 1), k.x, k.y + 12, k.width,
                         font(FontSize::Body, true), textPrimary(), LV_TEXT_ALIGN_CENTER);
            }
            else if(k.label != nullptr) {
                drawText(layer, k.label, k.x + 2, k.y + 13, k.width - 4,
                         font(FontSize::Small, true), textPrimary(), LV_TEXT_ALIGN_CENTER);
            }
        }
        return;
    }

    const int x2 = kKeyboardX + kKeyboardWidth - 1;
    const int y2 = kKeyboardY + kKeyboardHeight - 1;
    fillRect(layer, kKeyboardX, kKeyboardY, x2, y2, deepSlate());
    fillRect(layer, kKeyboardX, kKeyboardY, x2, kKeyboardY + 27, wellSlate());
    const std::string_view prefix = keyboardTileIndex_ == -3 ? "Search menu: "
                                                             : (keyboardTileIndex_ == -2 ? "Target IP: " : "Label: ");
    FixedString<96> disp(prefix);
    disp.append(keyboardBuffer_.view());
    disp.append("_");
    drawText(layer, disp, kKeyboardX + 18, kKeyboardY + 5, kKeyboardWidth - 92,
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
        else if(keyboardNumericMode_) {
            if((key >= '0' && key <= '9') || key == '.' || key == '-') {
                appendKeyboardText(static_cast<char>(key));
            }
        }
        else if(key >= 32U && key <= 126U) {
            const char rawText[2]{static_cast<char>(key), '\0'};
            keyboardBuffer_.append(std::string_view(rawText, 1));
        }
        lv_obj_invalidate(keyboard_);
        refresh();
        return;
    }
    if(code != LV_EVENT_RELEASED) return;

    if(keyboardNumericMode_) {
        if(!inRect(point, kNumPadX, kNumPadY, kNumPadW, kNumPadH) ||
           inRect(point, kNumPadX + kNumPadW - 40, kNumPadY + 4, 36, 30)) {
            closeKeyboard(false);
            return;
        }
        std::array<KeyboardKey, 20> keys{};
        const std::size_t count = buildNumericPad(keyboardUnitKind_, keys);
        for(std::size_t i = 0; i < count; ++i) {
            const KeyboardKey& pressed = keys[i];
            if(!inRect(point, pressed.x, pressed.y, pressed.width, pressed.height)) continue;
            switch(pressed.action) {
                case KeyAction::Character:
                    if(pressed.character != '.' || keyboardBuffer_.view().find('.') == std::string_view::npos) {
                        appendKeyboardText(pressed.character);
                    }
                    break;
                case KeyAction::Negate: {
                    const auto v = keyboardBuffer_.view();
                    if(!v.empty() && v.front() == '-') {
                        keyboardBuffer_ = v.substr(1);
                    }
                    else {
                        Text64 next("-");
                        next.append(v);
                        keyboardBuffer_ = next;
                    }
                    break;
                }
                case KeyAction::Backspace:
                    if(!keyboardBuffer_.empty()) {
                        keyboardBuffer_ = keyboardBuffer_.view().substr(0, keyboardBuffer_.size() - 1);
                    }
                    break;
                case KeyAction::Clear: keyboardBuffer_.clear(); break;
                case KeyAction::Close: closeKeyboard(false); return;
                case KeyAction::Enter: closeKeyboard(true); return;
                case KeyAction::UnitCommit: {
                    double si = 0.0;
                    if(parseNumericBuffer(keyboardBuffer_.view(), pressed.unitMultiplier, si)) {
                        (void)model_.setTileNumericValue(keyboardTileIndex_, si);
                    }
                    closeKeyboard(false);
                    return;
                }
                default: break;
            }
            break;
        }
        lv_obj_invalidate(keyboard_);
        refresh();
        return;
    }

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
                default: break;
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
    keyboardNumericMode_ = false;
    keyboardUnitKind_ = ValueUnitKind::None;
    keyboardTileIndex_ = tileIndex;
    keyboardBuffer_ = dialog.tiles[static_cast<std::size_t>(tileIndex)].value.view();
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
    lv_obj_invalidate(nav_);
}

void ScopeView::openNumericKeypad(int tileIndex)
{
    const ValueUnitKind unit = model_.tileUnitKind(tileIndex);
    if(unit == ValueUnitKind::None) return;
    keyboardNumericMode_ = true;
    keyboardUnitKind_ = unit;
    keyboardTileIndex_ = tileIndex;
    keyboardBuffer_.clear();
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
    lv_obj_invalidate(nav_);
}

void ScopeView::openHostIpKeyboard()
{
    keyboardNumericMode_ = false;
    keyboardUnitKind_ = ValueUnitKind::None;
    keyboardTileIndex_ = -2;
    keyboardBuffer_ = hostBadge_.hostIp;
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
}

void ScopeView::openNavSearchKeyboard()
{
    keyboardNumericMode_ = false;
    keyboardUnitKind_ = ValueUnitKind::None;
    keyboardTileIndex_ = -3;
    keyboardBuffer_.clear();
    keyboardCaps_ = false;
    keyboardOpen_ = true;
    lv_obj_clear_flag(keyboard_, LV_OBJ_FLAG_HIDDEN);
    if(inputGroup_ != nullptr) lv_group_focus_obj(keyboard_);
    lv_obj_invalidate(keyboard_);
}

void ScopeView::closeKeyboard(bool commit)
{
    if(!keyboardOpen_) return;
    if(commit) {
        if(keyboardNumericMode_ && keyboardTileIndex_ >= 0) {
            double si = 0.0;
            if(parseNumericBuffer(keyboardBuffer_.view(), 1.0, si)) {
                (void)model_.setTileNumericValue(keyboardTileIndex_, si);
            }
        }
        else if(keyboardTileIndex_ >= 0) {
            model_.setTileText(keyboardTileIndex_, keyboardBuffer_.view());
        }
        else if(keyboardTileIndex_ == -2 && hostActionHandler_ != nullptr) {
            hostActionHandler_(HostUiEvent::SetHostIp, keyboardBuffer_.c_str(), hostActionContext_);
        }
        else if(keyboardTileIndex_ == -3) {
            MenuPage target = model_.page();
            if(matchNavSearchPage(keyboardBuffer_.view(), target)) {
                model_.dispatch(UiAction::SelectPage, static_cast<int>(target));
            }
            else if(!keyboardBuffer_.empty()) {
                model_.showInfoToast("No matching menu page found");
            }
        }
    }
    keyboardOpen_ = false;
    keyboardNumericMode_ = false;
    keyboardUnitKind_ = ValueUnitKind::None;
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
