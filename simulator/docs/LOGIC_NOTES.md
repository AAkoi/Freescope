# ScopeModel handoff

- The contract signatures are implemented as written. `setTileText()` commits text for the Label and Language tiles. Cursor indices are zero-based for both `setCursorFraction()` and `cursorYVolts()`. The spectrum span and window getters expose the settings to the renderer. Read-only channel access replaces the old mutable accessor, and channel selection goes through `dispatch()`.
- `SelectPage` opens the menu. `SelectChannel` selects a tab without changing visibility. Tile indices are zero-based in `dialog().tiles`. A tap focuses a Value or Text tile, advances a Dropdown, flips a Toggle, or invokes an Action. A closed-menu knob turn steps the selected channel's vertical scale.
- Auto and Normal capture on the next positive `advance()` when the periodic source crosses the level. The crossing anchors every channel at the same time reference. Display offset, inversion, and position are applied in `displayDivisions()`. Force immediately captures one frame at the free-running phase and completes a pending Single. Run/Stop retains the selected mode.
- History keeps 64 simulated captures. Selecting an older frame stops acquisition. Undo and redo restore settings, including a selected history frame while it remains buffered. Preset resets the acquisition history and can be undone for settings. Save/Recall uses three in-memory slots that survive Preset.
- A new Diagram Set opens as an overlay. A drop makes it manual. Side drops only encode ordering in the shared masks, with Left/Above inserting before the target and Right/Below after it. Re-enabled channels append to manual sets. A set has zero masks when all channels are hidden. The default set stays available.
- Measure adds one result group per selected channel. The four measurement toggles apply to all groups. Zoom uses its own toggle and the Delete stack covers measurements, cursors, spectrum, and extra diagram sets.
- Sample rate and record length use the contract's simulation values (250 samples/div and 2.5 kpts). The legacy synthetic pulse shape is retained, with measurements derived from its measured extrema and duty cycle. Bandwidth, termination, and probe attenuation are UI settings. Spectrum span/window are exposed for rendering, with no FFT in the model. Language and brightness values are stored for the view. The desktop target will need to link `scope_format.cpp` and `scope_dialog.cpp` when the replacement view is integrated.

## Public ScopeModel API

```cpp
ScopeModel();

const std::array<ChannelState, kChannelCount>& channels() const;
const ChannelState& selectedChannel() const;
std::size_t selectedChannelIndex() const;
MenuPage page() const;
CaptureMode captureMode() const;
bool isRunning() const;
std::size_t triggerSource() const;
bool triggerRisingEdge() const;
double triggerLevelVolts() const;
double triggerDelaySeconds() const;
double secondsPerDivision() const;
double horizontalPositionDivisions() const;
bool cursorsEnabled() const;
double cursorOneFraction() const;
double cursorTwoFraction() const;
double cursorYVolts(int which) const;
bool spectrumEnabled() const;
double spectrumSpanHz() const;
SpectrumWindow spectrumWindow() const;
std::uint64_t historyIndex() const;
MeasurementValues measurements() const;
bool measurementEnabled(std::size_t index) const;

double screenTime(double fraction) const;
double sampleVoltage(std::size_t ch, double t) const;
double displayDivisions(std::size_t ch, double volts) const;
std::string verticalTickLabel(std::size_t ch, int divisionsFromCenter) const;
std::string horizontalTickLabel(int tick) const;

StatusHeaderState statusHeader() const;
ToolbarItemState toolbarState(ToolbarCommand command) const;
std::array<SignalCardState, kChannelCount> signalCards() const;
std::vector<ActivatorState> activators() const;
const std::vector<DiagramSetState>& diagramSets() const;
std::size_t activeDiagramSet() const;
DialogState dialog() const;
std::vector<NavItemState> navItems() const;
bool menuOpen() const;
ResultTableState resultTable() const;
ZoomState zoomState() const;

void dispatch(UiAction action, int index = 0, int direction = 0);
void advance(double elapsedSeconds);
void dropChannel(std::size_t ch, std::size_t targetDiagram, DropZone zone);
void setChannelOffsetDivisions(std::size_t ch, double divisions);
void setCursorFraction(int which, double fraction);
void setZoomWindow(double centerFraction, double widthFraction);
void knobTurn(int steps);
void setTriggerLevelVolts(double volts);
void setHorizontalPositionDivisions(double divisions);
void setTileText(int index, std::string_view value);
```
