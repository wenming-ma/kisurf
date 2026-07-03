# In-Process Tool Architecture for an AI-Native KiCad Editor

## Executive recommendation

The two-layer hypothesis is directionally right, but it is incomplete for an AI-native fork of KiCad. A shared **atomic operation layer** is the right foundation, and a **script/wrapper layer** is useful, but the architecture will break down unless you elevate **execution runtime and state management** to a first-class layer of its own. KiCad’s own internals already separate tool actions, tool management, model/view access, and commit-based undo boundaries; `BOARD_COMMIT` groups many changes into a single undoable action and can be discarded without pushing, while `PCB_EDIT_FRAME::CanAcceptApiCommands()` explicitly gates command acceptance when tools are active, undo is blocked, dialogs are open, or long-running work is underway. Those are runtime concerns, not mere wrappers. The external IPC API is useful as a reference because it was designed for stable schemas and versioned boundaries, but it is explicitly client-server over sockets/pipes and not a standalone in-process library surface. Meanwhile, the legacy raw Python bindings are documented as unstable “rather than a true API,” and the older action-plugin path is documented as not supporting undo/redo properly. Together, those sources strongly support a design that keeps AI inside the editor process, but presents the model with stable typed capabilities instead of raw object access. citeturn6view0turn23view0turn3search0turn2view3turn26search1

The architecture I would recommend is therefore a **three-plane model**:

```text
Agent-facing tools
  ├─ observe/query tools
  ├─ edit/apply tools
  ├─ validate/render tools
  └─ script tool
          ↓
Execution runtime and policy plane
  ├─ live vs speculative execution contexts
  ├─ undo grouping / commit / rollback
  ├─ busy-state arbitration
  ├─ preview publication / acceptance
  ├─ execution IDs / state fingerprints
  └─ capability filtering by agent + mode
          ↓
Atomic operation kernel
  ├─ typed queries over stable handles
  ├─ typed mutations over stable handles
  ├─ targeted validation
  └─ targeted rendering / diff extraction
          ↓
Native KiCad editor services
  ├─ board/schematic models
  ├─ selection and tool manager
  ├─ rendering and viewport services
  ├─ DRC/ERC/connectivity engines
  └─ undo/redo + preview infrastructure
```

That recommendation preserves the spirit of the original two-layer idea, but it rejects the premise that “everything above atomic ops” should just be wrappers. In a serious in-process EDA editor, **execution context** is a core architectural primitive, because live chat edits, speculative next-action tries, and user-visible previews have different state, policy, and acceptance rules even when they lower to the same underlying editor capabilities. Comparable systems reinforce this: FreeCAD exposes document transactions with commit/abort and transaction IDs; Rhino distinguishes undo behavior inside versus outside commands and recommends maintaining an internal structure of temporary changes during interactive commands; Fusion exposes `executePreview` plus a flag for reusing preview results when the user commits; VS Code and GitHub Copilot separate autonomous edits from user approval flows; Anthropic and OpenAI agent tooling both treat tool execution, approvals, resumable state, and result surfaces as explicit runtime concepts. citeturn8view0turn9search0turn9search7turn20view0turn30view4turn30view3turn15view0turn30view2

## What KiCad and comparable systems imply

KiCad’s own internal tool framework points to the correct abstraction boundary. A tool in the GAL framework exposes named `TOOL_ACTION`s, has access to the `TOOL_MANAGER`, can access the model directly via `getModel<T>()`, and can access the `KIGFX::VIEW` and view controls. Changes are not described as arbitrary pointer mutation in the framework docs; instead, they flow through `COMMIT` / `BOARD_COMMIT`, where the caller declares item modification, addition, or removal and then either `Push()`es a single undoable change or abandons the commit to abort it. That is exactly the kind of semantic boundary an AI runtime should exploit: not “set field on internal object,” but “declare a meaningful board edit inside a reversible transaction.” citeturn5view0turn6view0

KiCad also provides direct evidence that **stable handles and typed payloads** are better than raw pointers. `BOARD` maintains item identity by `KIID`, includes APIs and caches keyed by those IDs, and has logic to repair duplicate UUIDs so that each live board item has a unique identifier. The current IPC-oriented Python documentation also uses the same pattern: querying items by `KIID`, updating existing items by UUID, deleting by ID, obtaining bounding boxes, connected items, nets, layers, and selection, and returning updated items when values are clamped or partially changed. Even though that IPC/Python surface is not your implementation target, it is a useful reference for the kind of **stable, typed, identifier-based contract** that works well for agents. citeturn29view0turn34view0turn35view2turn36view2

KiCad further shows why uncontrolled scripting is the wrong contract. The developer docs say the old SWIG Python bindings are a raw binding layer, unstable across major versions, and “not a true API.” The user docs for the older action-plugin path explicitly warn that undo/redo does not work for Python scripts. And the built-in scripting console exposes `pcbnew.GetBoard()` directly, returning the currently loaded board object for arbitrary inspection and modification. For a human power user this is tolerable; for an always-on model-driven runtime it is exactly what you *do not* want, because it bypasses capability control, makes undo/redo semantics fragile, and exposes the full internal object graph instead of a stable capability surface. citeturn2view3turn26search1turn27search8

The IPC API is still useful, but only as a **design reference**. KiCad documents it as a stable, language-agnostic interface implemented with Protocol Buffers, where clients connect to a running GUI instance over a socket or named pipe, and third-party plugins run as separate processes. That is the opposite of KiSurf’s target architecture, but it is useful evidence for how KiCad itself thinks about stability boundaries: explicit schemas, explicit transport contracts, explicit capability surfaces, and a bias toward versionable types instead of exposing internals. citeturn3search0turn21search2

Comparable systems fill in the missing pieces. FreeCAD’s document model exposes `openTransaction`, `commitTransaction`, `abortTransaction`, transaction IDs, and the ability to group changes across documents under one ID, which is a strong precedent for execution IDs and rollback scopes. Rhino’s docs and developer guidance say that undo records started outside a running command are for document changes made outside command execution, while commands that support undo-in-progress typically keep internal temporary structures and only dump the final result into the document at completion. Fusion’s `executePreview` / `isValidResult` design goes further and explicitly allows a command to reuse preview results when the user accepts them. Those three systems all converge on the same design lesson: **preview and speculative work should live in an internal execution context, not in the live document until acceptance.** citeturn8view0turn8view1turn9search0turn9search7turn20view0

The AI-tooling world reinforces a second lesson: **agent-facing tool contracts should be strict, typed, resumable, and approval-aware.** Anthropic documents that client tools return structured `tool_use` blocks and expect corresponding `tool_result`s, with `stop_reason` distinguishing ordinary completion from tool use, pauses, and refusals. It also supports strict tool schemas and structured search-result content with citations. OpenAI’s Agents SDK similarly treats tools, interruptions, resumable `RunState`, and result surfaces such as `new_items`, `raw_responses`, and `to_state()` as first-class. GitHub Copilot agent mode and VS Code’s workspace edit metadata add the UX corollary: autonomous edits can be proposed, but some edits should be presented for user review before application. citeturn15view0turn15view1turn15view2turn15view3turn13view1turn30view0turn30view2turn30view3turn30view4

## Defining atomic operations

An atomic operation in KiSurf should not mean “the smallest possible setter.” It should mean **the smallest editor capability that is semantically meaningful, reversible, and observable**. KiCad’s own commit model already suggests the right unit: a change becomes meaningful when it can be added to a commit, pushed as one undo step, or dropped as a no-op. Likewise, KiCad’s current schema-oriented APIs use stable IDs, typed items, and bounded results, not raw memory references. That implies an atomic op should normally align with **one consistent undo/redo boundary and one consistent validation boundary**, not one field write. citeturn6view0turn37view0turn35view2

The practical test for “truly atomic” should be this:

- It targets stable handles, usually `KIID`-backed item references or explicit scopes, not raw pointers. citeturn29view0turn34view0
- It has bounded side effects that the runtime can summarize: created items, modified items, removed items, clamped values, invalidated caches, or required follow-on recomputes. The existing Python/IPC docs already expose examples like UUID-based update, deletion by ID, interactive move, and results that differ from input because properties were clamped. citeturn35view2turn36view1turn36view2
- It is reversible inside a transaction or speculative execution context. KiCad commit objects, FreeCAD transactions, and Rhino/Fusion preview models all support this design expectation. citeturn6view0turn8view0turn9search7turn20view0
- It is non-modal unless the operation is *explicitly* an interactive editor handoff. KiCad’s own APIs distinguish normal edits from `interactive_move`, which leaves the editor busy and causes later API calls to see `AS_BUSY`. That kind of modal handoff should be rare and explicit in an AI tool surface. citeturn36view1turn23view0

From that, the right granularity is usually **semantic medium-grain**, not micro-grain. “Create items,” “update items matched by UUID,” “remove items by ID,” “change origin,” “set visible layers,” “refill zones,” “query connectivity for handles,” “get item bounding box,” “run validation on scope,” and “render snapshot for region/layers” are plausible atomic operations. By contrast, “set x coordinate,” “set y coordinate,” “toggle locked bit,” and “append vertex token by token” are too fine as first-class agent tools, because they create brittle prompt patterns and explode tool count. The only time very fine edits belong is *inside* a typed patch object passed to a semantic op such as `update_items` or `patch_shape_geometry`. citeturn37view0turn34view0turn35view2

The best way to avoid both underpowered primitives and composite-tool explosion is to make the atomic vocabulary span **four capability families** rather than only mutations. First, read/query ops: selection, item lookup, item neighborhood, net membership, connectivity, visibility state, design-rule state, board stackup, and bounding boxes. Second, mutation ops: create, update, delete, group/ungroup, selection changes, move/rotate, assign net/layer/class, rule changes, and controlled routing/fill actions. Third, validation ops: DRC/ERC subsets, connectivity rebuilds, collision checks, rule parsing, and manufacturability-oriented derived analyses. Fourth, rendering ops: 2D snapshot, layer-filtered snapshot, diff overlay, and 3D/render export when needed. KiCad’s current board/editor feature set, DRC support, 3D viewer, and schema examples all support that split. citeturn32search1turn32search4turn22search0turn34view0turn37view0

One useful naming rule is to make every atomic op answer one of three questions: **what changed, what was inspected, or what was derived**. If the model cannot predict the answer kind before calling the tool, the op is probably too composite. If the runtime cannot summarize the op in a fixed result schema, the op is probably too low-level or too stateful. That is the same discipline that makes Anthropic/OpenAI tool schemas workable in practice: strict names, strict inputs, predictable outputs, and clear execution boundaries. citeturn15view1turn15view2turn13view1turn30view0

## Wrapper tools and shared script execution

Wrapper tools should exist, but only when they add one of three things the atomic layer should not carry directly: **control flow**, **human-facing workflow**, or **cross-operation reuse**. In practice that means a script tool, a preview publication tool, and a small number of reusable semantic workflows. It does **not** mean hundreds of one-off “AI convenience tools.” If a high-level behavior is only a small composition of atomic ops, it should be a script or recipe executed through the common backend; if it has reusable product semantics and custom UI/approval behavior, then it can justify a dedicated wrapper. This is consistent with KiCad’s own distinction between tool actions and tool implementation, with Anthropic/OpenAI’s preference for small well-described tool sets, and with GitHub Copilot’s approval-oriented orchestration above lower-level actions. citeturn5view0turn15view0turn15view1turn30view3

Both agents should share the **same script execution backend**. The reason is architectural coherence: the same code that performs a useful live edit for the Chat Agent should also be able to run as a speculative hidden attempt for the Next Action Agent. The behavior should differ by **execution profile**, not by language or by separate script APIs. Fusion’s preview-result reuse and Rhino’s “internal structure while command is running, then dump final changes into the document” are the closest CAD analogies here. The shared contract should therefore look like: same script source, same typed capability API, same lowering into atomic ops, but different runtime policy values such as `visibility = live|speculative`, `publish = none|preview|apply`, `approval = required|not_required`, and `scope = selection|region|whole_board`. citeturn20view0turn9search7turn13view0

Scripts should **not** receive raw internal object pointers, unrestricted editor globals, or a “real” `pcbnew.GetBoard()`-style object model. KiCad’s historical scripting path shows exactly why: direct board references are easy for humans, but they erode stability and bypass undo/redo control; older Python action plugins even documented the lack of undo/redo support. Instead, scripts should receive a capability object that exposes only agent-safe calls such as `get_items_by_id`, `get_selection`, `create_items`, `update_items`, `remove_items_by_id`, `begin_commit`, `render_snapshot`, `run_validation`, or controlled interactive handoffs where explicitly allowed. The fact that current KiCad IPC/Python docs already express many capabilities this way is a strong argument for using them as ergonomic inspiration, while keeping the real implementation in-process and native. citeturn26search1turn27search8turn34view0turn37view0turn36view2

In practice, that means scripts should lower into **operation logs**, not direct editor writes. A script may loop, branch, inspect intermediate results, and request renders or validations, but every state-changing action should still go through the same kernel dispatcher the non-script tools use. That is what makes policy filtering possible. The Chat Agent’s script profile can default to live execution with normal undo grouping. The Next Action Agent’s script profile can default to speculative execution, hidden validation/renders, and preview-only publication. The same backend, one capability surface, two policy profiles. citeturn6view0turn20view0turn13view0turn30view2

## Runtime-managed execution, session, and rollback

Session creation, checkpointing, rollback, execution IDs, undo grouping, hidden-attempt management, and approval/publish decisions should be managed primarily by the **runtime, not the model**. That conclusion follows directly from KiCad’s command-acceptance gating, commit semantics, and busy-state handling, and it is reinforced by FreeCAD’s transaction APIs plus OpenAI’s `RunState` model for resumable interrupted runs. If the model has to micromanage “begin checkpoint,” “open transaction,” “create speculative clone,” or “rollback to snapshot N,” it will spend cognition budget on editor plumbing instead of engineering work. citeturn23view0turn6view0turn8view0turn30view2

The cleanest contract is to make **each agent action run inside an execution context** created by the runtime. A Chat-Agent execution context is live by default: its successful mutation results are committed to the real editor, grouped under a single AI undo label unless explicitly split, and therefore become part of the normal undo stack. A Next-Action execution context is speculative by default: it runs against a hidden board state or copy-on-write overlay, performs edits, runs validation, captures snapshots, and either discards the attempt or publishes a preview artifact. The user’s “Accept” then promotes that result to the live editor; “Dismiss” drops it. KiCad already has the raw ingredients for this kind of architecture—commit objects, undo grouping, selection/view access, acceptance gating, and explicit “changes to be applied” UX in cross-editor update flows. citeturn6view0turn23view0turn31search1

For the model-facing surface, I would expose only a small amount of explicit execution control. Normal calls should be fire-and-report. Exceptional calls can include `inspect_execution(execution_id)` and `revert_execution(execution_id)` for the Chat Agent, plus `accept_preview(preview_id)` and `dismiss_preview(preview_id)` for the Next Action Agent. Everything else—creating execution IDs, storing state fingerprints, deciding whether a speculative result can be promoted directly or must be replayed, serializing hidden attempts, trimming bulky old tool output, and pausing for approval—should be owned by the runtime. OpenAI’s result surfaces and `RunState`, Anthropic’s stop reasons, and VS Code’s review-before-apply metadata all support this style of contract. citeturn30view0turn30view2turn15view2turn30view4

A particularly strong pattern for Next Action is **promote or replay**. If the live board has not changed since the speculative attempt began, the runtime can promote the validated hidden result directly or fast-path it into one undoable live commit. If the board has changed, the runtime can either invalidate the preview or replay the operation log against the new live state and revalidate before acceptance. Fusion’s preview-result reuse is the closest product precedent for the first branch; FreeCAD transaction IDs and resumable run state are useful precedents for the bookkeeping. citeturn20view0turn8view0turn30view2

## Tool result semantics and observation design

Tool results should be factual, typed, and compact. Anthropic’s `stop_reason` model is a good reminder that the runtime should say **what happened**, not prescribe retry logic. Likewise, OpenAI’s result surfaces separate final output, run items, interruptions, and resumable state rather than collapsing everything into one blob. For KiSurf, every tool result should therefore include: status, execution metadata, affected handles, change summary, artifacts, diagnostics, validation summary, and any blocking or conflict reason. It should *not* contain instructions like “try again with X,” because retry policy belongs to the model and the runtime. citeturn15view2turn30view0turn30view2

A good baseline schema would look like this in spirit:

```json
{
  "status": "success | no_change | partial | blocked | invalid | failed | conflict",
  "execution": {
    "execution_id": "…",
    "mode": "live | speculative",
    "state_before": "fingerprint",
    "state_after": "fingerprint"
  },
  "targets": [{"id": "KIID…", "type": "track"}],
  "changes": {
    "created": ["…"],
    "modified": ["…"],
    "removed": ["…"],
    "undo_label": "Move diff pair",
    "op_count": 7
  },
  "artifacts": {
    "preview_id": "…",
    "snapshots": ["…"],
    "reports": ["…"]
  },
  "validation": {
    "drc_errors": 0,
    "drc_warnings": 1,
    "connectivity_changed": true
  },
  "diagnostics": [
    {"code": "VALUE_CLAMPED", "message": "Track width clamped to netclass minimum"}
  ]
}
```

The external KiCad Python/IPC docs are surprisingly helpful here as a reference point: `update_items` can return items different from the inputs when values are clamped; `ImportNetlistResult` already separates `error_count`, `warning_count`, and `report`; commit APIs distinguish open/push/drop; and some operations explicitly surface busy states around interactive behavior. That is the style of structured result an LLM can reason about well. citeturn35view2turn35view3turn36view0turn36view1

Observation should be **on-demand and scoped**, never automatic dumps of full board state or screenshots on every turn. OpenAI’s tool-output trimming docs are a good reminder that large tool outputs quickly become token ballast, and KiCad’s own APIs already support targeted observations such as selection, items by ID, bounding boxes, connected items, design rules, layer settings, and visibility state. The right move is to make observation a deliberate family of tools with filters for scope, type, layer, net, region, and verbosity. citeturn30view1turn34view0

The minimum observation surface I would ship is: a structural query tool, a scoped geometry query tool, a targeted validation tool, a snapshot/render tool, and a delta-inspection tool. KiCad’s native capabilities support all of those directions: the board/editor already has selection access, connectivity access, DRC support, item bounding boxes, layer appearance settings, 3D/update paths, and render/export functions; its update-from-schematic flow also already uses a “Changes To Be Applied” pane and deferred apply semantics, which is a strong UX precedent for previewable AI changes. For visual inspection in particular, the render tool should accept explicit scope parameters such as bounding box, selection, active layers, style overlays, and whether the state source is live or speculative. citeturn23view0turn29view0turn32search1turn34view0turn31search1turn22search0turn37view0

## Migration path, risks, and implementation spikes

The clean migration path is to unify Chat Agent and Next Action Agent around the same operation kernel first, then converge execution behavior second. Start by forcing all live Chat-Agent edits onto stable IDs, typed args, commit-grouped undo, and structured result payloads. Then introduce speculative execution contexts that can run the exact same operation logs without touching the live board. After that, add preview publication and acceptance, and lastly route all higher-level automation through the shared script backend rather than bespoke execution paths. This sequence mirrors how comparable systems separate capability, transaction state, and approval flows. citeturn6view0turn8view0turn20view0turn30view0turn30view2

The highest-value migration steps are these. First, define stable target handles everywhere, preferably using KiCad-native identities such as `KIID` and related path forms, so the model never sees raw pointers. Second, normalize every existing AI edit path onto commit/undo grouping with explicit result summaries. Third, introduce a hidden execution context abstraction that can run atomic ops, scripts, validation, and rendering without publishing changes. Fourth, implement preview artifacts and a user acceptance channel. Fifth, collapse one-off composite tools into either recipes built on the shared script backend or truly reusable wrappers with product semantics. Sixth, add runtime traces so every execution can be inspected by `execution_id` even if the model never manually manages the session lifecycle. citeturn29view0turn37view0turn36view0turn31search1turn30view0turn30view2

The main risks and tradeoffs that deserve implementation spikes are straightforward. The first is **state representation for speculative attempts**: full board clone, copy-on-write overlay, or journaled delta replay. Full clone is simplest but may be expensive on large designs; overlays are elegant but harder around routing, zone fill, and caches. The second is **replay determinism**: if a hidden attempt uses router or fill behavior tied to mutable global/editor state, promotion may diverge from preview. The third is **modal editor interaction**: KiCad already documents busy states for routing, zone filling, interactive move, dialogs, and other active tools, so the AI runtime needs an explicit arbitration model instead of pretending every call is always valid. The fourth is **script sandboxing inside the editor process**: Python is attractive because of KiCad history and user familiarity, but unrestricted embedding is risky; the capability facade matters more than the language. The fifth is **result summarization quality**: the runtime must explain clamped values, blocked calls, partial applications, and validation failures clearly enough for the model to reason without overloading context. citeturn23view0turn36view1turn36view0turn35view2turn2view3turn27search8turn30view1

The most important open question is not whether to have atomic ops plus scripts; it is whether the hidden attempt model should be implemented as a **true speculative board state** or as a **replayable command log over the live model**. My recommendation is to start with a real speculative state boundary, even if that means a coarse clone at first, because it matches the product requirement for the Next Action Agent: try actions internally, inspect and validate the result, and publish only if it is good enough. That requirement is much closer to Fusion preview reuse and Rhino’s internal temporary command state than to ordinary chatbot tool use. Once that works reliably, optimize the storage model. citeturn20view0turn9search7turn13view0

The bottom line is that KiSurf should be built as a **native, in-process editor runtime with a stable atomic capability kernel, a first-class execution/preview runtime, and a thin set of agent-facing tools—including one shared script backend—for both Chat Agent and Next Action Agent**. That design fits KiCad’s internal transaction/tool architecture, avoids the known pitfalls of raw scripting and external plugin assumptions, and matches the patterns that have worked in CAD, editor, and modern agent-tooling systems. citeturn6view0turn23view0turn3search0turn2view3turn26search1turn8view0turn20view0turn30view0turn15view0