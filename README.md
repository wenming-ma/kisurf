# KiSurf

**An AI-native PCB editor built on KiCad.**

KiSurf is an exploration of what KiCad could feel like if AI were designed into the
entire electronics design workflow from the beginning.

The goal is not to bolt a chatbot onto an EDA tool, wrap KiCad with an external MCP
server, or ship a thin plugin that can only see a narrow slice of the project. KiSurf
aims to make AI a first-class collaborator inside the schematic and PCB editing
experience itself.

## Vision

Modern PCB design is deeply contextual. Good decisions depend on schematic topology,
component intent, power domains, stackup constraints, net classes, layout geometry,
library choices, DRC/ERC results, manufacturing limits, revision history, and the
engineer's current task.

Most AI integrations only see fragments of that world.

KiSurf is built around a different premise: the assistant should understand the
active project as a living engineering workspace. It should be able to follow the
design as it changes, reason across schematic and board data, notice risks early,
and collaborate with the engineer in real time.

## Core Interaction: Suggest, Accept, Materialize

The core product goal is to make the next reasonable engineering step visible and
easy to accept.

KiSurf should feel like working with a senior hardware partner who is watching the
same schematic and PCB you are working on. As the engineer designs, the system
continuously proposes the next useful action. If the suggestion is right, the
engineer can accept it with a lightweight confirmation, similar to pressing Tab to
accept a coding suggestion, and the proposed work immediately materializes in the
schematic editor or PCB editor.

This is not just a chat response. A good suggestion should be represented as a
reviewable edit in the actual design workspace: a component placed on the
schematic, a net connection generated, a footprint positioned on the board, or a
route previewed and applied.

The ideal loop is:

1. KiSurf observes the current design context.
2. KiSurf suggests the next concrete design action.
3. The engineer reviews the suggestion in place.
4. The engineer accepts it with one action.
5. The schematic or PCB updates immediately.

## Two Agent Workflows

KiSurf has two separate AI workflows that share underlying editor context,
preview, validation, and operation infrastructure, but serve different product
roles.

### Chat Agent

The Chat Agent is the user-directed workflow. The engineer opens the Agent pane,
describes a goal, and the model uses KiSurf tools to complete tasks ranging from
small queries to multi-step PCB edits.

This workflow is similar to using Codex for code, but the target environment is a
schematic or PCB editor instead of a source tree. The Chat Agent can inspect the
workspace on demand, call Python script tools, and lower composite helpers into
typed atomic operations. Chat edits act directly on the live board without an
Accept step. When an edit enters KiCad's undo history, the engineer can use
Undo or ask the agent to call `kisurf_undo`. An execution ID identifies a tool
call; it is not a board version that can be restored.

### Next Action Agent

The Next Action Agent is the ambient background workflow. It observes the
engineer's live editor state and proposes the next useful action directly in the
workspace, without requiring the engineer to start a chat.

This agent is implemented as a unified, LLM-mediated runtime rather than a
provider chain that directly emits suggestions. Once a semantic editor event is
opened, the LLM participates in the decision loop:

1. Observe the current workspace.
2. Decide whether to attempt a Next Action.
3. Call tools that generate candidates or mutate hidden shadow state.
4. Render and validate the hidden attempt.
5. Review the result and publish, retry, roll back, or abandon.

Placement, routing, and auto-filling / refilling are work states inside this one
runtime. They are not separate agents, separate frameworks, or direct native
publishers.

Suggestions must be tied to the editor revision, selection, tool state, and
viewport that produced them, so stale suggestions can be expired when the
engineer moves on. The current branch implements the foundation for
preview-first, token-gated Next Action suggestions; production quality
autonomous placement, routing, and auto-filling/refilling workflows are still in
progress.

## What AI-Native Means

For KiSurf, "AI-native" means the AI is part of the editor's core workflow, not an
afterthought.

- **Deep project awareness**: the assistant can reason over schematic symbols,
  footprints, nets, constraints, board geometry, rule checks, and design history.
- **Workflow-level collaboration**: AI support spans schematic capture, constraint
  definition, component selection, PCB placement, routing review, manufacturing
  checks, and documentation.
- **Real-time design context**: suggestions are based on the current state of the
  user's project, not a stale export or disconnected prompt.
- **Engineer-in-control editing**: the AI proposes, explains, and previews changes;
  the engineer decides what becomes part of the design.
- **One-action acceptance**: useful suggestions are not trapped in text; they can
  become concrete schematic or PCB edits after engineer approval.
- **Native interaction surfaces**: assistance should appear where the work happens:
  inspectors, canvases, rule editors, design review panels, command palettes, and
  contextual workflows.

## Not Just a Plugin

KiSurf is intentionally not centered on a plugin-style AI assistant.

A plugin can be useful, but it is usually limited by what the host application
chooses to expose. A truly AI-native PCB editor needs richer access to the internal
design model, editing state, validation pipeline, and user intent.

KiSurf's long-term direction is therefore deeper integration with KiCad's design
environment, so AI can participate across the full path from idea to manufactured
board.

## Example Capabilities

KiSurf is early, but these are the kinds of workflows it is meant to support:

### Schematic Design

- Suggest which components should be added next based on circuit intent,
  electrical requirements, library availability, and surrounding design context.
- Place schematic symbols in reasonable locations so the circuit structure remains
  readable as it grows.
- Generate net connections between components and explain the intended electrical
  relationship.
- Review the schematic continuously for missing pull-ups, suspicious power
  connections, inconsistent decoupling, or unclear signal intent.

### PCB Design

- Suggest footprint placement based on schematic relationships, connector
  orientation, signal flow, power integrity, thermal zones, mechanical boundaries,
  and routing pressure.
- Preview board-level placement changes directly on the PCB canvas before they are
  accepted.
- Propose and apply routing actions, from local trace completion to broader routing
  plans, while respecting constraints and manufacturability.
- Review PCB layout changes continuously instead of waiting for a final DRC pass.

### Design Review and Documentation

- Explain why a design rule violation matters and propose concrete, reviewable
  fixes.
- Help define design constraints from the schematic, datasheets, interface
  standards, and board-level intent.
- Generate and maintain engineering documentation from the actual project state.

## Design Principles

- **Hardware correctness comes first.** AI should reduce engineering risk, not hide
  it behind confident prose.
- **Suggestions must be inspectable.** Every proposed change should be explainable,
  reviewable, and reversible.
- **Accepting a suggestion should do real work.** The product should move beyond
  advice and turn approved suggestions into concrete, visible editor actions.
- **The editor remains deterministic.** AI can assist decisions, but the underlying
  project model must stay explicit and auditable.
- **Context beats chat.** The most valuable assistant is the one that understands
  what the engineer is doing without forcing constant manual prompting.
- **KiCad compatibility matters.** KiSurf builds on KiCad's ecosystem rather than
  replacing the open EDA foundation that already exists.

## Roadmap

The project is at the beginning. A possible early roadmap:

1. Establish the KiCad-based development foundation.
2. Define the AI-native architecture and integration boundaries.
3. Build a project context layer that can represent schematic, PCB, rules, symbols,
   footprints, and design state in a form useful for AI reasoning.
4. Prototype the suggest-accept-materialize interaction loop inside the editor.
5. Add schematic workflows for component selection, symbol placement, and automatic
   net generation.
6. Add PCB workflows for footprint placement, layout guidance, and automatic
   routing assistance.
7. Develop a reviewable change system for AI-suggested edits.

## Status

KiSurf is currently a developer-preview branch with a first AI-native workflow
slice implemented. It is not a finished PCB layout/routing assistant yet, but
the current branch can build PCB and schematic editors with the Chat Agent pane,
model-provider wiring, model tool interfaces, semantic panel state, preview-only
Next Action suggestion plumbing, and observability logs.

## Direct Use Status

Short answer: you can try the current Agent workflow as a developer preview, but
it is not the finished AI-native product yet.

Currently implemented:

- Agent pane in PCB and schematic editors.
- OpenAI-compatible provider path with default base URL
  `https://sub2api.wenming-dev.org/v1`.
- Agent pane `Model...` settings entry for OpenAI-compatible base URL, model,
  and API key configuration, with API keys stored in the local platform secret
  store instead of project files or shell setup.
- Anthropic-compatible provider kind reserved in settings UI and persistence;
  runtime request handling for Anthropic is not implemented yet.
- Explicit offline stub mode with `KISURF_AI_PROVIDER=stub`.
- Shared Python worker/SDK and typed atomic operations. Chat scripts edit the
  current board. Next Action can try edits in a hidden session with a journal,
  checkpoints, rollback, rendering, and validation before proposing a change.
- PCB geometry attempts seed their shadow with board items, including tracks,
  vias, zones, shapes, footprints, and pads. Table-fill attempts work from the
  dialog draft rather than a cloned board. In PCB Table Properties, Tab accepts
  into the draft; OK applies it and Cancel discards it.
- Python worker cells stream structured SDK events while they are running, and
  those events are recorded in the Agent activity timeline for inspection.
- Python SDK composite helpers such as via rings and annular zones lower into
  typed atomic operations instead of model-facing bespoke PCB tools.
- Model-facing tools for on-demand workspace observation, current-board item
  queries, Python script execution, validation, execution inspection, native
  Undo, local text memory search, and guarded semantic UI
  actions.
- Legacy model-facing composite/script tools such as
  `script_run_operation_bundle`, `pcb_fill_via_matrix`, and direct
  `pcb_create_*` tools are no longer exposed; complex editing goes through
  `kisurf_run_script`, which can compose any number of supported atomic operations.
- Session typed properties are inspectable and replayable: property patches
  merge into shadow-board state, invalid zone property patches are rejected
  before journal append, and accepted via/track/zone/shape property changes use
  native KiCad setters instead of geometry patching.
- Chat Agent mutations execute directly against the live board. Edits that use
  KiCad's undo history can be undone with the native Undo action; the Agent
  does not add an extra commit per request or tool. Next Action remains preview/accept
  gated: hidden attempts are reviewed before publication, and user-visible
  edits are applied only through runtime accept.
- In Chat, `kisurf_run_validation` and Python's `session.run_validation()` run
  the same read-only, whole-board native DRC. A completed check reports the
  total findings even when only a page is returned. A missing or failed checker
  returns a failure, not a clean board. Geometry-only checks belong to session
  attempts, not the live-board DRC.
- LLM-mediated Next Action runtime for activity-triggered suggestions. Raw editor
  events are first coalesced into semantic events; every semantic Next Action
  episode then runs through decision, hidden attempt, render/validation, LLM
  review, and publish/abandon steps.
- Next Action tools can generate placement, routing, and panel-fill candidates,
  but these tools cannot publish user-visible previews on their own. A preview is
  surfaced only after the LLM review step returns a publish decision.
- Published Next Action previews carry runtime provenance, preview lease, and
  accept-token metadata. Runtime accept validates the token/lease/context before
  applying the reviewed edit objects through the guarded accept path.
- PCB accept replay runs native DRC against the reconstructed preview-board
  state before touching the live board; stale sessions still fail hard instead
  of rebasing automatically.
- Footprint session facts now expose reference/value identity, and typed
  `pcb.set_item_properties` patches can update those identity fields through
  journal replay.
- Active-routing route-to-anchor previews can target a semantic anchor directly;
  if the model omits the start anchor, KiSurf uses the current
  `tool.routing.start` anchor from the routing context.
- Active footprint-placement contexts expose semantic placement candidate anchors
  around the cursor, giving the model deterministic named points for placement
  previews instead of pixel guessing.
- Visual reads in active footprint-placement contexts automatically highlight
  placement candidate anchors, so the model sees layout choices without
  repeating visual directives.
- Anchor-focus operation previews render lightweight PCB canvas markers, giving
  semantic anchor choices a visible non-mutating board preview.
- Visual-frame diagnostics that report why pixels are unavailable instead of
  returning only an empty frame.
- Routing visual reads automatically carry render directives for the active
  route net/layer and routing anchors, so the model sees the intended visual
  focus without restating it on every frame request.
- User activity records for commands, selection, movement, and mouse clicks,
  including click coordinates, button, and modifier details.
- Agent observability log for user input, model input/output, tool calls, tool
  results, suggestions, and recent semantic panel state.
- Native semantic self-test surface for Agent pane controls and state, including
  a guarded bridge for model-requested Agent pane UI actions that cannot bypass
  human accept confirmation.

Still in progress:

- Full GUI smoke verification in the current environment.
- Broader in-memory canvas visual capture coverage and richer editor semantic
  trees beyond the Agent pane.
- Production-level autonomous placement/routing workflows.
- Model settings UI edge-case polish and production credential-store fallback
  handling.

## Quickstart: Agent Preview

Build the developer targets:

```powershell
cmd.exe /S /C '"C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 && cmake --build out\build\x64-release --target pcbnew --config Release && cmake --build out\build\x64-release --target eeschema --config Release'
```

Configure the provider from inside the editor:

1. Open `AI -> Model Settings...`, or click `Model...` in the Agent pane.
2. Select an existing profile, or click **New profile** to keep the current
   endpoint and credentials available for switching back.
3. Choose `OpenAI-compatible`. The endpoint must accept Chat Completions
   (`POST /chat/completions` relative to the Base URL).
4. Set the base URL, exact model ID, and API key. Leave **Context length** empty for
   automatic discovery, or enter a positive token count to override it. Clear a
   previously saved number to switch that profile to automatic discovery.
5. Press OK. The next Chat request or Next Action episode uses the selected
   profile; switching profiles does not redirect a request already in flight.

The default OpenAI-compatible endpoint is
`https://sub2api.wenming-dev.org/v1` with model `gpt-5.5`. API keys are stored
through the local platform secret store and are not written to project files.
Normal Agent runtime configuration is loaded from Model Settings; OpenAI API
key, base URL, and model environment variables are not used as default runtime
credentials. Use `KISURF_AI_PROVIDER=stub` only when you deliberately want the
offline deterministic provider.
Automatic discovery reads the configured endpoint's model catalog once on
profile activation. Both agents use 200,000 tokens until an exact model match
reports a window; an unavailable catalog is not a chat error. Compaction
starts at 80% of the window, counting model output tokens only.
The `Anthropic-compatible` option is visible for future switching, but this
developer-preview branch only implements OpenAI-compatible runtime calls.

**Gemini via Antigravity Tools.** Use an OpenAI-compatible profile with the
local proxy's Base URL (for example, `http://127.0.0.1:8045/v1`), its proxy
API key, and a Gemini model ID from that proxy. No CC Switch endpoint or
Google account token is needed in KiSurf. The proxy handles the upstream
Google account.

To verify generation, open **New Chat** and send `Reply only OK. Do not use
tools.` Look for a model reply, not just a successful `GET /v1/models`:
the catalog can list a model even when the upstream account cannot use it.
If generation returns `Project ... not found or deleted`, use Antigravity
Tools' account action to fetch the project ID again. If that action cannot
obtain a project, check the Google account's Antigravity access there;
changing KiSurf's context window will not resolve a missing upstream project.

With multiple Antigravity accounts, selecting an account in the app does not
pin ordinary API requests to it. Test the exact model ID against the intended
account first. If that succeeds but ordinary chat still hits another account,
create a proxy **User Token** restricted to the tested account and model. Save
that token as the API key in a separate KiSurf profile with the same model ID
and verify it from Chat. Other profiles and the proxy's global routing can
stay unchanged.

For offline deterministic testing:

```powershell
Set-Item Env:KISURF_AI_PROVIDER 'stub'
```

Launch one of the built editors:

```powershell
.\tools\run_from_build.ps1 -BuildDir .\out\build\x64-release -App pcbnew
.\tools\run_from_build.ps1 -BuildDir .\out\build\x64-release -App eeschema
```

Do not launch the build-tree `.exe` files directly unless you have already
synced runtime DLLs into the build tree. On Windows, direct double-click launch
can fail with a missing `kicommon.dll` system-error dialog because sibling build
directories are not on the process PATH. If you prefer direct executable launch,
run `.\tools\post_build.ps1 -BuildDir .\out\build\x64-release -SyncBuildTree`
after building to copy runtime DLLs into the build output directories.

Open the Agent pane from `AI -> Agent`, type a request, and press Send. If no
API key is saved in Model Settings, the Agent reports a configuration diagnostic
instead of silently falling back to stub mode.

## Verification

The current branch has been checked with native common tests for provider
configuration, Agent pane semantics, workspace/context tooling, observability,
and editor target builds. The Agent pane also exposes a native semantic self-test
surface so core controls and state can be verified without relying on external
desktop automation.

For the direct-use developer preview path, run:

```powershell
$build = Resolve-Path .\out\build\x64-release
$env:KICAD_RUN_FROM_BUILD_DIR = '1'
$runtime = .\tools\run_from_build.ps1 -BuildDir $build -App qa_common -DryRun
$env:PATH = ($runtime.path_dirs + $env:PATH) -join ';'
& "$build\qa\tests\common\qa_common.exe" --run_test=AiDirectUseSmoke
```

For a full Windows build-tree regression, first build all targets in Visual
Studio. Use a fresh PowerShell session with the build-tree DLLs on `PATH` as
above. The CLI tests need [their Python dependencies](qa/tests/requirements.txt)
in CMake's test interpreter, and Cairo's DLL directory for CairoSVG. The AI
script worker may use a different Python: its interpreter must be able to
import `google.protobuf`. When using an isolated `PYTHONUSERBASE`, install the
dependencies for **each** interpreter in its own version-specific site directory.

```powershell
$env:KICAD_STOCK_DATA_HOME = $build.Path
$env:CAIROCFFI_DLL_DIRECTORIES = ($runtime.path_dirs | Where-Object {
    Test-Path (Join-Path $_ 'cairo-2.dll')
} | Select-Object -First 1)
$env:KICAD_QA_DATA_PATH = (Resolve-Path qa/data).Path
$env:KICAD_CONFIG_HOME = Join-Path $env:TEMP ("kisurf-qa-" + [guid]::NewGuid())
Copy-Item qa/data/config $env:KICAD_CONFIG_HOME -Recurse -ErrorAction Stop
$env:KICAD_CACHE_HOME = Join-Path $env:KICAD_CONFIG_HOME 'cache'
$env:KICAD_CONFIG_HOME_IS_QA = '1'
$env:KISURF_AI_MODEL_CONFIG_PATH = Join-Path $env:KICAD_CONFIG_HOME 'qa-model.json'
# The QA library tables also reference the version 9 symbol path.
$env:KICAD9_SYMBOL_DIR = (Resolve-Path qa/data/libraries).Path
$env:KICAD10_SYMBOL_DIR = $env:KICAD9_SYMBOL_DIR
ctest --test-dir $build -C Release -j1
```

The QFP wizard test needs the **development** Python bindings in its own
plugin environment, not in the Chat worker. The stable 0.9.3 wheel lacks the
`WizardInfo` export used by this fixture. A verified build is
[kicad-python 0.10.0.dev0 at 224f78a1](https://gitlab.com/kicad/code/kicad-python/-/tree/224f78a1db4e5ba2dfbd3b1ff52b4e2cad145733).
Use that checkout's pinned KiCad submodule and its
[build instructions](https://gitlab.com/kicad/code/kicad-python/-/blob/224f78a1db4e5ba2dfbd3b1ff52b4e2cad145733/COMPILING.md)
on Linux or WSL. Use the portable `*-py3-none-any.whl` from `poetry build`.

Before running the full CTest command above on Windows 10.99, set
`KICAD_CACHE_HOME` as shown and set `$wheel` to the path of the portable
wheel you built. Prepare the environment the plugin manager will use:

```powershell
$wizard = Join-Path $env:KICAD_CACHE_HOME 'KiCad/10.99/python-environments/org.kicad.generators.qfp'
py -3.13 -m venv $wizard
& "$wizard/Scripts/python.exe" -m pip install $wheel
& "$wizard/Scripts/python.exe" qa/data/pcbnew/wizards/qfp_wizard/qfp.py --get-info --lang en_US
```

The probe must return the identifier `org.kicad.generators.qfp.qfp` and its
parameters. A native test warning about no available wizards means the
integration was **not** verified.

For GUI smoke, launch PCB Editor with `tools\run_from_build.ps1` and inspect the
real desktop window. This branch has been checked by opening `AI -> Agent` from
the build-tree PCB Editor and verifying that no missing-DLL/system-error modal is
shown during launch.

For a real-board smoke launch, pass the demo board as an app argument:

```powershell
.\tools\run_from_build.ps1 -BuildDir .\out\build\x64-release -App pcbnew -AppArgs .\demos\pic_programmer\pic_programmer.kicad_pcb
```

To verify that a new **fixed route point supersedes an in-flight request**:

1. Run `python qa/tools/pcbnew_tools/next_action_supersession_probe.py`.
2. From Visual Studio, launch PCB Editor on a temporary copy of the demo
   project. Use a temporary OpenAI-compatible profile with the printed loopback
   URL, model `qa`, and dummy key `local-qa`. Enable Next Action.
3. Start routing from a pad. After the probe prints `HELD`, move the cursor
   without fixing a point: there must be no second request. Click to fix one
   segment, keeping the router active. Only now should `SECOND` appear.
4. Once the Agent is no longer thinking, run
   `Invoke-WebRequest -UseBasicParsing http://127.0.0.1:55570/finish`.
   A pass requires exactly two routing turns with increasing sequences and
   distinct work anchors in the same document, and no continuation for the stale
   tool call. Discard the temporary board edits and switch back to your profile.

This exercises real editor events and HTTP cancellation using a controlled
provider. It does not test model quality or accepting a route preview with Tab.

To check **standalone via placement without clicking the board**, use
`python qa/tools/pcbnew_tools/next_action_via_slot_probe.py` with the same
temporary profile setup and its printed URL. From the PCB canvas:

1. Enter Place Via (Ctrl+Shift+X). Once `/status` shows one event, nudge the
   cursor with Right and GET `/release/1`. Wait for `first_read: true` with
   exactly one event: the current episode must still be able to read the board.
2. Press Esc and enter Place Via again. Once the second event arrives, press
   Esc and re-enter Place Via. A third event must arrive before releasing
   the second reply.
3. GET `/release/2`, exit placement with Esc, then GET `/finish`. The probe
   must exit zero with three distinct increasing events, no stale tool
   continuation and no timeout. No via is placed or removed by this check.

To exercise cancellation *during* inspection on the large video board,
release the second reply **before** pressing Esc. Then re-enter placement;
the persisted second step must be cancelled with no published suggestion or
stale provider continuation. A recorded `canvas_observation_unavailable`
for that read distinguishes an interrupted tool from a cancelled HTTP turn.

To verify **Next Action on a PCB text table**, make a temporary copy of the
board and project in `qa/data/pcbnew/issue24525`. Run
`python qa/tools/pcbnew_tools/next_action_grid_accept_probe.py <temporary-board> --pcb-table d6f049b1-ff3f-4087-ba96-404a150d1c9b`.
Use the probe's loopback profile in PCB Editor and enable Next Action. Select
the A cell of the horizontal A/B/C/D table and press Ctrl+E. Opening the
dialog should not request a suggestion. Click B; after review the proposal
for A should appear **in the grid**. If B is in text-edit mode, press Esc
to leave its editor without changing B. Tab accepts into the dialog draft.
Cancel should leave A unchanged; repeat with OK and save to persist the new
value. Without `--pcb-table` the same probe exercises Board Setup / Text &
Graphics / Defaults. Stop the probe with GET `/finish`.

To verify **Tab acceptance during interactive routing**, run
`python qa/tools/pcbnew_tools/next_action_route_accept_probe.py <temporary-ecc83-board-path>`
instead of the supersession probe. From Visual Studio, open that copy of
`ecc83-pp_v2.kicad_pcb`, use the probe's loopback profile, enable Next Action,
and start routing on F.Cu from C1 pad 1. The probe queries candidates but
selects none, then runs its own hidden script. Press Tab once for each published
suggestion without clicking another route point. The native router should fix
the first two legs and refuse the third (different width). End routing and
save the copy. Check that its two new F.Cu segments are 0.8636 mm wide, from
(133.1, 102.9) to (136.1, 102.9) to (136.1, 105.9) mm, and that no third
leg was added. DRC permits a dangling-end warning on this intentionally
unfinished path; expect no errors or unconnected items. One native Undo and
save should restore the original 53 segments. Stop the probe with `/finish`.

For **standalone via acceptance**, copy `demos/ecc83` to a temporary directory
and run `python qa/tools/pcbnew_tools/next_action_via_accept_probe.py <temporary-ecc83-pp_v2.kicad_pcb>`.
Use the printed local endpoint with key `local-qa` and launch that copy in
the PCB editor. Enable Next Action, focus the canvas before activating Place
Via, and wait for `Preview ready`. Without clicking a placement point, press
Tab. Save and inspect the board: one new GND through via at (135.64, 95.4) mm,
diameter 0.8 mm, drill 0.4 mm. Native Undo removes it. To test overriding
the suggestion, restart the one-shot probe and enter Place Via again. Click a
different legal point instead of pressing Tab; only the manual via should exist.
GET `/finish` to stop the loopback server.

For **Next Action graphic placement**, launch a disposable ECC83 project from
Visual Studio and use the loopback profile with
`python qa/tools/pcbnew_tools/next_action_graphic_probe.py <temporary-ecc83-pp_v2.kicad_pcb>`.
On User.Drawings, activate Circle, Line, or Rectangle and wait for `ARMED`.
Click the first point. The probe reads the fixed point and stroke width with
the observation tool, runs a hidden script, obtains its view, and validates.
When the editor shows `Preview ready`, Tab finishes the native shape. Escape,
save, and compare to an independently upgraded original. Only the reviewed
graphic should be new. Native Undo and save should restore the complete board.
For a negative test restart the probe, draw a different second point instead
of pressing Tab, then press Tab: only the manually drawn graphic should exist.
Use GET `/finish` to stop the one-shot probe between runs.

For **Chat script CRUD**, start `python qa/tools/pcbnew_tools/chat_via_array_probe.py`
and open a disposable copy of the `video` project in the Visual Studio-launched
editor. Use the printed loopback URL, model `qa`, dummy key `local-qa`, and
disable Next Action. Send the printed unique test prompt in Chat. The probe
expects 808 existing vias, 7,932 segments, and an empty test region before it
requests any edit. It reads back the positions and identities of all nine GND
vias after creation and after a 0.5 mm translation, deletes only those UUIDs,
and verifies the restored board counts. GET `/finish` after the final reply;
expect exit zero. After saving once in the editor, run the same probe with
`--verify <saved-test-board> --cli <matching-kicad-cli.exe>` in the build
runtime environment. It saves an untouched control once, compares the entire
file byte for byte, and never rewrites the supplied board. Never run the
editing fixture on an engineering original.

For **Chat property errors and layer-scoped edits**, run
`qa/tools/pcbnew_tools/chat_track_width_probe.py` with KiCad Python. Open the
printed disposable project in the Visual Studio-launched editor, use the
loopback profile on port 55608 (dummy key `local-qa`), and send the printed
INSPECT and WIDTH prompts in order. The probe checks the invalid-property
receipt, reads back the unchanged item, sets the F.Cu track widths to
0.222 mm and re-queries. Save the board and run the same probe with
`--verify <saved-board> --cli <matching-kicad-cli.exe>` in the build
runtime environment for an independent byte-for-byte check. Stop the
loopback server with GET `/finish`.

For **Chat copper arc edits**, run `qa/tools/pcbnew_tools/chat_copper_arc_probe.py --port 0`
with KiCad's Python. Open the printed StickHub copy from Visual Studio, disable
Next Action and use the printed loopback URL with a disposable profile and key
`local-qa`. Send the printed `INSPECT` prompt, then `BEND`. The first checks the
board marker and the inventory of 180 copper arcs; the second moves one arc's
midpoint and reads back its geometry. Save the board, stop the probe with GET
`/finish`, then run it with `--verify <saved-board> --cli <matching-kicad-cli.exe>`.
The entire saved board must match an independent native edit byte for byte.

For **Chat edits and native Undo**, run
`qa/tools/pcbnew_tools/chat_native_undo_probe.py --target footprint` with KiCad's
Python. Open the printed temporary PCB in the Visual Studio-launched editor.
Use the printed loopback URL, key `local-qa`, model `qa` and disable Next Action.
The first printed Chat prompt (`INSPECT`) is read-only. The second (`CHECK`)
removes U3 with a pad explicitly selected as another target. It queries the
changed inventory and each original UUID, calls `kisurf_undo` once, then compares
the restored identities, geometry and nets. Run separately with `--target pad`
to delete only U3 pad 2, or with `--target move` to translate U3 and check all
four pad positions before and after Undo. For the move fixture the second prompt
starts with `MOVE` and no objects are deleted. Do not manually edit during the test: Undo acts on
the current editor stack. GET `/finish` after the final reply; exit zero
requires a successful edit-and-undo check, not just inspection. For a file-level
comparison, copy the generated `baseline` directory, run the build's
`kicad-cli pcb upgrade` on that copy and compare the result to the board saved
after Undo. A stopped run can be repeated with `--resume PATH_TO_MARKED_TEMP_BOARD`
and a new chat.

For **Chat footprint sorting**, start
`python qa/tools/pcbnew_tools/chat_footprint_sort_probe.py <temporary-pic_programmer.kicad_pcb>`
on a disposable copy of the tracked PIC programmer project. Use its loopback
profile and send the printed marker in Chat. It runs the example actually
received in the OpenAI-compatible request, not a second copy of the script.
Save and keep a separate copy of the sorted board before Undo. With KiCad's
Python run `qa/tools/pcbnew_tools/verify_chat_footprint_sort.py ORIGINAL_BOARD SORTED_BOARD --cli KICAD_CLI --undone RESTORED_BOARD`.
It checks all 63 physical footprint boxes and the exact 1 mm gaps, then compares
the complete sorted board byte for byte with an independent translation-only board.
This is a staging row, not a finished layout or reroute. GET `/finish` to stop the probe.

For a real provider, give the same placement constraints in natural language.
Native Undo reverses one editor history entry, not necessarily an entire Python
script. The loopback example issues one batch move; `--undone` alone expects the
entire original layout. In a Gemini run that issued 63 individual moves in sorted
order, one Undo restored only P3. For that trajectory add `--undo-last-translation`
to compare against a complete board with just the final move reversed.

## Relationship to KiCad

KiSurf is built on the idea of extending and evolving the KiCad experience toward an
AI-native workflow. KiCad is an open source EDA platform and the foundation this
project intends to build from.

## Contributing

The project direction is still being shaped. Contributions, discussions, and design
proposals are welcome once the initial architecture and development setup are in
place.
