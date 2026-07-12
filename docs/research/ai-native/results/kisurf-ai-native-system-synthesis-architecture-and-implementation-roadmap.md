# KiSurf AI Native System Architecture

本文是 KiSurf AI Native 的总架构文档。它不描述某一次 agent 执行流水线，也不替代 Chat Agent、Next Action Runtime、工具系统、上下文系统或实现计划的细节文档。

总架构只回答四个问题：

1. KiSurf AI Native 由哪些长期稳定的系统层组成。
2. Chat Agent 和 Next Action Agent 如何共享底座，但保持不同工作流。
3. 模型上下文、工具调用、脚本执行、preview、accept、undo 这些能力分别归属在哪一层。
4. 哪些原则不能被后续功能实现破坏。

实现时的权威顺序不是“读完本文就直接写代码”。本文只保留稳定分层和边界；具体执行契约以 Long-Term Agent Runtime 架构为准，详细实现路线和历史调研吸收记录分别在：

- `Long-Term Agent Runtime Architecture for KiSurf.md`

- `kisurf-ai-native-detailed-implementation-roadmap.md`

## 1. 总体结论

KiSurf AI Native 不是一个聊天插件，也不是一组 KiCad 菜单动作的包装。它应被设计成 KiCad 编辑器内部的一套 AI-native execution substrate：

```text
Model Provider
  -> Shared Agent Core
  -> Agent Session Runtime
  -> C++ Tool Registry / Projection / Executor
  -> KiCad Native Editor Integration
```

在这套底座之上有两个产品级 Agent：

```text
Chat Agent
  user-driven, live-board execution, direct undoable changes

Next Action Agent
  event-driven, hidden attempt, preview-first suggestion, explicit accept
```

两者共享 provider loop、message list、工具定义、脚本执行、context budget、memory、observability、tool result envelope 和 KiCad editor integration，但不共享上层工作流。

## 2. 稳定分层

### 2.1 Shared Agent Core

Agent Core 负责所有模型交互的通用机制：

- provider request / response；
- tool-call loop；
- message append；
- tool result append；
- streaming / cancellation；
- provider error classification；
- prompt trace；
- typed runtime events。

Agent Core 与具体工具定义无关。它不应该知道某个工具如何创建过孔、移动封装、渲染视图或执行脚本。它只负责：

```text
provider turn -> parse tool call -> AI_TOOL_EXECUTOR -> append tool result -> continue/stop
```

每次 provider call 使用当前：

```text
systemPrompt + transformed messages + toolsProjection
```

Chat 和 Next Action 的差异不通过复制 Core 实现，而通过 profile/policy 表达。

### 2.2 Agent Profile / Policy

Profile 是 Chat Agent 与 Next Action Agent 的差异来源。它控制：

- system prompt；
- tool allowlist；
- mutation target，live board 或 shadow board；
- context policy；
- validation policy；
- preview / accept policy；
- latency budget；
- cancellation behavior；
- write ownership。

因此，不应复制两套 Agent runtime。应维护一套 Agent Core，通过不同 Profile 表达不同工作流。

### 2.3 Agent Session Runtime

Session Runtime 负责会话生命周期，而不是让模型自己管理会话：

- new chat；
- transcript persistence；
- `AI_SESSION_ENTRY` 持久化；
- `AI_AGENT_MESSAGE_LIST` 维护；
- context transform；
- memory backend management and search-tool access；
- execution id / attempt id；
- cancellation；
- rollback target；
- event replay；
- observability。

`AI_SESSION_ENTRY` 是持久记录，不代表所有记录都进入模型输入。模型输入由 `AI_CONTEXT_TRANSFORM` 从 message list 和必要 summary 中生成。

模型只需要调用工具。是否创建 session、如何绑定 board、如何记录执行、如何回退，应由 runtime 自动处理。

### 2.4 Tool Registry / Execution Runtime

工具系统是模型影响 KiCad 的唯一正式入口。KiSurf 工具应收敛为 C++ base-class 架构：

```text
AI_TOOL_BASE / AI_TOOL_DEFINITION
  -> AI_TOOL_REGISTRY
  -> AI_MODEL_TOOL_PROJECTION
  -> AI_TOOL_EXECUTOR
  -> AI_TOOL_RESULT_ENVELOPE
```

模型可见的工具 taxonomy 只有两类：atomic capability 和 wrapper capability。这里的“两类”只描述模型能调用的工具颗粒度，不描述完整系统分层。

最终 Tool 模块决策是：所有工具都作为 C++ runtime module 继承统一 base/definition type，注册到同一个 `AI_TOOL_REGISTRY`，再按 Agent Profile 投影给模型。Agent Core 不知道工具实现，只把 provider tool call 交给 `AI_TOOL_EXECUTOR`；executor 是 lookup、schema validation、policy check、target binding、execution context、C++ `Execute()`、result envelope 和 logging 的唯一入口。Chat Agent 与 Next Action Agent 不复制工具协议，也不复制脚本执行框架。

完整系统实现仍必须包含内部 execution runtime / policy plane：它负责 live/speculative execution context、undo grouping、rollback、busy-state arbitration、preview/accept、execution id、attempt id 和 profile filtering。它不是第三类 model-facing tool，也不是普通 wrapper tool；脚本、候选生成和任何 mutation tool 都只能通过它执行，不能绕过它。

这层必须贴合 KiCad 原生编辑器语义：`BOARD_COMMIT` / commit model 是 AI live edit 的 undo grouping 边界，编辑器 busy-state / command-acceptance gate 是工具能否执行的入口条件。Chat、Next Action、脚本和候选生成都不能绕过这个运行时边界直接修改 raw board object。

每一次 Agent action 都应运行在 runtime 创建的 execution context 中。Chat execution context 默认绑定 live board；一条用户消息开始时打开 request transaction，该 agent run 中所有 mutation tool 和脚本执行共同加入它，结束时最多形成一个用户可理解的 KiCad undo step。只读请求不创建 `BOARD_COMMIT`，但工具仍返回 execution id 和事实性 result envelope。Next Action execution context 默认绑定 hidden / speculative target，内部可以多轮尝试、观察、验证和回滚；render 只产生 internal artifact，publish 是 runtime promotion，Accept 经 lease / token / fingerprint / validation gate 后 replay 或 promote 到 live board。

Agent Core 不对用户原句或 assistant 正文做领域语义拦截。它不能通过“删除 / remove / clear”等关键词决定 `DeleteItems` 是否允许，也不能根据“没有 / no / zero”等词猜测模型回答是否与 board tool result 矛盾。是否需要查询、删除、重新布线或继续调用工具由模型决定；Runtime 只校验结构化 tool call、能力投影、参数、目标、编辑器状态和事务权限，并把工具事实原样送回下一轮。

Atomic capability 和 wrapper capability 只是工具颗粒度分类。Wrapper 只有在提供 control flow、human-facing workflow 或 cross-operation reuse 时才应存在；少量 atomic capability 的普通组合应优先用 script / recipe / internal helper 表达，而不是继续增加一次性 model-facing 工具。

Provider-callable tool 还必须满足 in-process runtime 准入条件：它能由 C++ registry 投影，能由统一 executor 执行，能在 stable handle 或明确 scope 上工作，能被 live commit 或 hidden attempt journal 回滚/审计，并且能返回标准 tool result envelope。不能满足这些条件的封装只能作为内部 helper，不能暴露给模型。

这条准入条件优先于“工具是否好用”。一个工具即使对模型很方便，只要它需要 raw board pointer、绕过 `AI_TOOL_EXECUTOR`、绕过 KiCad busy-state gate、不能形成 undo / journal boundary、不能返回事实性 envelope，或者把 publish / accept 当成普通副作用，它就不能进入 provider catalog。对应能力应先收敛为 native runtime helper，再由 C++ tool base class 重新包装和投影。

工具 surface 不做旧接口兼容。Provider 只接收当前 registry projection 和当前 JSON schema；schema 变更时，旧字段、旧快捷参数和 handler 里的参数归一化逻辑应直接删除。错误处理只说明当前调用为什么不符合当前 contract，例如 `malformed_arguments` / `invalid_arguments`，不把旧接口继续作为隐式 fallback。`kisurf_query_items` 的当前规范就是单一顶层 `filter` 对象，过滤字段不再作为顶层快捷参数存在。

#### AI_TOOL_BASE / AI_TOOL_DEFINITION

所有工具继承统一 C++ 基类，提供：

- name；
- description；
- parameter schema；
- effect class；
- capability flags；
- target requirements；
- `Execute`。

工具可以是原子操作，也可以是包装能力，但定义机制只有一套。

工具系统必须分清 runtime definition、model projection 和 model-visible result 三种视图。Runtime definition 是完整 C++ 工具类和 editor dependency；model projection 只是 provider 调用所需的 name、description、schema、effect/result kind 和必要约束；model-visible result 只能由统一 executor 标准化成 `AI_TOOL_RESULT_ENVELOPE`。新增工具不能在 handler 中单独拼 provider-facing schema，也不能绕过 envelope 返回第二套成功/失败协议。

#### AI_TOOL_REGISTRY

Registry 保存完整 runtime definition：

- C++ tool 实例；
- 参数校验；
- effect class；
- profile metadata；
- target binding requirement；
- editor integration dependency；
- internal error handling；
- observability metadata。

Registry 支持按 Agent Profile 过滤工具。

#### AI_MODEL_TOOL_PROJECTION

Provider 只拿模型执行工具所需的信息：

- name；
- description；
- parameters/schema；
- 必要的 effect / result 语义；
- result schema / result kind；
- 少量使用约束。

这里的“最小投影”不是只给函数名和参数，而是只给模型完成一次正确工具调用所需的信息。模型可以看到必要的状态影响、结果 envelope 形状和短使用约束；但不应该看到 runtime handler、UI renderer、权限实现、raw KiCad pointer、undo/journal 实现细节、preview / accept gate 内部状态、具体 target binding，或 raw `capability_flags`、`target_requirements`、`policy_requirements`、`observability_metadata`。这些 runtime metadata 可以保留在 C++ registry / internal projection 中供 executor、profile filtering、测试和审计使用，不直接进入 provider function catalog。

#### AI_TOOL_EXECUTOR

Executor 是唯一工具执行入口。Agent Core 解析 provider tool call 后，只调用 executor。Executor 负责：

- tool lookup；
- argument validation；
- policy check；
- target binding；
- execution id 或 attempt id 创建；
- 调用 C++ `Execute`；
- 结果标准化；
- event logging。

现有 atomic operations、脚本执行、候选生成、观测、验证、渲染都应迁移到这套 registry/executor 模型下。

Atomic operation 的粒度应是语义上有意义、可逆、可观察的 editor capability，而不是字段级 setter。脚本执行是 wrapper tool，但必须通过 capability facade lower 成同一套 atomic operation / operation log；Chat profile 下加入当前 request-level live-board undo transaction，Next Action profile 下进入 hidden attempt / journal / preview gate。

Atomic capability 应基于 stable handle 或明确 scope，能返回 created / modified / removed / blocked / no_change / validation facts 等固定结果语义。字段级修改可以作为 typed patch object 的一部分存在，但不应成为大量独立 model-facing micro tools。

从 `In-Process Tool Architecture for an AI-Native KiCad Editor.md` 吸收后的更严格判断是：atomic operation kernel 不是“把 KiCad 内部 setter 全部暴露给模型”。一个 atomic capability 必须是 medium-grain editor capability，至少满足三点：能在 stable handle / 明确 scope 上工作，能被 runtime 放入 live commit 或 hidden journal / rollback boundary，能用固定 result envelope 说明它 inspected / changed / derived 了什么。`set_x`、`set_y`、`toggle_bit` 这类字段级动作只适合作为 typed patch object 的字段，不适合作为独立 provider-callable tool。

Atomic capability 的覆盖范围应按能力家族评审，而不是按当前已有工具名倒推。长期 vocabulary 至少覆盖 query / observation、mutation、validation、rendering 与 editor-view control。Query / observation 负责 selection、item lookup、bbox、neighbor、net membership、connectivity、visibility、design rules、layers、stackup 等事实；mutation 负责 create、update、delete、move / rotate、assign net / layer / class、selection change、rule change、controlled route / fill / refill 等可回滚编辑；validation 负责 DRC / ERC subset、connectivity rebuild、collision / clearance check、rule parsing、manufacturability check 等客观反馈；rendering 只负责生成 2D / preview / diff / 3D artifact；editor-view control 独立负责用户可见 canvas 的 layer visibility 与 viewport navigation。工具清单是否足够，不看是否枚举了所有组合动作，而看这些能力是否能通过 stable handle、scope、typed patch 和 script composition 支撑模型完成任务。

Wrapper capability 也不能成为无限增长的组合工具集合。只有当封装提供 control flow、human-facing workflow 或 cross-operation reuse 时，才值得成为 dedicated wrapper；普通的几步 atomic 组合应优先通过 script / recipe / internal helper 表达。脚本执行本身就是 wrapper tool，但脚本只能拿 capability facade，并 lower 成 operation log / journal；它不能拿 raw `BOARD*`、`BOARD_ITEM*`、`pcbnew.GetBoard()` 或 unrestricted editor globals，也不能绕过 executor 直接写内存。

因此后续评审新工具时，问题顺序应是：它是否能通过 C++ registry 投影，是否能由统一 executor 执行，是否有明确 execution context，是否能进入 commit / rollback / journal boundary，是否返回事实性 `AI_TOOL_RESULT_ENVELOPE`。只有这些都成立后，再讨论它是 atomic capability 还是 wrapper capability。

最终 Tool 模块规范还包含一个明确替换方向：Chat Agent 和 Next Action Agent 不应维护两套脚本执行框架。目标架构中，脚本执行收敛为同一个 `AI_SCRIPT_EXECUTION_SERVICE` 和同一个 model-facing wrapper tool，例如 `kisurf_run_script(script, language, options)`。Chat profile 把该工具绑定到 live board，脚本变化加入当前 user-request transaction；同一 agent run 中多个 mutation tool 和脚本最终最多形成一个 KiCad undoable commit。只读脚本仍返回 execution id 和事实结果，但不创建空 undo。Next Action profile 把同一个工具绑定到 hidden attempt，脚本 lowered operations 进入 hidden journal，经过 render / validate / review / preview gate 后才可能 Accept 到 live board。当前 Chat 与 Next Action 的 provider-visible script wrapper 名称都已使用 canonical `kisurf_run_script`；`AI_SCRIPT_EXECUTION_SERVICE` 已承担共享参数 contract / validation / extraction、Python script request binding、Python worker invocation、worker result target validation、budget enforcement 和 result payload assembly；Next Action 内部仍通过 bounded operation lowering 写入 hidden journal，后续按最新规范替换内部实现时不保留旧工具名或旧参数兼容分支。

板上图像能力只定义一份：`kisurf_get_board_view({})` 是 Chat 与 Next Action 共用的唯一 board-image tool，只原样捕获当前可见 canvas。`kisurf_set_board_layer_visibility` 独立控制 named board layers，`kisurf_navigate_board_view` 独立控制 zoom / fit / center；二者修改共享 KIGFX view 后保持结果，但不负责截图。runtime profile 自动把截图目标绑定到 Chat live board 或 Next Action active hidden attempt。成功图像通过 typed image sidecar 进入多模态 provider message，JSON 只包含当前视图与 provenance 元数据。它不是实时推流，也不在每轮上下文中自动截图。

Next Action 同样遵守按需上下文原则。semantic event 触发后的第一轮只发送有界事件摘要，不发送完整 visible-object、board-summary、routing/placement geometry 或 panel schema。有界 work-state packet 由 `observation_read` 在模型明确调用时从本轮 context snapshot 生成，并作为 tool result 进入下一轮；数组、嵌套、超长字符串和总序列化体积都有硬限制，超限部分必须给出 omission facts 和后续专用工具指引。该工具只读结构化事实；画面仍只能通过 `kisurf_get_board_view({})` 获取，图层和 viewport 仍只能通过各自的控制工具修改。

模型不管理 session、checkpoint、undo commit 或 hidden attempt。Runtime 自动创建 execution context、分配 `execution_id` / `attempt_id`、记录版本指纹和 execution record。模型需要回看或撤回时，只使用引用型工具，例如 inspect / revert execution；普通工具和脚本工具的返回结果必须包含事实性执行摘要，而不是让模型理解 KiCad 内部 transaction 细节。

工具失败语义也按最新规范收敛：工具只返回事实，例如 status、error code、invalid field、blocked reason、affected handles、validation facts、diagnostics、execution id；不在工具描述或失败 payload 中写 retry / retryable / retry_hint / fallback strategy。这类策略属于 Agent prompt、profile policy 或模型推理，不属于工具 contract。

### 2.5 KiCad Native Editor Integration

KiSurf 的优势来自 native integration，不来自外部 IPC 脚本包装。Editor Integration 负责：

- live board truth；
- shadow board / hidden attempt；
- object handles；
- native undo；
- KIGFX preview；
- DRC / rule validation；
- viewport / visual observation；
- selection / tool state；
- panel / table surface state；
- board commit。

所有对 KiCad 对象的最终写入都必须通过这一层完成。

KiCad IPC / Python API 可以作为 stable schema、typed payload、ID-based query/update 的设计参考，但 KiSurf 不应把 raw Python board binding、`pcbnew.GetBoard()` 或旧 action-plugin 式直接对象访问作为 Agent 合同。模型和脚本只接触 capability facade；真实写入由 native integration 和 executor 统一完成。

从 in-process tool architecture 调研吸收后的总架构约束是：KiCad 原生 tool/action、commit/undo、busy-state gate、stable `KIID` identity、KIGFX view、DRC/connectivity 和 preview infrastructure 是 KiSurf runtime 的底座，不是模型上下文的一部分。模型只看到被 profile 过滤后的 tool projection；执行时统一进入 C++ executor，由 runtime 决定 live edit、hidden attempt、rollback、preview publish、promote/replay/invalidate 和 undo grouping。任何绕过这些 native runtime boundary 的便利封装，都不能成为 provider-callable tool。

## 3. 两个 Agent 的边界

### 3.1 Chat Agent

Chat Agent 是用户主动发起的执行型 Agent。它的定位类似 Codex 操作代码仓库，只是操作对象变成 KiCad 工程。

Chat Agent 的规则：

- 用户通过聊天提出任务；
- Agent 调用工具完成任务；
- 修改直接作用在 live board；
- 每次执行形成可 undo 的编辑；
- 对删除、创建、移动、修改、放置、绘制、排列、排序、对齐等修改类任务，query-only 不能算完成；runtime 必须要求执行投影 catalog 中具备 `live_mutation` effect 的工具，并以统一 `AI_TOOL_RESULT_ENVELOPE` 中的 `effect`、`state_changed` / `board_changed` 判断是否真的完成修改；不能用具体工具名硬编码判断，否则阻断最终回答并返回明确失败语义；
- 用户通过 KiCad Undo 回退；
- Chat UI 不需要 Show / Accept / Reject；
- Chat 不应被动携带大量 board state 或截图；
- board state、视觉图、选区、网络、层、DRC 等都应通过工具按需获取。

Chat Agent 需要的是直接、可靠、可解释的工具执行能力，而不是 preview-first 流程。

### 3.2 Next Action Agent

Next Action Agent 是后台建议型 Agent。它不等待用户明确下达任务，而是根据工程师当前工作状态预测下一步可能动作。

Next Action Agent 的规则：

- 由 semantic editor event 驱动；
- raw mouse move 等低级事件只用于调度和取消，不直接触发模型；
- 在 shadow board 或 hidden surface 中尝试；
- 尝试过程中可调用工具观察、修改、验证、回滚；
- 只有 review 和 runtime gate 通过后，才发布用户可见 preview；
- 用户 Accept 后 replay exact journal 到 live board；
- stale、lease mismatch、base hash mismatch、validation failure 都必须拒绝 accept；
- Next Action 的 preview 出现在用户工作界面，不属于聊天 panel。

Next Action 的 `observe -> act -> render/validate -> review -> publish` 是它自己的 runtime contract，不是 KiSurf 总架构本身。

## 4. 上下文原则

KiSurf 不应把当前 board、截图、历史细节、activity timeline 周期性塞进每次模型输入。

默认 provider context 是：

```text
AI_PROVIDER_CONTEXT =
  system prompt
  + transformed message list
  + current tools projection
```

上下文主干是 `AI_AGENT_MESSAGE_LIST`。每次执行把 user、assistant、tool call、tool result append 到 messages。`AI_CONTEXT_TRANSFORM` 只在累计模型输出 token 达到阈值时过滤和压缩 message list，并保留已经选定的 session summary。Tool result 和类型化图像不计入这个阈值，也不因为独立预算而截断。durable memory / local text memory 不默认作为 provider input block 注入；模型需要时通过工具查询。

其他信息通过工具按需获取：

- board summary；
- item query；
- selection；
- nets / layers / rules；
- viewport；
- visual frame；
- DRC / validation；
- panel/table state；
- activity timeline；
- durable memory / local text memory search。

当前实现状态：`kisurf_search_memory` 是统一 registry 下的只读 C++ 工具。Chat Agent 和 Next Action Agent 都可以通过工具投影使用它来查询 durable memory 和本地纯文本索引；查询结果作为 tool result 进入 message list，而不是每轮 provider call 自动塞入上下文。

当前实现状态：`kisurf_query_items` 已作为 bounded observation tool 处理。current-board adapter 和 session/shadow query 默认最多返回 200 个 item，`max_items` 可由模型显式设置但硬上限为 1000，并支持 0-based `offset` 分页；返回结果包含 `total_count`、`returned_count`、`truncated`、`max_items`、`offset`。这保证大板查询不会把完整对象列表塞进 provider context，模型需要更多细节时应继续使用更窄的 filter 或 `offset + max_items` 后续查询。

上下文压缩只在接近模型预算时触发。默认 policy：

- 能读取模型 context length 时，80% 作为累计模型输出 token 的压缩阈值；
- 不能读取时，默认按 200K context length、160K 模型输出 token 阈值处理；
- 不应每次请求都压缩；
- provider completion/output usage 优先，缺失时估算模型生成内容；
- user/system text、tool catalog、tool execution result 和类型化图像当前不计入该阈值；
- Chat 与 Next Action 不设置独立的 tool-result、visual、activity、memory 或 request-kind context budget。

压缩对象是 message list 和 session-visible summaries，不是 live board truth。当前 board truth 永远来自 KiCad runtime 和工具查询。

## 5. 工具语义原则

工具面向模型时必须有清晰合同：

- 工具名表达能力，不表达模型策略；
- 参数 schema 明确；
- 成功语义结构化；
- 失败语义结构化；
- 失败只说明事实和原因，不写 retry 流程；
- retry、repair、fallback 由 Agent Profile / system prompt / runtime policy 控制；
- 工具不能伪造成功；
- 工具不能把候选生成误包装成已执行修改；
- publish / accept 不是普通工具权限。

具体工具内部可以返回结构化结果，也可以抛出 runtime error。统一 executor 必须把结果转换为 model-visible `AI_TOOL_RESULT_ENVELOPE`：

- `status`，默认 vocabulary 为 `success`、`no_change`、`partial`、`blocked`、`invalid`、`conflict`、`failed`；
- `error_code`，失败时；
- `message`；
- `details`；
- `effect`，说明是否产生状态变化；
- `execution_id` 或 `attempt_id`，如果存在；
- artifact/handle/validation facts，按需。

clamp、normalization、skipped target、validation issue、busy state、stale base、lease mismatch 等细节进入 diagnostics / details / validation / blocking state。工具描述和失败结果只提供事实，不绑定 retry 策略。

当前实现状态：统一 tool registry 已加入只读 `kisurf_inspect_execution` 工具。模型可以用此前 tool result envelope 返回的 `execution_id` 查询该次执行的工具名、请求参数、执行状态、错误语义和结果 payload。查询失败返回 `execution_not_found` / no-state-change envelope；该工具不修改 board，也不承担 retry/repair 策略。

Chat registry 也加入了 `kisurf_revert_execution`，但只在运行时提供真实 `AI_EXECUTION_REVERT_SERVICE` 时暴露。该工具不会伪造 rollback：它只接受成功、state-changing、`live_mutation` 的历史 execution，并由 runtime service 绑定实际 undo/rollback 机制。PCB live-frame 路径当前通过 KiCad undo 栈实现，要求目标 execution 对应的 `AI chat current-board edit #<execution_id>` 仍在 undo 栈顶部；不满足时返回事实性失败，例如 `execution_not_found`、`execution_not_revertible`、`execution_not_at_undo_top` 或 `execution_revert_not_supported`，且不产生 state change。

`AI_TOOL_EXECUTOR` 分配 execution id 时会从共享 `AI_ACTIVITY_LOG` 中已有 tool result envelope 恢复最大 `execution_id + 1`。因此 panel 重新配置 registry / executor 后不会在同一个 activity log 中复用旧 id，inspect / revert execution 的引用不会因为 executor 生命周期重置而指向错误记录。

Next Action runtime 的 decision、hidden attempt、render / validation 和 review 阶段也共用 runtime-owned `AI_ACTIVITY_LOG`；各阶段的临时 executor 不得拥有各自的 id 序列。observation、mutation、validation 等结果因此获得严格递增的 execution id，并可由 attempt provenance 唯一引用。

## 6. Preview 和 Accept 原则

Preview-first 只属于建议型或后台型工作流，不应强行套到 Chat Agent 上。

Chat Agent：

- live mutation；
- native undo；
- 不需要 preview accept。

Next Action Agent：

- hidden attempt；
- internal preview；
- published preview；
- preview lease；
- accept ownership token；
- accept gate；
- exact journal replay；
- one undoable live commit。

Accept 采用 promote-or-replay 策略：base fingerprint 未变化时可 fast-path apply；live board 已变化时必须 invalidate preview，或按 journal replay 后重新 validation。这个判断属于 runtime gate，不属于模型工具自由决定。

这两个工作流可以共享 preview manager、validation、journal 和 commit helper，但不能共享 UI 交互语义。

## 7. Memory / Retrieval 原则

当前阶段只做本地文本检索，不引入 embedding。

Memory 的职责：

- 保存用户偏好；
- 保存项目约定；
- 保存重要执行摘要；
- 保存失败原因和修复结果；
- 支持 new chat 后的必要延续。

Memory 不应替代工具查询。当前 board truth 永远来自 KiCad runtime，不来自历史文本。

## 8. 实现边界

总架构层只定义长期边界。具体实现放到子文档：

- Chat Agent runtime；
- Next Action runtime；
- Tool registry；
- Atomic operation vocabulary；
- Script execution；
- Context budget and memory；
- Visual observation；
- Preview / accept governance；
- GUI design；
- test plan。

后续实现时应遵守一个约束：新增能力只能扩展某一层的职责，不能绕过层边界。

例如：

- 新增 routing candidate generator：属于 wrapper tool，不拥有 publish 权限。
- 新增 DRC 检查：属于 validation tool，也可被 gate 强制调用。
- 新增视觉观察：属于 observation tool，不应变成默认 prompt payload。
- 新增 Chat CRUD 能力：走 live-board tool execution，不走 Next Action preview gate。
- 新增 Next Action placement 能力：走 hidden attempt 和 published preview，不直接写 live board。

Observation 工具默认必须是 bounded / scoped contract。以 `kisurf_query_items` 为例，默认只返回有限数量的 item，并通过 `total_count`、`returned_count`、`truncated`、`max_items`、`offset` 告诉模型事实；需要枚举更多对象时，模型显式传 `max_items` 或分页。对于“删除所有布线 / 清空某类对象”这种大集合修改，正确路径不是依赖默认 query 返回全部 handles，而是调用带明确 `filter` 的 mutation 工具，让 executor 在当前 board target 上执行一次 bulk edit，并形成一个 undoable execution。

Chat 脚本工具也遵守同一 observation 原则。`kisurf_run_script` 不给 Python raw board object；当脚本需要当前板上对象事实来做排序、循环或批量规划时，模型应使用同一次工具调用里的 `queries[]` 参数预取 bounded facts，runtime 再把这些 facts 注入 Python SDK facade。这样脚本仍通过工具观察 board truth，同时避免把完整 board state 被动塞进 provider context。

当前生产 Chat 路径已经收敛到统一 C++ tool registry/executor：`AI_RUNTIME` / `AI_AGENT_PANEL_MODEL` 不再提供 legacy `SetToolCallHandler()` 执行入口，provider tool calls 只进入 `AI_TOOL_EXECUTOR`。`AI_SESSION_TOOL_CALL_HANDLER` 和 `AI_MARSHALLED_TOOL_CALL_HANDLER` 仍可作为 session tool 的内部 target / 线程封送层，但不能作为 Agent Core 的独立执行入口；旧 `AI_TOOL_CALL_DISPATCHER` 已删除，后续不能恢复“逐个 handler 试探 unknown_tool”的 model-facing 执行路径。新增工具必须注册为 `AI_TOOL_BASE`，由 registry projection 暴露给模型，并由 executor 统一执行。

在进入全面迁移前，必须把 execution runtime 相关风险作为源码 spike 验证，而不是在文档里默认成立：

- hidden attempt 的 state representation：full board clone、copy-on-write overlay、journaled delta replay 哪个先落地；
- 当前 MVP 已先落地可靠的 speculative session boundary：Next Action attempt 使用独立 `AI_EXECUTION_SESSION`、checkpoint、journal、render facts、validation facts、preview lease 和 accept token；publish 前不能写 live board。GUI smoke 第二阶段已在真实 `pic_programmer` demo board 上验证本地 `pcbnew` 主窗口可启动、标题为 `pic_programmer — PCB Editor`、真实 PCB 布局可见、Agent panel 已打开、Chat 输入框可交互且输入后 `Send` 可用、Chat panel 无 Show / Accept / Reject 按钮、`Next Action Agent` 开关开启后 6 秒内窗口仍可截图/读取且进程 responding，并且本轮未出现新的 DLL / 系统错误 / fatal error 顶层窗口。真实 GUI 快捷键 Accept 和完整 provider-driven preview / Accept GUI 端到端仍是后续 smoke / manual validation 项，不能用 headless QA 或进程响应替代。后续 spike 继续验证 routing、zone fill、connectivity cache、large-board performance，以及完整 provider-driven preview materialization 和 Accept GUI 端到端；
- hidden attempt 到 live board 的 replay determinism：router、zone refill、DRC、netclass clamp、auto geometry 是否能复现 preview；
- KiCad busy-state arbitration：active tool、modal dialog、blocked undo、long-running operation 是否允许执行工具；
- commit / undo grouping：Chat 每次 executor execution 一个 undo step，脚本执行作为一个工具形成一个 undo step，Next Action Accept replay 一个 undo step；
- script capability facade：Python script 不能拿 raw board pointer，所有 mutation 必须 lower 到同一 atomic kernel / journal；
- result summarization：blocked、partial、clamped、no_change、validation issue、artifact reference、execution id / attempt id 必须足够模型继续推理，且不写 retry 策略。

## 9. 当前架构判断

最终架构判断如下：

1. **共享底座，不共享工作流。**
   Chat Agent 和 Next Action Agent 应共享 Agent Core、Session Runtime、Tool Registry、Execution Runtime 和 Editor Integration。

2. **模型负责语义决策，runtime 负责事实和权限。**
   模型选择工具和解释结果；C++ runtime 管理 board truth、validation、preview、accept、undo、rollback。

3. **工具按需提供上下文。**
   不把大图、大 board dump、大 activity log 默认注入模型输入。

4. **Chat 直接执行，Next Action 先 preview。**
   Chat 面向用户命令；Next Action 面向后台建议。这是产品工作流差异，不是底层工具差异。

5. **工具定义维护一份，按 profile 投影。**
   C++ registry 保存完整 runtime definition；provider 只拿模型需要的 tool projection。

6. **总架构不等于执行流水线。**
   执行流水线是各 Agent profile 的 runtime contract。总架构只定义这些 contract 运行在哪些长期稳定的层上。

## 10. Tool 模块最终契约

本节吸收 Codex 线程 `019ec6bd-4abd-7f30-a8b6-926b7e3389c7` 最后部分的 Tool 模块讨论。后续实现和评审以这组规则为准：

- 模型可见工具只有两类：atomic capability 和 wrapper capability。Execution runtime / policy plane 是内部执行平面，不是第三类 provider-facing tool。
- 所有工具都必须实现为 C++ runtime module，继承统一 tool base / definition，注册到 `AI_TOOL_REGISTRY`，再按 Agent Profile 投影给模型。定义了工具不等于暴露给模型；模型只能看到 profile 过滤后的 `AI_MODEL_TOOL_PROJECTION`。
- 模型只看到调用工具所需的 projection：name、description、parameter schema、必要使用约束和事实性 result envelope 语义；不能看到 handler、raw pointer、UI renderer、undo/journal、preview/accept gate 或具体 target binding。
- 不能在 prompt、provider request、handler 或 workflow 里手写另一套工具协议。Provider catalog 必须由 registry projection 生成。
- Agent Core 与具体工具定义无关。Core 只维护 provider turn、message list、tool-call loop、tool result append、cancel / stop condition；解析到 tool call 后只能交给 `AI_TOOL_EXECUTOR`。
- `AI_TOOL_EXECUTOR` 是唯一执行入口，负责 lookup、schema validation、policy check、target binding、execution context、C++ `Execute()`、result normalization 和 logging。
- Atomic capability 只定义一份；Chat Agent 和 Next Action Agent 通过 profile projection 暴露不同子集和不同执行 target，不能复制两套原子操作定义。
- Wrapper capability 只允许三类长期稳定入口：脚本/control-flow、人类可见 runtime workflow、以及高频跨任务复用的 stable capability。普通组合动作进入 script、recipe、internal helper 或 candidate generator，不能继续扩张成一次性 model-facing tool。
- `kisurf_run_script` 是 canonical script wrapper tool。Chat Agent 和 Next Action Agent 共用同一个 script backend、Python capability facade、atomic operation registry、operation lowering 和 result envelope；差异只来自 profile policy。
- 模型不管理 open session、checkpoint、undo commit、hidden attempt、preview lease 或 accept ownership。Runtime 自动创建 execution context，返回 `execution_id` / `attempt_id`，并只投影必要的引用型工具，例如 inspect / revert execution。
- Chat profile 下，一条用户消息触发的完整 agent run 是一个 KiCad undoable boundary；其中多个 tool execution 和脚本执行共同加入一个 request transaction，只读请求不创建空 undo。
- Next Action profile 下，mutation 进入 hidden attempt / journal；只有 review / gate 通过后 publish preview，Accept 后再 replay / promote 到 live board。
- Tool description、parameter schema 和 failure result 只表达工具能力、参数、约束和事实性结果，不写 retry、retryable、retry hint、correction 或 fallback strategy。
- Tool result 必须由 executor 包装成统一 `AI_TOOL_RESULT_ENVELOPE`。成功、失败、blocked、invalid、conflict、partial、no_change、changed handles、validation facts、diagnostics、execution id / attempt id 都是事实；工具内部不得绕过 envelope 形成第二套模型可见结果协议。
- 上下文主干是 `system prompt + message list + tools projection`。Board state、visual frame、activity timeline、DRC、memory search 等能力通过工具按需获取，作为 tool result 进入 message list；唯一压缩阈值只累计模型输出 token，达到配置 context length 的 80%（未知则 200K/160K）时才优化 message list。工具结果和类型化图像不计入该阈值，也没有独立预算。
- 不做旧 schema、旧工具名、旧参数快捷写法的兼容层。规范变化时按最新 registry projection 直接替换。
