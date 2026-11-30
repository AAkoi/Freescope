# Freescope UI Design System (MXO5 Chapter 4 reference)

Source of truth for the simulator visuals. Derived from `MXO5_UserManual_en_15.pdf` chapter 4 (figures 4-1, 4-5, 4-6, 4-7, 4-8) and `UI参考.png`, written in the stitch-skills `design-md` / `taste-design` format. Colors were sampled from the manual's rendered pages.

## 1. Atmosphere

A flat, matte, **cockpit-dense** instrument screen. Cool slate-blue greys frame a pure-black waveform field. There are no title bars, no outer frames, no rounded cards and no drop shadows. Panels meet edge to edge and are separated by 1 px seams. Information density is 8/10, variance 2/10 (strictly symmetric rails), motion 1/10 (static, only the waveform moves). The waveform is the loudest thing on screen; chrome stays quiet.

Canvas: 2160 x 1080 (2:1, landscape). Three horizontal bands only: toolbar (84 px), diagram area (900 px), signal bar (96 px).

## 2. Color palette

| Role | Name | Hex |
|---|---|---|
| Toolbar, status header cells, dialog header | Slate Steel | `#435561` |
| Signal bar, status body cells, menu rail, dialog rail | Deep Slate | `#323F48` |
| Dialog tiles, raised surfaces | Dusk Slate | `#313D46` |
| Dialog body, content well | Well Slate | `#232C32` |
| Tile value zone, section rail | Ink Slate | `#181F23` |
| Result table | Near-Black Slate | `#080B0C` |
| Diagram background | Pure Black | `#000000` |
| Seam, SmartGrid divider | Cool Seam | `#485861` |
| Primary accent: selected nav, Menu button, active tab underline, toggle on | Instrument Blue | `#008FF5` |
| Text primary | Snow | `#F2F5F7` |
| Text secondary | Mist | `#A8B6BF` |
| Text disabled | Fog | `#6B7A84` |
| Grid line (dotted) | Graphite | `#4A555C` |
| Grid center axis | Ash | `#7C8890` |
| Trigger marker | Cyan Pennant | `#14C8F0` |
| Cursor / zoom overlay | Pale Steel | `#A9C7E8` |
| C1 | Signal Yellow | `#FFEB00` |
| C2 | Signal Green | `#30F030` |
| C3 | Signal Orange | `#FF6A00` |
| C4 | Signal Periwinkle | `#8A94FF` |
| Math / Ref / Spec accents | Teal / Grey-Violet / Pink | `#12D6D0` / `#B8B0D8` / `#FF70C8` |

One accent color only (Instrument Blue) for chrome. Channel colors are data colors and appear only on waveform-related items. Pure white is never used for fills.

## 3. Typography

- Face: **Barlow Semi Condensed** (OFL, in `assets/fonts`). Condensed grotesque, close to the instrument's own face. Serif and wide geometric faces (Montserrat) are banned here.
- Regular for labels and axis ticks, Medium for values and titles.
- Sizes on the 2160 canvas: tiny 17 (toolbar captions, axis ticks, status cells), small 20 (tiles, nav items), body 24 (dialog values, titles), value 34 (signal bar scale).
- Numbers are right-aligned wherever they sit in a tile. Units follow the number with a thin space (`100 mV/div`, `50 Ω`).

## 4. Geometry and components

All components are square-cornered (radius 0). Outlines are 1 px seams or 2 px selection rings.

**Toolbar (y 0..84).** Buttons 92 x 84, flat Slate Steel, 1 px `#323F48` seams inside groups, with 6 px Pure Black gaps separating Undo / Redo | Measure / Zoom / Annotate / Add Spectrum | Delete / Add Cursor | Run/Stop / Preset | Gear. Icon 32 px drawn in Snow, centered 14 px from the top; caption in tiny size 8 px above the bottom. Active interactive tools get an Instrument Blue background. Run/Stop shows a green dot when running and a red square when stopped.

**Status header (right of toolbar, same band).** Cells with a 22 px Slate Steel title strip and a Deep Slate body: *Trigger* (channel chip, type, level, mode / state), *Horizontal* (time per div, position), *Acquisition* (sample rate, record length, mode, history), *Info* (bell with count badge), date/time cell and the Freescope mark. Value text is small size, two lines.

**Diagram area (y 84..984).** Edge to edge black, no frame. Dotted Graphite grid on every division (10 x 10), Ash center axes carrying 5 minor ticks per division. Y labels sit inside the diagram at the left edge in the diagram channel's color, X labels along the bottom in the same color. SmartGrid dividers are 4 px Cool Seam with a short lighter grip mark. A 30 px **Diagram Set tab** (Slate Steel with an Instrument Blue underline) plus a `+` button sits in the top-left corner. Trigger position is a Cyan Pennant triangle on the top edge. A channel position arrow with the channel name sits at the left on a dashed zero line. A trigger level arrow labelled `T` sits on the right edge. Trace: 2 px core, no halo (the halo made the old build look soft).

**Signal bar (y 984..1080).** Deep Slate. Active channel card 290 x 96: 26 px solid channel-color header (black text `C1`, minimize dash at right), body with scale in value size (`100 mV/`), bandwidth and coupling/termination in tiny size at the right, offset (`0 V`) at the bottom left. The selected card has a 2 px channel-color outline. After the cards: inactive activators 66 px wide with a 6 px color strip (`C4`, `+ Math`, `+ Ref`, `+ Spec`). At the far right a 112 px **Menu** button: Slate Steel with a hamburger icon, Instrument Blue when the menu is open.

**Menu overlay.** Opens over the diagram area; the toolbar and signal bar stay. Right rail 215 wide (y 226..984): Search field, then Vertical, Horizontal, Trigger, Acquisition, Measurement, Cursor, Spectrum, Math, Settings, Save/Recall, and Keyboard / Power at the bottom. Selected item is Instrument Blue with a Snow label. Dialog 625 wide to the left of the rail: 56 px header with title, a thin slider, a `?` and a `X`; channel tabs `C1..C4` with a 6 px channel-color strip and a green dot when enabled; a 150 px left section rail (Setup / Bandwidth / Probe / Probe Info / Other) whose selected entry has an Instrument Blue left edge; a two-column tile grid on Ink Slate. A tile is Dusk Slate: title in tiny Mist, value in body Snow right-aligned, toggles drawn as a 54 x 22 track, dropdowns with a chevron cell at the right. The Keyboard item opens a flat on-screen keyboard above the signal bar, with four rows of Slate Steel keys separated by 1 px Deep Slate seams, an Instrument Blue Enter key, Backspace, Clear, Space, and Caps. Double-tap a Text tile or toggle Keyboard to edit text.

## 5. Depth and motion

Flat. Elevation is expressed only by a lighter fill (`#435561` over `#323F48`) and 1 px seams. The only animation is the waveform and button press feedback (fill turns Instrument Blue while pressed).

## 7. Review backlog (art pass after integration)

Compared with manual figure 4-1 at 3x, round 1 matches the band layout, palette and signal-bar structure. Status after the round-2 art pass (`done` items are in the tree):

1. ~~Signal card body uses `#2A353D`~~ **done**: card body is Deep Slate `#323F48`.
2. The toolbar groups use 6 px Pure Black gaps. **done**: Undo / Redo | Measure / Zoom / Annotate / Add Spectrum | Delete / Add Cursor | Run/Stop / Preset | Gear. Drawing and hit testing share the same layout helper at every UI scale.
3. ~~Status header value text is 1 size smaller than its title strip~~ **done**: title Small, values Tiny, title strip 22 px.
4. ~~Overlapping zero-level flags stack with 22 px steps~~ **done**.
5. On-screen keyboard (manual p80). **done**: a flat dark overlay has four rows of `#435561` keys, 1 px `#323F48` seams, Backspace, Clear, Space, Caps, and Instrument Blue Enter. Double-tap a Text tile or toggle Keyboard to open it. Enter commits the live buffer, and Escape or Close dismisses it. The Keyboard nav item is blue while open.
6. ~~Spectrum diagram~~ **done**: real FFT from the model, 20 dBV dotted grid, frequency axis, peak marker with a `kHz / dBV` tag.
7. Zoom diagram. **done**: the first diagram has a translucent selection window and a magnified pane with Pale Steel framing and grips. Drag the selection to pan, drag either edge to resize, or click and drag in the magnified pane to reposition. Timebase and position labels follow `zoomScreenTime`.
8. ~~Result table tabs~~ **done**: 24 px Measure / Statistics strip, clickable; invalid values render `---` in Fog.
9. Info notification list and severity badge. **done**: a fixed-capacity 16-item model ring records Info, Warning, and Error events with elapsed timestamps and unread state. The Status Header shows unread count and highest severity. The Info cell toggles a flat popover with Clear.
10. Display, Save/Recall, and action feedback. **done**: Display includes interactive waveform and grid intensity sliders with percentage values. Save/Recall shows three slots with saved channel/timebase summaries and per-slot Save and Recall actions. Autoset, Preset, Save, and Recall show a flat toast that expires after two elapsed model seconds.

## 6. Banned

Rounded cards, gradients, glows, drop shadows, purple/neon tints, large outer margins, title bars, "SIMULATION ONLY" footers, dense sub-grids, serif or wide fonts, emoji.
