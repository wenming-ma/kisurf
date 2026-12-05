# AI Native Research Results

This folder contains cross-cutting AI Native research results plus the concise
system architecture document. The architecture document defines stable system
layers and ownership boundaries. Detailed runtime flows and implementation
sequencing live in separate supporting documents.

Implementation authority:

- `Long-Term Agent Runtime Architecture for KiSurf.md`

This is the implementation-facing source of truth for Agent Core, the C++
tool base-class model, tool registry/projection/executor, execution runtime,
message-list context, and in-process KiCad editor integration.
It is also the current authority for the no-legacy-compatibility rule: model
tools follow the latest registry projection and JSON schema only. Old shortcut
arguments and handler-side compatibility normalization should be removed when
the schema changes.

Concise system architecture overview:

- `kisurf-ai-native-system-synthesis-architecture-and-implementation-roadmap.md`

This document is the short cross-system overview. It follows the same
Pi-inspired loop principle, but it is not the detailed implementation
contract. Agent Core handles provider turns, message flow, and tool-call
dispatch; KiSurf tools live in a C++ registry and are projected to the model
only as minimal callable contracts: names, descriptions, parameter schemas,
necessary effect/result semantics, tool-specific payload schemas, and short usage
constraints. The shared result envelope is explained once per tool-enabled request.
Runtime handlers, UI renderers, permissions implementation, raw
KiCad pointers, undo/journal internals, target binding details, raw capability
flags, target/policy requirements, and observability metadata stay inside C++
registry / internal projection unless intentionally summarized as model-useful
constraints.

Detailed implementation roadmap and absorbed research notes:

- `kisurf-ai-native-detailed-implementation-roadmap.md`

The roadmap has been normalized to the same tool architecture language:
model-facing capabilities are categorized as atomic capabilities and wrapper
capabilities; script / batch execution is a wrapper subtype; execution runtime
and policy are a first-class runtime plane rather than another tool layer.

Detailed Agent runtime contract:

- `Long-Term Agent Runtime Architecture for KiSurf.md`

Future implementation work should follow this document instead of adding more
ad-hoc tool handlers or raw board scripting paths.
It also records the current context rule: durable memory and local text memory
are not automatically injected into every provider request. They are accessed
through model-facing tools such as `kisurf_search_memory`, and the returned
facts enter later turns as tool results.
The only current compaction threshold is cumulative model-generated output
tokens: 80% of the configured model context length, or 160K when the context
length is unknown and the 200K default applies. User/system text, tool catalogs,
tool execution results, and typed images do not count toward that threshold.
With a blank context length, both agents share the same nonblocking model
catalog lookup for that profile activation. A Visual Studio GUI test on a
temporary PIC programmer board observed one loopback catalog request reporting
12,500 tokens and six consecutive Chat provider turns with a 10,000-token
threshold. The scripted provider queried the board, created, moved and deleted
a test via, then queried again. The saved board still had its original six
vias and 370 segments. This is a transport/editor test, not a commercial-model
quality measurement.
On the PIC programmer board, `AiPcbActualProjectE2E/PicProgrammerDeleteFilterCannotWidenLayerScope`
checks that a Python deletion scoped to F.Cu track segments removes all 65
matching segments, preserving the UUIDs of the 305 bottom segments and six
vias. Unknown fields, wrong layer types, an empty layer, pagination, and an
empty predicate all fail without changing the board or the hidden journal.
This checks execution of a supplied script, not commercial inference.
On the same real project, `PicProgrammerDeletesOwnedPadsExactlyOnce`
checks deleting one U3 pad and deleting U3 with its pads: the speculative
inventory, native replay on a private copy and direct Chat execution agree
on the removed UUIDs. Checkpoint rollback restores the speculative pad count;
the direct test uses a native commit without a GUI undo stack.
`PicProgrammerHiddenScriptPreservesPadOwnerInReviewJournal` runs a real
Python cell against this board and checks that the pad's recorded owner is
the exact footprint handle in the reviewed journal, not its own handle.
`PicProgrammerHiddenFootprintTranslationMatchesNativePadPositions` compares
all 247 pad positions by UUID against native replay after moving U3, both by
delta and to an absolute target. Each move journals just the footprint;
rollback restores the original pad positions. Before the fix, all four U3
pads were at their old positions in each trial while unrelated pads matched.
This tests translation, not rotation or a layer change.
In the Visual Studio editor, a separate Chat loopback run moved U3 by
(1, -0.5) mm, queried all four moved pads, called `kisurf_undo` once, then
read the footprint and each pad again. Their UUIDs, geometry and nets matched
the initial values; the saved PCB matched an independently upgraded control
byte for byte. This verifies native Undo following a Chat move, not deletion
or inference by a commercial model.
There are no separate Chat/Next Action, tool-result, visual, activity, or memory
context budgets. Oversized JSON tool results use bounded delivery, independently
of history compaction: the continuation receives a preview and, if storage
succeeds, a reference for `kisurf_read_artifact`.
The canonical provider context is one provider-neutral structure containing
system prompt, a dedicated history summary, typed messages, typed tools,
response format, and tool choice. OpenAI-compatible JSON is produced only by
the OpenAI adapter at the network boundary. New providers add adapters rather
than provider branches inside Agent Core or Session Runtime.

It has also absorbed the core conclusions from
`In-Process Tool Architecture for an AI-Native KiCad Editor.md`: KiSurf should
be treated as a native in-process editor runtime with model-facing tool
projection, a first-class execution runtime / policy plane, a stable atomic
operation kernel, and native KiCad editor services underneath. Atomic and
wrapper tools are still useful categories, but execution context, undo,
rollback, busy-state arbitration, preview/accept, execution ids, and profile
filtering are runtime responsibilities rather than ordinary wrapper tools.
The absorbed implementation constraints include KiCad-native commit / undo
grouping, busy-state command gating, stable-handle typed capabilities instead
of raw board pointers, script execution through a capability facade, and
Next Action promote-or-replay acceptance semantics.
The normalized architecture also fixes the tool-granularity rule from that
report: atomic operations are medium-grain editor capabilities, not raw field
setters, and wrapper tools are reserved for control flow, human-facing
workflow, or reusable cross-operation capability. Ordinary compositions should
go through script, recipe, or internal helper execution, which still lowers
through the same executor, execution context, operation log, and result
envelope.
The atomic capability vocabulary is reviewed by capability family, not by an
open-ended list of named combinations: query / observation, mutation,
validation, and rendering must all be covered through stable handles, explicit
scopes, typed patches, and script composition.
The current implementation notes also require handler-local catalog helpers,
including Chat direct-live catalog helpers, to remain internal definition
sources rather than model-facing protocols: journal, accept-gate, publish-gate,
shadow/session-only, handler, and target-binding fields stay out of the
model-facing surface.
This sanitization is field/contract aware: it must not rewrite Python SDK
identifiers such as `session`, `session.create_via(...)`, or
`session.query_items(...)` in provider-facing schemas or tool failure payloads.
The final tool-module decision from the tail of thread
`019ec6bd-4abd-7f30-a8b6-926b7e3389c7` is also absorbed into the Long-Term
architecture: model-facing tools are only atomic capabilities and wrapper
capabilities, while execution runtime / policy is an internal plane, not a
third model-facing tool layer. Chat Agent and Next Action Agent must converge
on one script backend, one Python capability facade, one atomic operation
registry, and one result envelope. The canonical target is a shared
`AI_SCRIPT_EXECUTION_SERVICE` exposed through a tool such as
`kisurf_run_script`; Chat and Next Action now use that canonical model-facing
tool name, and the service now owns the shared run-script argument contract /
validation / extraction layer, Python script request binding, Python worker
invocation, worker result target validation, operation budget checks, and
result payload assembly. Next Action still uses bounded hidden-attempt
operation lowering internally, but the old operation-bundle names are not
model-facing tool contracts and should not be kept as compatibility aliases.
Next Action preview publish / accept / dismiss are runtime-gated UI/workflow
commands by default, not ordinary model-facing mutation tools.
Tool results remain factual: they report status, errors, handles, validation,
diagnostics, and execution ids, but do not encode retry policy.
For Chat profile, each tool call executes directly against the live board and
returns its own execution id and factual result. KiSurf does not force every
user request into a synthetic shared transaction. A concrete tool may use
KiCad's native commit mechanism when that is natural for the operation; the
framework does not manufacture an extra undo record. The Chat Agent can call
the explicit `kisurf_undo` tool to undo the current editor stack entry.

Agent Core does not infer required tools, destructive intent, board facts, or
answer correctness from user or assistant wording. It processes typed provider
content and structured tool calls only. Tool execution is governed by registry
projection, schemas, target binding, editor state, and factual result envelopes;
normal assistant text is never replaced by a keyword-based runtime answer.
The current observation contract is also bounded by default: model-facing board
item queries such as `kisurf_query_items` return compact counts plus a bounded
item slice, with explicit truncation metadata and offset-based paging instead
of dumping full board contents into provider context.
Board-image observation is now one shared on-demand tool,
`kisurf_get_board_view`. Chat and Next Action use the same C++ definition and
parameter schema; runtime profile binding selects live board or active hidden
attempt. The image travels as a typed multimodal tool result, while JSON keeps
only compact view/provenance metadata. No periodic screenshot or default visual
packet is injected into provider context.
`kisurf_query_items` now uses a single canonical argument shape:
`{"filter":{...}}`; filter fields are not accepted as top-level shortcuts.
The Long-Term architecture document also tracks source-spike status before
full migration. The current MVP has landed a speculative `AI_EXECUTION_SESSION`
boundary for Next Action hidden attempts, plus native Chat undo,
shared script capability facade work, and factual tool-result envelope work.
Replay determinism, KiCad busy-state arbitration, routing / zone-fill cache
behavior, and large-board speculative performance remain explicit verification
items. GUI smoke has been run against the real `pic_programmer` demo board:
local `pcbnew` opened a `pic_programmer — PCB Editor` window, showed the real
PCB layout, showed the Agent panel, accepted Chat input, enabled `Send` after
typing, did not show Chat Show / Accept / Reject buttons, and remained
responsive with Next Action enabled. A loopback provider on the real board
observed one placement event when U3 was selected, none on switching to the
routing tool, and separate events for a route start and its next fixed point.
Those event tests used a wait decision, not a published preview. A decision
without a candidate index can now open an empty checkpointed attempt. Its
review loop must execute an edit and obtain fresh render and validation
results before publication. In a separate real-editor loopback run on
`pic_programmer`, the provider executed the hidden via script, obtained a
board view and ran validation; the gate rejected publication on DRC evidence.
This verifies the rejection path, not successful GUI publication. A separate
real-board Python test moved the existing U3 footprint by 1 mm in the hidden
attempt, retained only U3 in the journal item slice and left the live U3
unchanged. Visible preview of that move, stale cancellation, and shortcut
Accept through the editor remain separate acceptance checks.
In a Visual Studio-launched ECC83 editor, selecting P5 also drove a loopback
script, image capture and native validation: the hidden X coordinate changed
from 123.19 to 123.69 mm, but publication was rejected and the live property
remained 123.19 mm. The hidden validator reported five errors. Independent
`kicad-cli pcb drc --severity-error` on copies of the same board reported zero
errors before the move and one zone clearance error after it (no refill).
That discrepancy was traced to the reconstructed board using KiCad defaults
rather than the project's design settings (0.5 mm versus 0.01 mm copper-edge
clearance). The native validator now references the project and initializes a
private rules engine before replay, including zone refill. A regression test
loads the actual ECC83 project: moving P5 produces the same one clearance
error as the CLI; replaying the move plus refill produces zero errors in both.
The live position and live DRC engine remain unchanged.
In the follow-up Visual Studio GUI test on an ECC83 copy, the loopback
provider moved P5 by 0.5 mm and refilled zones in the hidden attempt. Script,
board view and validation tools succeeded and the editor reported
`Preview ready`. Native PCB preview references now come from the reviewed
shadow geometry, independently of the journal used for replay. Pressing Tab
initially cleared the ready status without moving P5. The accept gate reported
that only the cursor region fingerprint had changed. The pointer position is
now observation data, not a lease dependency; publication, expiry and native
accept use the same dependency projection. With the fix, pressing Tab moved
P5 from X = 123.19 to 123.69 mm. The saved temporary board contained that
position for the original UUID and an independent CLI DRC reload reported
zero errors and zero unconnected items. A second published proposal was
dismissed by clicking blank canvas: selection cleared, and Tab did not dirty
the board. These GUI checks used a loopback provider, not a commercial model.

**Board Setup on a large board.** On the tracked `video` demo (7,932 segments
and 808 vias), one Release run of
`AiPcbActualProjectE2E/VideoBoardSetupObservesOnlyTheFocusedSurface` measured
1.45 s for a full canvas snapshot versus a 41 us median / 47 us p95 for 100
focused-surface captures. These are adapter timings, not click-to-preview or
model inference timings. The table path omits canvas geometry while retaining
the observed page, document revision, layer context and design minimums.
In the Visual Studio editor on a temporary copy, a local provider held the
first grid decision open. Switching cells started the second decision before
release; the old HTTP request disconnected, and its persisted step recorded
`cancelled`, zero published suggestions. Cancelling Board Setup left the PCB
file byte-identical. A separate positive/negative runtime test changes focus
only after successful script, render, validation and LLM review; only the
unchanged focus may publish.

**Canvas events on the same board.** PCB placement and routing now capture
the native selection and current tool without enumerating or hashing the
board. A Release run measured 18 us median / 22 us p95 for 100 selected-
footprint adapter captures; these numbers exclude the panel and provider.
Publication and acceptance sample the same dependencies. An explicit
observation or candidate call may still need a full, synchronous editor
inspection, reused within that event. In a Visual Studio GUI run on a
temporary video board, finding R1 sent a placement event with unknown
visible count. The loopback provider called `observation_read` and received
14,247 indexed objects (count, not an unbounded object list) in the next
turn, about 2.2 seconds later. The board file remained byte-identical.
In a separate Visual Studio GUI run on that board, standalone Place Via
triggered before any placement click. A cursor nudge while decision 35 was
held did not restart it, and its subsequent observation tool succeeded.
Leaving placement during decision 42 cancelled it with zero tool results or
published suggestions; re-entering started decision 47 before the held reply
was released. Its stale tool call never reached the provider as a result.
The PCB file remained byte-identical. These tests verify native activation,
observation, and cancellation, not commercial model quality or the geometry
of a published via. See the root README for the reproducible via-slot probe.

**Cost of a detailed inspection.** On the same video project, the Release
adapter benchmark measured 1.489 s before sharing native connectivity
clusters between the net and board reports and skipping formatting outside
the obstacle sample. Afterward it measured 1.161 s in the first run, then
0.904 / 0.898 / 0.911 s in three independent runs. The sample still reports
the full obstacle count and the per-net component membership matches across
reports. A Visual Studio via-slot run returned 14,247 visible objects in
2.125 s from releasing the tool call until the loopback provider received
its result. This includes more than the editor capture; neither number is
a UI input-latency measurement.

Next Action now dispatches the native inventory in slices. The video-board
parity test compared the entire summary and every indexed object's and
anchor's identity and detail data against the synchronous adapter. One run
used 119 callbacks, 9.1 ms p95, 42.2 ms maximum. Individual items, nets and
the final summary are indivisible; the 6 ms target is not a hard upper bound.
In the Visual Studio editor, the first read returned all 14,247 objects to
the loopback provider in 2.151 s. In the second episode the provider issued
its read **before** Esc. The recorded tool result was
`canvas_observation_unavailable`, the step was cancelled, nothing published
and the provider saw no stale continuation. Re-entering placement opened
the next episode. This establishes interactivity during Next Action inspection,
not shorter provider latency or nonblocking behavior for every editor tool.

**Standalone via acceptance.** In a Visual Studio-launched ECC83 copy the
loopback provider ran the hidden script, captured its view, validated it and
published a suggestion. The general API busy check correctly blocks arbitrary
edits during drawing. Only a reviewed single via can enter the standalone
via tool's placement path; it is staged until the entire journal succeeds.
With the canvas focused, Tab added exactly one through via on GND at
(135.64, 95.4) mm with 0.8 mm copper and a 0.4 mm drill. Independent CLI
DRC found zero errors and zero unconnected items. After native Undo and
save, the board was byte-identical to the independently upgraded original.
On a second suggestion a native DRC rejection added no via; a subsequent
valid manual click placed only the native 1.905/0.635 mm via at (135.5, 96)
mm. A later Tab did not add the suggestion. A KIGFX test finds the native
and AI items in separate view groups and exercises clearing in both orders.
The remote desktop capture showed editor status but not the GPU canvas
pixels; these are geometry, ownership and interaction checks, not a visual
appearance assessment.

**Two-point graphics.** Visual Studio GUI runs on a temporary ECC83 project
used the loopback graphic probe on User.Drawings. The tool returned its
armed gesture, then its fixed point without relying on pointer motion.
After hidden script, board-view and validation calls and review, Tab added
exactly one circle at (141, 109.5) mm, radius 1 mm and width 0.381 mm. One
native Undo and save restored the entire independently upgraded original.
For a rectangle the probe proposed (140, 105) to (142, 106) mm; the
engineer's second click and a subsequent Tab left only (140, 105) to
(147, 113) mm. Finally Tab fixed a graphic line from (140.5, 115.5) to
(142.5, 115.5) mm. The next manual segment started at that exact endpoint
and ended at (149.5, 120) mm. With matching project settings, all three
saved results had zero CLI DRC errors and zero unconnected items. For the
file comparisons the control went through the same number of native
load/save cycles as the tested copy. These checks cover board geometry,
gesture ownership and user override, not commercial inference quality,
GPU preview appearance or multi-point arcs/polygons.

**New footprint attachment.** In a Visual Studio-launched temporary ECC83
project, the chooser itself sent no placement request. After selecting the
Altech two-pin footprint, a loopback provider read the attached instance
with `observation_read({"scope":"active_tool"})`. The probe saw exactly four
instances/poses in sequence: front at 0 degrees, the same UUID at 90 degrees,
the same UUID on back copper, then a new UUID on front after Esc and
reselecting the same library entry. A cursor nudge sent no additional
decision. Manually placing the second instance and saving added exactly
that UUID (16 footprints, originally 15); one native Undo and save matched
the independently upgraded baseline byte for byte. Reproduce with
`qa/tools/pcbnew_tools/next_action_footprint_slot_probe.py`. This verifies
native attachment identity and pose observation, not hidden trial placement
or Tab acceptance of a new library footprint.

**Reviewed landing of an attached footprint.** In a temporary ECC83 project
with the ColdFire demo's `R_0805_2012Metric` copied into `footprints.pretty`,
run `qa/tools/pcbnew_tools/next_action_footprint_accept_probe.py` with the
temporary board path and `--xy-mm 132 131`. A Visual Studio GUI run observed
the attachment, executed a hidden absolute move, rendered the result and ran
native validation. After `Preview ready`, a cursor nudge and Tab placed that
same UUID on F.Cu at (132, 131) mm. The saved board had 16 footprints instead
of 15. Independent CLI DRC found zero violations and zero unconnected items;
one native Undo and save restored the upgraded baseline byte for byte.
In a second run the engineer placed the new instance by clicking before Tab:
only the new UUID at the manual (140, 124.5) mm position was saved, not a
duplicate at the proposed location. These are controlled loopback tests of
editor behavior, not measurements of model placement quality or GPU pixels.

**Chat layer-scoped width edits.** On a marked PIC programmer copy in the
Visual Studio-launched PCB editor, the loopback provider submitted a patch
containing both `width` and `line_width`. The live script returned
`invalid_arguments` with the offending field and item type, and a fresh
query confirmed the previous width. One subsequent script set the 65 F.Cu
segments to 222,000 nm. A separate query saw the new width. After saving,
the whole board was byte-identical to a control made independently with
KiCad Python from the same fixture and upgraded with the matching CLI.
This checks scope, failure semantics and live readback, not a commercial
model's ability to generate the script. See `chat_track_width_probe.py`.

**PCB Table Properties.** On a Visual Studio-launched copy of the
`issue24525` PCB project, opening the horizontal table did not call the
loopback provider. Moving from A to B issued one reviewed episode. While B
was still being edited, its selection remained intact and the proposed text
for A was visible in yellow. Esc left B's editor; Tab converted the preview
into ordinary draft text. After Cancel, the canvas still showed A and the
board file was byte-identical to the source. After repeating with OK and
saving, a comparison with an independently upgraded board showed exactly one
changed line: A became Reviewed A. With the table on B.Silkscreen, the
dialog initially focused B (displayed first, stored second). The same
display-column-zero proposal changed only the stored B line relative to the
saved back-layer control. No other table, cell, geometry or UUID changed.
These are native editor and transport checks, not tests of commercial model
judgment. The native wxGrid suite also checks that targeting the cell being
edited is refused and that reopening with identical values changes the
review dependency.

**Hidden routing dimensions.** On the PIC programmer fixture, changing track
width and via diameter/drill through either a property or geometry patch now
updates both hidden representations and the dimensions of the actual KIGFX
preview objects. The regression checks a second edit, checkpoint rollback,
unchanged live objects during review and replay of only the accepted widths.
Before the fix the same fixture failed 15 assertions, including a 0.8 mm
preview trace after a successful hidden change to 0.222 mm.
In a Visual Studio-launched ECC83 copy, selecting P5 with
`next_action_via_accept_probe.py <temporary-board> --patch-in-trial` created a
0.65/0.3 mm trial via, patched it, rendered it and ran hidden validation.
The canvas displayed the proposal. After Tab and save the board contained
one GND via at (135.64, 95.4) mm, diameter 0.8 mm and drill 0.4 mm.
Independent CLI DRC reported zero errors and zero unconnected items. The
provider used here is a loopback fixture, not a test of model judgment.

Supporting research moved here because it affects the shared KiSurf AI Native
system, not only one agent or one narrow subsystem:

- `ai-native-provider-input-and-runtime-substrate-research.md`
- `ai-native-provider-input-and-runtime-substrate-research-2.md`
- `ai-native-multimodal-provider-input-assembly-research.md`

Authority order for implementation:

1. `Long-Term Agent Runtime Architecture for KiSurf.md`
2. `kisurf-ai-native-system-synthesis-architecture-and-implementation-roadmap.md`
3. `kisurf-ai-native-detailed-implementation-roadmap.md`
4. Raw research reports in this folder

Raw research reports are evidence inputs, not direct implementation specs. If
an older report describes tools as only two layers, suggests raw board scripting,
or frames KiSurf like an external plugin/IPC integration, follow the
Long-Term architecture instead: C++ tool registry/projection/executor,
runtime-owned execution context, capability-facade scripting, and on-demand
scoped observation.

For the in-process tool architecture research specifically, the normalized
contract is the admission checklist in the Long-Term architecture document:
provider-callable tools must execute through the native C++ runtime boundary,
use stable handles or explicit scopes, be profile-filtered through registry
projection, respect KiCad busy-state and undo/journal boundaries, and return a
factual `AI_TOOL_RESULT_ENVELOPE`. Any convenient helper that cannot satisfy
that checklist remains an internal helper, not a model-facing tool.
The same document also contains the normalized native-editor evidence section:
KiCad tool/action APIs, commit/undo semantics, command-acceptance gates,
stable IDs, KIGFX/DRC/connectivity services, and CAD preview/transaction
patterns are implementation constraints for KiSurf, not model-facing context
payloads or optional helper behavior.

Absorbed raw inputs currently include:

- `In-Process Tool Architecture for an AI-Native KiCad Editor.md`

Do not implement directly from the raw report text when it conflicts with the
architecture documents above. The raw report is retained as research evidence;
the implementation contract is the normalized Long-Term architecture plus the
system synthesis document.
