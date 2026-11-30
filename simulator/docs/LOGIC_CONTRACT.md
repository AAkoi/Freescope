# Logic contract between ScopeModel (Codex) and the new view (Claude)

Context: the UI is being rebuilt to follow MXO5 manual chapter 4 (see `../DESIGN.md`).
The view only renders. Everything that decides behaviour belongs to `ScopeModel`.
Types shared with the view are in `src/scope_ui_state.hpp` (already written, do not edit it; if
something is missing, add a short entry to `docs/LOGIC_NOTES.md` and make the smallest additive change).

## Files you own

`src/scope_model.hpp`, `src/scope_model.cpp`, new `src/scope_dialog.cpp` (dialog builder, optional),
new `src/scope_format.hpp/.cpp`, `tests/model_tests.cpp`.
Do NOT edit `scope_view.*`, `view_*.cpp`, `ui_*`, `main.cpp`, `CMakeLists.txt`. The old `scope_view.cpp`
will not compile against your changes. It is being replaced, ignore it. Verify with plain g++ (MSYS2 mingw64),
run from `simulator/`:
`g++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc src/scope_model.cpp src/scope_format.cpp tests/model_tests.cpp -o build-tests/model_tests.exe`
(add `src/scope_dialog.cpp` if you create it), then run `build-tests/model_tests.exe`. Create `build-tests/` yourself.
Keep the model independent of LVGL. C++17, no exceptions needed, `-Wall -Wextra -Wpedantic` clean.

## 1. ChannelState (extend, keep existing field names)

Keep `name, color, waveform, voltsPerDivision, offsetDivisions (this is "Position", in div), enabled,
frequencyHz, peakToPeakVolts, phaseRadians, scaleIndex, probeRatioIndex, acCoupled, terminatedAtFiftyOhms,
bandwidthLimit`. Add:
`double offsetVolts` (the "Offset" tile, volts, signal shift), `bool invert`, `std::string label`,
`double skewSeconds`, and a coupling enum DC / AC / GND plus bandwidth enum Full / 20 MHz / 200 MHz
if you replace the booleans (then update the code that used them). Channel display names stay `"CH1".."CH4"`
in `name`; the view derives `C1..C4`.

## 2. Waveform and axis queries used by the renderer

```cpp
double ScopeModel::screenTime(double fraction) const;           // fraction 0..1 across a diagram -> seconds
double ScopeModel::sampleVoltage(std::size_t ch, double t) const; // simulated input volts at time t
double ScopeModel::displayDivisions(std::size_t ch, double volts) const;
    // divisions above the centre line: (volts + offsetVolts)/voltsPerDivision * (invert ? -1 : 1) + offsetDivisions
std::string ScopeModel::verticalTickLabel(std::size_t ch, int divisionsFromCenter) const; // "-200 mV"
std::string ScopeModel::horizontalTickLabel(int tick /*0..10*/) const;                      // "-40 ns", "0 s"
```
`screenTime` must satisfy: tick k (0..10) is at time `((k - 5) + horizontalPositionDivisions) * secondsPerDivision`
(plus trigger delay as today), so the view's tick labels and the trace agree.

Trigger behaviour (replace the free-running phase animation):
- Auto: if the trigger level is crossed by the trigger source with the selected slope, the trace is stable
  (the crossing sits at t = 0). If never crossed, it free-runs (drifting phase) and state reads "Auto".
- Normal: untriggered keeps the last trace frozen, state "Ready"; triggered shows state "Trig'd".
- Single: "Ready" until the first trigger, then freezes and the state becomes "Stop" (run flag cleared).
- Stop / Force: Stop freezes; Force triggers once.
`statusHeader().triggerState` reports exactly one of `"Stop"`, `"Trig'd"`, `"Ready"`, `"Auto"`.
Every other channel is displayed with the same time reference (shared phase offset), as on a real scope.

## 3. Queries the view calls every frame (cheap, return by value or const ref)

```cpp
StatusHeaderState statusHeader() const;
ToolbarItemState toolbarState(ToolbarCommand) const;
std::array<SignalCardState, kChannelCount> signalCards() const;
std::vector<ActivatorState> activators() const;       // {"Math"},{"Ref"},{"Spec"}; Spec.active == spectrumEnabled
const std::vector<DiagramSetState>& diagramSets() const;
std::size_t activeDiagramSet() const;
DialogState dialog() const;                           // content of the open dialog page, see section 5
std::vector<NavItemState> navItems() const;           // Vertical, Horizontal, Trigger, Acquisition, Measurement,
                                                      // Cursor, Spectrum, Math(disabled), Settings, Save/Recall
bool menuOpen() const;
ResultTableState resultTable() const;                 // add to scope_ui_state.hpp: see section 6
ZoomState zoomState() const;                          //  "
```
Do not format numbers in the view: every string above is produced by the model with the formats shown in
`scope_ui_state.hpp` comments (`"100 mV/"`, `"DC 50 Ω"` written as UTF-8, `"5 GSa/s"` ...).
Sample rate / record length in the header are simulation constants that depend on the timebase
(record length fixed 2.5 kpts, sample rate = 250 samples per div / seconds per div, formatted).
Date/time come from the system clock.

## 4. Actions

Replace `UiAction` with (legacy `SelectLayout`, `AdjustCell`, `TogglePanel` go away):

```
RunStop, AutoSetup, Single, Force,
SelectChannel(index), ToggleChannel(index),
SelectPage(index = MenuPage), SelectSection(index), ToggleMenu, CloseMenu,
TileActivate(index = tile, direction = -1/+1 step, 0 = tap),
Toolbar(index = ToolbarCommand),
SelectDiagramSet(index), AddDiagramSet, CloseDiagramSet(index)
```
plus direct methods: `dropChannel(std::size_t ch, std::size_t targetDiagram, DropZone zone)`,
`setChannelOffsetDivisions(ch, div)`, `setCursorFraction(int which, double fraction)`,
`setZoomWindow(double centerFraction, double widthFraction)`, `knobTurn(int steps)` (adjusts the active
tile of the open dialog, or vertical scale of the selected channel when the menu is closed).
Existing `setTriggerLevelVolts`, `setHorizontalPositionDivisions` stay.

Toolbar semantics: Undo/Redo walk a snapshot stack of all settings (channels, timebase, trigger, flags,
diagram sets). Measure opens page Measurement and adds a measurement. Zoom toggles the zoom window.
AddSpectrum toggles the spectrum. AddCursor toggles cursors and opens page Cursor. Delete removes the most
recently added analysis object (LIFO: measurement, cursors, spectrum, extra diagram set). Preset resets everything
including diagram sets. RunStop as before. Settings opens page Settings. Annotate: `enabled = false` for now.
`toolbarState(...).active` is true for Zoom/AddCursor/AddSpectrum/Measure while their object exists,
for RunStop while running.

## 5. Dialog content (`dialog()`)

Per-channel pages show `channelTabs = {"C1","C2","C3","C4"}`, `channelTabEnabled` = enabled flags,
`activeChannelTab` = selected channel. `SelectChannel` changes it. Tile layout is a two-column grid.
Vertical page, section Setup (must match the manual's figure):

| col,row | title | kind | value example |
|---|---|---|---|
| 0,0 | Show channel | Toggle | on/off |
| 0,1 | Vertical scale | Value | `100 mV/div` (1-2-5 steps, direction steps it) |
| 1,1 | Offset | Value | `0 V` |
| 0,2 | Position | Value | `0 div` |
| 0,3 | Coupling | Dropdown | `DC` (DC, AC, GND cycle) |
| 1,3 | Termination | Dropdown | `50 Ω` / `1 MΩ` |
| 0,4 | Invert channel | Toggle | |
| 0,5 | Label | Text | `` |
| 0,6 | Skew | Value | `0 s` |

Sections: Setup, Bandwidth (Full / 20 MHz / 200 MHz as a Dropdown plus a Toggle for limit), Probe (attenuation
1X..1000X Dropdown), Probe Info (read-only Text tiles, enabled=false), Other (Text tiles, e.g. Zero offset Action).
Other pages need sensible tiles of the same kinds with all values editable where meaningful:
Horizontal (Timebase, Position, Delay, Reference), Trigger (Source, Type=Edge, Slope, Level, Mode, Holdoff-like
Delay), Acquisition (Mode Auto/Normal/Single, Run state, History frame), Measurement (Frequency, Peak-to-peak,
RMS, Mean as Toggles + Add), Cursor (Show cursor Toggle, X1, X2, Y1, Y2, Delta), Spectrum (Show Toggle, Span,
Window Dropdown), Settings (Display mode info, Language Text, Brightness Value), SaveRecall (Save setup,
Recall setup Action tiles, a Preset slot Dropdown). `columnSpan = 2` for a tile that needs the full row.

## 6. Extra shared types

`ResultTableState` and `ZoomState` are already in `scope_ui_state.hpp`. `resultTable()` is visible whenever a measurement or the cursors exist: cells like `{"C1 f","1.000 MHz"}`,
`{"C1 Vpp","800 mV"}`, cursor `{"X1","-50 ns"}`, `{"X2","50 ns"}`, `{"Δx","100 ns"}`.

## 7. Diagram sets

Default set "Diagram Set" arranges one diagram per enabled channel in the existing order rules: 1 ch single,
2 ch left/right, 3 ch two small on the left (CH2, CH3) and CH1 on the right, 4 ch 2x2 (`masks` order = placement
order; the view places masks[0..] as top-left, bottom-left, right/top-right, bottom-right). Enabling or
disabling a channel re-flows the *auto-arranged* set; a set that was changed by `dropChannel` becomes manual
and only gets the channel added or removed (never leaves an empty diagram). `dropChannel` with
`Overlay` merges the bit into the target mask (and removes it elsewhere); Left/Right/Above/Below create a new
diagram next to the target when fewer than 4 exist. A disabled channel is removed from every mask.
`AddDiagramSet` creates "Diagram Set 2" with all enabled channels overlaid in one diagram (the old "Tab 2").

## 8. Tests

`tests/model_tests.cpp`: plain `main()` with asserts (no framework) covering: trigger state machine
(Auto/Normal/Single/Force), undo/redo, 1-2-5 scale stepping bounds, dialog tile counts and values for the
Vertical page, dropChannel rules, preset reset, `screenTime` / tick agreement. Build and run it, report the output.
