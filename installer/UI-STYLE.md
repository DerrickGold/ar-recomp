# Builder UI style guide

Use this guide when adding a Builder page, control, dialog, or first-run screen. Start with the existing screen that does the closest job. Reuse its markup, styles, and interaction code. When changing a shared convention, update its implementation and this guide together.

## Give each task one home

| Destination | What belongs here |
| --- | --- |
| Play | Use the same controls for the first-run guide and regular Play page. Keep the primary action on Play as it changes from choosing a ROM to building and then **Play ActRaiser**. Float the dismissible rebuild notice over the artwork and About ActRaiser below the actions. Keep **Rebuild** beside **Play ActRaiser** while a rebuild is recommended and available, even after dismissal. Keep the logo with the Play controls. Use open sky during setup. Default to **World above the clouds** after extraction and respect an explicit scenery selection. Render undeveloped geography, with the optional ActRaiser 2 world on the far side. Keep the sky behind Big Screen artwork. Describe scenes through accessible labels and let the artwork fill its space without a caption. Respect the motion setting. Disable Play during the version check. Show the launch splash only after any rebuild decision and restore focus to Play on cancellation. |
| Setup and Build status | Use the ROM checklist for both file selection and drop results. Keep a row’s clear action inside its card. During a build, show status, actions, and stages above the expanding log. Keep navigation available. Offer the build report after failure. |
| Manage Mods | Install, list, filter, preview, enable, disable, resolve conflicts, and uninstall eligible packs. Show the active filter and how to clear it. Identify bundled, required, or externally managed content where that affects an action. Distinguish enabling a pack from using its replacements. Show the current source in the preview when another pack supplies an asset. |
| Workshop | Create and edit on desktop. **Save** keeps work in the project. **Export .o2r…** produces a shareable file. **Install in game** installs the pack and opens its type in Manage Mods. Other entry points should lead to these same flows. Mark unsaved work on the tab and corresponding overview card. Tell players when closing Builder will discard a draft. |
| Top bar | Use horizontal desktop tabs. Keep progress in the header during a build. Put the completed result on Build status and offer a compact **Play ActRaiser** action in Workshop and Manage Mods. Leave the active editor in place when a build finishes. Pair a globe with the current language’s own name. Use the same cue on Big Screen’s Play menu. |
| Builder Settings | Scenery, launch preferences, installed game and Builder versions, keyboard shortcuts, help, and project links. Expose the same preferences through the gear beside Big Screen’s language selector. Use focusable choices and return to the originating control on Back. |

Desktop and Big Screen read the same installation, availability, and conflict choices, including packs discovered through RecompLauncher. Big Screen supports playing, building, browsing files, and managing installed mods. Entering Workshop switches to the desktop authoring interface. [Builder workflows](../docs/builder-workshop.md#find-the-right-task) · [Launcher integration](../docs/desktop-packaging.md#recomplauncher)

For example, adding a new pack type gives it an entry in the existing type filter, a preview, and the applicable install and activation actions. A conflict choice or a disable action leaves the competing packs installed. Reserve removal for an explicit, confirmed uninstall.

Flag every eligible pack when a shared asset needs a decision. The **Conflicting mods** filter shows the same flagged rows. Keep source selection in the pack preview and clear the flag when a pack’s last conflict is resolved. Distinguish enabling a pack from how many of its assets are active.

In a preview, keep the asset, its inclusion control, and its source choices inside one card. Show source names only when eligible packs compete for that asset. Pair the conflict or priority color with a visible state label.

Use a native source dropdown and an **Apply** button on desktop. A controller opens a scrollable source picker with shoulder-button paging. Browsing sources keeps the current override until the player confirms a choice.

## Play artwork

Keep the Workshop overview and setup usable with the bundled sky alone. The Play page uses a cached frame from the shared action renderer with extracted sprites above it. Preserve the renderer output without additional shadows, lighting or color effects. Keep ROM-derived files in the local workshop cache.

Scale the sprite canvas and room image together. In Big Screen, check both Fillmore views with motion paused at 854 × 480 and in a wide window. The Master's feet and the centaur's hooves should meet the ground.

After changing the shared renderer, shaders, or Fillmore layer and effect settings, run `go -C installer generate ./internal/builder` from the repository root with Emscripten installed. The generator builds the offline worker dependency without a ROM. Compare both views against the same frames in the action editor.

## Size and align by purpose

| Element | Use the existing pattern |
| --- | --- |
| Page | Use `.panel`, `--workspace-width`, and `--workspace-gutter` for desktop content. The page title, toolbar, cards, and banner share an outside edge. A card supplies its own inside padding. |
| Text and color | Use `--font-ui` for controls and working text. Desktop page, section, and subsection headings start at 32, 19, and 16 CSS pixels. Keep display typography for the game identity. Use `--ink` for content, `--muted` for supporting text, and `--gold` for the primary action and focus. Pair state colors with words or symbols. |
| Buttons and fields | The desktop defaults are a 48 px minimum control height and 14 px control text. Use the shared primary, `.secondary`, `.quiet`, and `.danger` button styles. Line up the **visible control boxes** of selects, text fields, file pickers, and adjacent actions. Put help or pending-file text on its own line underneath. |
| Desktop header | Keep the translated Play action on one line. Measure the tabs, brand, actions and language controls together and move the tabs to a second row when needed. Reserve the same space across pages. |
| Desktop Setup | Show the rebuild notice alongside the heading and group the main build action with the ROM checklist. Explain translation availability on the Translations card in Workshop. |
| Workshop tools | Use short noun labels on the overview. In editors, show the project name and draft state together, then offer Import, Save, Export and Install in that order where supported. Keep destructive actions distinct. |
| Builder preferences | Use a labeled switch for a persistent on/off preference and checkboxes for individual mod and asset selections. Hide unavailable groups with their headings. |
| Big Screen buttons | Use the shared `--big-button-*` values for text size, minimum height, inset and spacing. Align the menu labels in each column and put shortcut glyphs on the trailing edge. Let longer translations wrap. Use the gold fill to distinguish Play. |
| Big Screen navigation | Keep the game title, language, and settings together where they fit. Use the same UI heading on full pages and a smaller heading in dialogs. Put Back at bottom left on full pages and in the heading of pickers. Keep Cancel beside confirmation actions. Show paging prompts only for scrollable content. |
| Controller states | Reserve the gold outline for focus. Show the current choice with a blue fill and a checkmark. Keep the highlighted mod separate from its enabled status. Pair a toggle with its value and use a chevron for a picker. |
| Compact controls | Density belongs to the group. Mod table actions use a 38 px minimum, Workshop tabs use 42 px, and translation tool icons use 32 px squares. Keep compact tools together. Use Big Screen’s scaled buttons and focus rings for controller actions. |

The shared tokens also style the standalone game-folder chooser. Change a common control there when both surfaces need the change. Desktop layout, controller layout, and desktop authoring each have a stylesheet for their own needs. [Shared controls](internal/workshopui/controls.css) · [Desktop theme](internal/builder/web/theme.css) · [Big Screen](internal/builder/web/big-screen.css) · [Translation editor](internal/builder/localization.css)

- Put related actions in one wrapping row. Use the parent’s gap for spacing and keep Play and Manage Mods together when they fit. Place a link icon directly beside its text. Let a longer translation wrap the group before shrinking its text or hit targets.
- Place each interactive element beside its peers in the markup. A ROM card can contain a select button and a separate clear button. Each gets its own hit target, accessible name, and focus stop.
- Let the **available panel width** decide when editor columns collapse. Keep the message tree beside the editor while both are usable. For repeated cards, share title and description rows so a two-line title keeps neighboring descriptions aligned.
- Give paths and filenames room to wrap. In the controller file browser the current folder has its own full-width line below the title. Keep status and actions reachable as lists, previews, and logs grow. Sticky controls use the measured header height.
- Show controls when they have a job. Hide empty scenario groups, replace keyboard hints with the active controller glyphs, and keep short success messages local to the action.
- Use [shared SVG masks](internal/builder/web/polish.css) for interface icons. Keep the wording in the translation catalog and the icon in the style sheet. Respect system reduced motion and keep control positions stable on press.
- Use `data-pad-button` on Big Screen prompts and the shared binding lookup for in-game menu hints. Keep an accessible name on every icon and the translated instruction beside L3 and R3. Keep keyboard keycaps and use text for unsupported bindings.
- The [game renderer](../src/render/button_glyph_pixels.h) supplies the transparent controller sheet. CMake and Android builds refresh it automatically. For a direct Go build after artwork changes, run `go -C installer generate -run cmd/glyphs ./internal/builder` and include the generated PNG and CSS with the change. Regeneration uses the host C compiler (`HOST_CC` or `cc`).
- Use visible labels for fields. Give compact icon actions a localized accessible name and a tooltip available on focus and hover. Keep required instructions visible. Localize interface text, including errors and glyph descriptions, while preserving names supplied by the user. [Translation toolbar](internal/builder/localization.html) · [Interface catalog](internal/interfacecatalog/messages.json)

## Match the input and the state

| When adding… | Follow this interaction |
| --- | --- |
| An installed mod | On desktop, use an Enabled checkbox and aligned action buttons. In Big Screen, give each mod one focusable row. Up and Down highlight a row. The bottom face button toggles an eligible pack, the left face button previews it, the top face button opens its actions, and the shoulders page. Show the active controller’s glyphs. Restore focus to the same mod after a refresh, or to a neighboring row if it was removed. [Mod list](internal/builder/web/mod-packs.js) · [Controller list](internal/builder/web/big-screen-customize.js) |
| A preview or confirmation | Open a labeled in-app dialog. Keep focus in the topmost dialog, give destructive confirmations a safe initial choice, and return focus on close. Back and Escape dismiss the current layer. Put one expanded audio transport per track in a music preview. For other packs show what the player can inspect, such as artwork, manual pages, or translation coverage and credits. [Confirmation](internal/builder/web/confirm.js) · [Mod preview](internal/builder/web/mod-preview.js) · [Controller navigation](internal/workshopui/big-screen.js) |
| A file operation | Keep the real file input, its label, and its native picker on desktop. In Big Screen, open the folder directly and expose parent-folder and drive navigation. Drops and picker selections use the same validation. For exports, use the shared archive saver so the desktop shell opens the system save dialog and the browser fallback downloads the file. [File inputs](internal/builder/web/file-input.js) · [ROM browser](internal/builder/web/rom-browser.js) · [Archive saver](internal/builder/web/archive-save.js) |
| Feedback or unsaved work | Validate at selection time and name the remedy, such as “Choose an Ogg Vorbis file.” Use the shared error dialog for failures a player could miss offscreen. Show progress at the action, prevent duplicate submissions, and retain inputs on failure or cancellation. Count actual changes to draft content as unsaved. Opening a menu, searching, or listening to a preview is safe exploration. [Shared feedback](internal/workshopui/feedback.js) · [Workshop publishing](internal/builder/web/workshop-publishing.js) |

## Review a change in the running Builder

Use the rows that exercise the changed surface. Compare neighboring controls at their visible edges and test the action each one performs.

| Check | What to look for |
| --- | --- |
| Desktop fit | Try 1280 × 800 and 900 × 680. For responsive navigation, also narrow to 760 px. Capture the changed page with its menu open or its longest field populated. Check for early wrapping, stray indents, page-wide horizontal scrolling, and focus rings hidden by a sticky header. |
| Big Screen fit | Try 854 × 480, 1280 × 800, and 1920 × 1080. From a focused row, reach its actions, open a dialog, scroll the content, and return with Back. Verify that glyphs stay with their labels and the footer stays reachable. |
| Content and state | Try a longer interface language such as German, a long path or pack name, and the relevant empty, populated, pending, or failed state. Switch language with an edit in progress. Verify that the selection and draft survive. |
| Actual input | Use a pointer to open a dropdown and select a **different** option. Verify the value and its effect, then repeat with the keyboard. Exercise controller actions in Big Screen. Check native-control changes in the affected host renderer (macOS WKWebView, Windows WebView2, or Linux WebKitGTK). Mac dropdowns in particular need an actual popup selection. Record which hosts and input methods were exercised. |

Run the relevant suites from the repository root. The Builder suite covers layout contracts and interaction behavior. The desktop host suite covers the first-run chooser and shell behavior. Use the running UI to check geometry and native popup selection. [Checkout launch instructions](README.md#develop-from-a-checkout) · [Builder layout tests](internal/builder/layout_test.go) · [Native renderer smoke checks](desktop-shell/smoke_enabled.go)

```sh
go -C installer test ./internal/builder ./internal/workshopui
go -C installer/desktop-shell test ./internal/host
```
