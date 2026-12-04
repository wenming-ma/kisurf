# Long-Term Agent Runtime Architecture for KiSurf

本文是 KiSurf 后续 Agent Runtime 的实现依据。它吸收 Pi-style agent loop 中适合 KiSurf 的核心思想，但不照搬 Pi 的 TypeScript extension、TUI 或外部插件机制。

KiSurf 的结论是：**Agent Core Loop 与工具实现解耦；工具系统是 C++ 基类 + 注册表 + 模型投影 + 统一执行入口；上下文主干是 message list，而不是每轮重建一个巨大 board packet。**

最新的 `In-Process Tool Architecture for an AI-Native KiCad Editor.md` 调研已经吸收到本文档。它对本文的约束是：KiSurf 的长期形态不是外部 IPC 插件，也不是 raw Python board scripting，而是 KiCad 进程内的 native editor runtime；模型看到的是稳定 capability projection，所有写入、观察、验证、preview 和 accept 都必须穿过 C++ 工具与编辑器服务。编辑器 busy-state gate、stable handle、Next Action operation journal、scoped observation 和 factual tool result envelope 是实现约束。具体工具如果自然使用 KiCad `BOARD_COMMIT`，就保留 KiCad 原生行为；Agent Core 和统一 Tool Executor 不额外组织 Undo 或 commit。

## 1. Core Architecture

KiSurf AI Native runtime 应收敛为：

```text
Provider
  -> Shared Agent Core
  -> Agent Session Runtime
  -> C++ Tool Registry / Projection / Executor
  -> KiCad Native Editor Integration
```

在这套底座之上运行两个 profile：

```text
Chat Agent
  user-driven, direct live-board execution

Next Action Agent
  event-driven, hidden attempt, preview-first suggestion, explicit accept
```

两者共享 provider loop、message list、tool-call loop、工具定义、脚本执行、context budget、memory、tool result envelope、日志和 KiCad editor integration。差异来自 profile/policy，不来自两套 agent loop。

## 2. KiSurf Runtime Implementation Model

本设计借鉴 Pi-style thin agent loop：Agent Core 只管模型回合、消息流和工具调用调度，不把工具实现、UI、业务 workflow 写进 Core。

KiSurf 的实现不是复刻 Pi。KiSurf 的真实实现应按以下层次落地：

```text
AI_PROVIDER
  -> AI_AGENT_CORE
  -> AI_AGENT_SESSION_RUNTIME
  -> AI_TOOL_REGISTRY / AI_MODEL_TOOL_PROJECTION / AI_TOOL_EXECUTOR
  -> KiCad Native Editor Integration
```

### 2.1 AI_AGENT_CORE

`AI_AGENT_CORE` 是共享执行流。它只负责一次或多次 provider turn 的通用机制：

- 接收外部 runtime 已经编译好的 Agent Profile / config；
- 接收或构造 `AI_PROVIDER_CONTEXT`；
- 调用 provider；
- 接收 typed assistant content blocks，包括 reasoning、normal text 和 tool calls；
- 把 tool call 交给 `AI_TOOL_EXECUTOR`；
- 把 `AI_TOOL_RESULT_ENVELOPE` append 成 tool result message；
- 判断是否继续下一轮 tool-call loop；
- 处理 cancellation、provider failure、重复调用保护和显式停止条件；
- Chat 在接受发送时分配请求编号；停止按钮和语义 UI 操作取消同一个正在执行或等待派发的请求。停止不会改写已结束请求的日志，不会撤销已经完成的编辑；尚未执行的编辑在进入编辑器主线程时检查取消状态。
- 记录 prompt trace 和 runtime events。

Core 不直接知道 PCB、schematic、panel、preview、accept、undo、DRC 或 Python worker 的实现细节。Core 的唯一工具依赖是 executor 接口。

当前实现状态：`AI_AGENT_CORE_CONTEXT` 已包含 `AI_AGENT_PROFILE_POLICY*`、`m_AgentKind` 和 `m_RuntimeName`。`AI_RUNTIME::Submit()` 负责选择 Chat profile policy，并分别注入 `chat` provenance identity 与 `AI_RUNTIME` runtime identity；Next Action 装配层注入 `next_action` 与 `AI_NEXT_ACTION_RUNTIME`。Profile policy 当前只提供 system prompt；Core 不根据用户自然语言猜测某个工具是否“必须”调用，也不根据 assistant 正文猜测 board truth、mutation 完成度或所谓 destructive intent。Agent kind 只用于 artifact / trace provenance，runtime name 只用于运行时诊断和 recovery 标识。

这是硬边界：工具是否执行只由 provider 的结构化 tool call、registry projection、schema validation、profile capability、target binding 和编辑器当前可执行状态决定。诸如“重新布线”是否隐含删除旧走线，属于模型的任务规划；Runtime 不要求用户原句必须出现“删除 / remove / clear”等字面词。工具结果成功或失败都作为事实性 `tool_result` 返回模型，Core 不用关键词规则补问、拦截或重写模型的最终文字。

当前实现状态补充：`AI_AGENT_CORE_CONTEXT` 已加入 `m_ToolProfileContext`。Core 仍然只依赖 `AI_TOOL_EXECUTOR`，但在执行 provider tool call 时会把该 workflow/profile context 原样透传给 executor；具体 tool 可以继续通过 `AI_TOOL_EXECUTION_CONTEXT::m_ProfileContext` 获取 Next Action attempt binding、surface binding 或其他 workflow runtime state。

当前实现状态补充：Next Action 的 provider/tool-call loop 已迁移到共享 `AI_AGENT_CORE`。`AI_NEXT_ACTION_RUNTIME::generateWithToolLoop()` 不再自己调用 `m_Provider->Generate()` 维护本地工具循环，而是构建 `AI_TOOL_REGISTRY + AI_TOOL_EXECUTOR + AI_AGENT_CORE_CONTEXT` 后调用 `AI_AGENT_CORE::Run()`。Next Action 的差异通过 Core context 注入：`m_AgentKind=next_action` 保证 visual / recovery artifact provenance 正确，`m_RuntimeName=AI_NEXT_ACTION_RUNTIME` 提供独立 runtime identity；`m_AfterToolResult` 负责 validation crop/report、审计归档和 attempt validation facts 写回；`m_AfterToolRound` 负责 attempt provenance 同步。共享 Core 不设置独立的 tool-round budget；provider 可以持续调用工具，直到返回正常结果、用户取消、上下文策略介入、发生 terminal failure，或重复调用保护终止循环。Chat 与 Next Action 不再拥有独立的 tool-result、activity、memory 或 visual context budget；当前工具结果经共享交付层进入同一轮 provider continuation，类型化图像原样进入多模态消息。Core 本身仍不知道 hidden attempt、preview、validation 或 KiCad 对象细节。

当前实现状态补充：共享 Core 只接受 provider 返回的结构化 tool call，不再把 assistant 普通文本中的 `call tool(...)` 或 `call:tool{...}` 解析成工具调用。Core 不针对任何具体工具做参数形状归一化；参数格式错误统一交给 `AI_TOOL_EXECUTOR` 的 schema validation 和工具 contract 返回 `invalid_arguments` / factual envelope。这样 Core 不承担 provider 兼容解析或单个工具的参数修正职责。

### 2.1.1 Provider Event And Timeline Contract

KiSurf 的 provider loop 和用户界面使用同一套有类型的事件语义，但 UI timeline 不是 provider message list 的直接转储。实现借鉴 Pi 的 message lifecycle：同一个 assistant turn 从 start 到 update 再到 end 始终更新同一个有稳定身份的记录，不能在 `ProviderResponse` 和 request finalization 时重复追加相同正文。

- provider stream 必须区分 reasoning delta 和 normal text delta；不能把所有流式文本都标成 thinking；
- reasoning、normal text 和 tool call 是同一 assistant turn 中按实际顺序出现的独立 content block；
- tool call start 创建一个 timeline item，tool call end 只更新该 item 的状态，不能再追加一份完整 tool result；
- model-facing tool result envelope 仍完整 append 到 message list，供下一轮 provider turn 使用；UI 默认只显示 tool name 和 running / success / failed 状态，不显示 arguments、JSON result、图片 Data URI 或其他大 payload；
- reasoning block 在生成期间展开，完成后默认折叠，用户可以显式展开或再次折叠；normal assistant text 始终作为普通输出展示；
- provider round 开始时可以建立临时等待状态，但回合结束后如果没有任何 reasoning 内容，不能留下空白 Thinking 条目；Thinking 标题不附加回合序号；
- assistant turn 可以只返回 reasoning + tool call 而没有 normal text；此时 UI 不得伪造 Agent 正文。只要 provider 返回 normal text，它就必须作为独立的 Agent item 展示，不能混入 Thinking；
- request finalization 只结束未完成 block、折叠 reasoning 并完成事务，不复制最后一个 provider response；
- Chat timeline 使用独立的 display state / reducer，不把折叠状态、临时 streaming 状态或 UI item id 写入 `AI_AGENT_MESSAGE_LIST`。

当前实现规范：AI tool surface 不做旧接口兼容。模型只按当前 registry projection / JSON schema 调用工具；当工具参数形态调整时，旧字段、旧快捷写法和 handler-local 参数归一化应直接删除，而不是继续保留兼容分支。统一 executor / handler 只负责按当前 schema 校验、绑定目标、执行工具，并把错误标准化成事实性的 `AI_TOOL_RESULT_ENVELOPE`。具体例子：`kisurf_query_items` 的当前规范只接受顶层 `filter` 对象；`type`、`net`、`layer`、`max_items`、`offset` 等过滤字段必须放在 `filter` 内，旧的顶层快捷字段返回 `malformed_arguments` / schema validation failure。

### 2.2 AI_AGENT_SESSION_RUNTIME

`AI_AGENT_SESSION_RUNTIME` 管会话和上下文，不让模型显式管理底层 session。

它负责：

- new chat / current chat；
- `AI_SESSION_ENTRY` 持久化；
- `AI_AGENT_MESSAGE_LIST` 维护；
- `AI_CONTEXT_TRANSFORM`；
- context budget；
- memory backend management for tool-accessible retrieval；
- execution / attempt lifecycle records；
- cancellation state；
- recovery metadata；
- observability。

Provider input 由 session runtime 在调用前投影出来：

```text
AI_PROVIDER_CONTEXT =
  systemPrompt
  + historySummary
  + transformed AI_AGENT_MESSAGE_LIST
  + AI_MODEL_TOOL_PROJECTION
  + responseFormat / toolChoice
```

board state、visual frame、activity timeline、DRC、selection、nets、layers、durable memory、local text memory 等不默认塞进 message list。它们通过工具按需获取，并以 tool result 的形式进入后续上下文。

Provider-neutral context contract：KiSurf 内部只维护一份 canonical `AI_PROVIDER_CONTEXT`。它由 `systemPrompt`、独立的 `historySummary`、typed `messages`、typed `tools`、`responseFormat` 和 `toolChoice` 组成。消息必须保留 `user`、`assistant`、`tool` 角色，以及 assistant tool calls、tool result、tool-call id 和类型化图像；不能先降格为 OpenAI `messages` JSON，也不能把历史 tool call / tool result 改写成普通 assistant 文本。`historySummary` 是上下文压缩后的历史字段，不混入当前用户消息。

Provider adapter contract：Agent Core、Session Runtime、Context Transform 和 Tool Registry 不知道 OpenAI、Anthropic 或 Gemini 的 wire format。Tool Registry 只输出 provider-neutral tool definition（name、description、parameter schema）。在网络边界，OpenAI-compatible adapter 才把 canonical context 映射为 Chat Completions 的 `messages`、`tools`、`tool_choice` 和 `response_format`；后续 Anthropic / Gemini adapter 分别映射为自己的 system/content/tool-use 结构。当前阶段只实现 OpenAI-compatible adapter，Anthropic-compatible Profile 可以保存和切换，但 runtime 明确返回未实现，不在 Core 中加入 provider 分支。

当前实现状态：Chat session runtime 维护当前会话 message list。每次工具交互追加一条 typed assistant tool-call message 和一条 typed tool-result message：调用参数只保存在 tool call，执行结果只保存在 tool result，二者都不计入模型输出 token 阈值。当前请求中的图像 tool result 作为 typed multimodal message 进入下一轮；旧 board image 不应被当作实时 workspace packet 自动注入，模型需要新画面时重新调用 `kisurf_get_board_view`。`AI_AGENT_PANEL_MODEL` 不再每轮从 runtime trace 额外注入 `chat.recent_tool_calls` block。

当前实现状态补充：Next Action 也复用 `AI_AGENT_SESSION_RUNTIME` 的 message-list 与 context-output-token 机制，但 session boundary 是短生命周期的语义 episode，而不是全局后台消息流。相同 conversation key 下的多个 semantic event 会把本轮 observation request、model-visible tool results、decision/review assistant result 依次追加为 role messages，下一事件从同一消息主干投影 prior messages；切换 Placement、Routing、structured-surface focus 或其他 conversation key 时创建新的空 episode，不带入上一工作状态的 raw working transcript。旧的固定 `next_action.recent_steps` 六步摘要块已删除。模型配置的 context length 同时注入 Chat 和 Next Action；获取不到时按 200K 处理，累计模型输出达到 80% 时才投影最近完整消息，并把被省略历史写入独立 `historySummary`。Chat session store 和 Next Action session store 已直接升级为 typed message schema，不保留旧持久化格式兼容分支。

工具返回值的交付与历史压缩是两件事。共享 Core 通过 `AiMaterializeToolResultForModel` 传递工具 JSON：小结果原样返回，超限结果尝试归档，模型收到有界预览；归档成功时可用 `kisurf_read_artifact` 继续读取，归档失败时报告失败，不承诺可读。该字节限制不是 token 预算；工具结果和类型化图像不计入历史压缩阈值。

当前实现状态补充：New Chat 已作为真实 session boundary 处理。`AI_AGENT_PANEL_MODEL::StartNewChat()` 不再只依赖 `dynamic_cast<AI_SESSION_TOOL_CALL_HANDLER*>` 猜测当前 handler 类型，而是支持由装配层注入 active tool session cancel hook。真实 panel 使用 marshalled handler 时，new chat 仍会取消底层 active execution session、清理 pending preview，并 expire active Next Action preview。

当前实现状态补充：durable memory 和 local text memory 不再由 Chat / Next Action provider request 自动检索成 `retrieved_memory` block。统一 registry 已加入只读 `kisurf_search_memory` 工具；Chat 和 Next Action 的模型工具投影都可以暴露该工具。模型需要历史事实、本地纯文本资料或 accepted memory 时主动调用该工具，工具结果作为标准 `AI_TOOL_RESULT_ENVELOPE` / tool result message 进入后续上下文。`LoadLocalTextResearchDirectory()` 只负责显式装载本地文本索引，不代表每轮 provider call 自动塞入 research folder 内容。

当前实现状态补充：结构化 board observation 也必须 bounded，而不是把匹配到的全部对象直接塞进 provider context。`kisurf_query_items` 的 current-board adapter 和 session/shadow query 已默认最多返回 200 个 item，支持模型通过 `filter.max_items` 显式收窄结果，硬上限为 1000；同时支持 `filter.offset` 做 0-based 分页式后续查询。结果保留 `total_count`、`returned_count`、`truncated`、`max_items`、`offset`，让模型知道是否需要继续翻页、缩小 filter 或改用更具体的 observation tool。`type` / `net` / `layer` / `max_items` / `offset` 等字段只存在于 `filter` contract 内；顶层快捷参数不是当前规范的一部分。

### 2.3 AI_TOOL_RUNTIME

`AI_TOOL_RUNTIME` 不是简单的“工具列表”。它是模型工具投影、统一执行入口和具体 C++ 工具实现之间的边界层。模型可见的工具颗粒度保持两类：atomic capability 和 wrapper capability。Chat live edit 直接调用 live-board 工具；Next Action hidden attempt、preview publish 和 accept replay 由 Next Action workflow 自己管理 speculative state。两者共享工具定义和执行入口，但不把两种状态机塞进 Agent Core。

工具执行必须贴合 KiCad 原生编辑器机制。`PCB_EDIT_FRAME::CanAcceptApiCommands()` 这类 busy-state gate 由具体 editor integration 在执行前检查。某个工具内部如果需要 `BOARD_COMMIT`、批量原子操作或回滚，它就在自己的 C++ 实现中使用；统一 Tool Executor 不在用户请求外层创建 transaction，也不为所有工具强制产生 Undo。

推荐结构是：

```text
Agent-facing tool projection
  -> execution runtime / policy plane
  -> atomic operation kernel
  -> native KiCad editor services
```

Agent-facing tool projection 只给模型必要信息。统一 executor 负责 lookup、schema validation、profile filtering、execution id、调用 `Execute()`、结果归一化和日志。具体工具负责 target binding、busy-state 检查及其自身所需的 KiCad 原生服务。Next Action workflow 另外负责 speculative context、preview lease、accept ownership、attempt id 和 hidden-attempt rollback。Atomic operation kernel 提供稳定 handle 上的 typed query / mutation / validation / rendering。Native KiCad editor services 包括 board/schematic model、TOOL_MANAGER、KIGFX view、DRC/ERC/connectivity 和 preview infrastructure。

因此，KiSurf 对模型仍然只暴露两类 capability：atomic capability 和 wrapper capability。模型只选择工具和解释 tool result；runtime 自动绑定 profile、记录 execution id / attempt id 并标准化失败语义。模型不管理 Next Action 的 hidden session、checkpoint、preview lease 或 accept ownership。Chat 不存在用户请求级编辑事务：每次 provider tool call 独立执行，具体工具是否自然产生 KiCad 原生 commit 只由该工具的实现路径决定，Agent Core 和统一 executor 都不强制创建、合并或回滚 Undo 记录。

最终 Tool 模块规范以 `019ec6bd-4abd-7f30-a8b6-926b7e3389c7` 线程末尾讨论为准：

- model-facing tool taxonomy 只有 atomic capability 和 wrapper capability；
- execution runtime / policy 是内部执行平面，不是第三个模型可见工具层；
- Chat Agent 和 Next Action Agent 共享 C++ tool base、registry、projection、executor、script backend、Python capability facade、atomic operation contract 和 result envelope；
- 两个 Agent 的差异来自 Agent Profile / workflow policy：Chat 绑定 live board 直接执行，Next Action 绑定 hidden attempt 并通过 preview / accept gate；
- 模型不负责 Next Action 的 hidden session、checkpoint、preview lease 或 accept ownership；这些都由 Next Action runtime 管理；
- 每次 provider tool call 只能通过 `AI_TOOL_EXECUTOR` 执行，新增工具不能修改 Agent Core，也不能恢复 handler chain / dispatcher fallback；
- `kisurf_run_script` 是脚本执行的 canonical wrapper tool；脚本内部可以 lower 多个 atomic operation，各 operation 通过自身 current-board native path 执行。脚本工具汇总已执行数量、失败位置、部分修改和最终板状态，但 Agent Core 不把整个脚本或整条用户消息强制包装为一个 Undo；
- 工具失败只返回事实性 envelope，不在 tool description 或 failure payload 写 retry、retryable、retry_hint、correction 或 fallback strategy；
- 不保留旧 schema / 旧工具名 / 旧参数快捷写法的兼容分支，schema 变更时按当前 registry projection 直接替换。

KiCad IPC / Python API 可以作为 schema 和 stable-id contract 的参考，但不是 KiSurf 的执行边界。KiSurf 不应把 raw `BOARD*`、`BOARD_ITEM*`、`pcbnew.GetBoard()` 或旧 Python action-plugin 式直接对象访问暴露给模型或脚本；这些路径会绕过 typed target binding、busy-state 检查和统一 result envelope。KiSurf 的优势是 in-process native integration，但 model-facing surface 必须仍然是 typed、stable-handle、versionable capability surface。

当前实现状态：PCB current-board 工具已经接入 native busy-state gate。`KISURF_AI_PCB_SESSION_APPLY_ADAPTER` 在真实 `PCB_EDIT_FRAME` 装配路径中通过 `PCB_EDIT_FRAME::CanAcceptApiCommands()` 判断当前编辑器是否能接受 AI/API command；具体 current-board atomic operation、脚本原子批次或 Next Action Accept replay 在开始自身编辑前都会经过 `canOpenLiveBoardTransaction()`。模型因此会得到事实性的 busy / unavailable 结果，而不是绕过 KiCad 当前工具、对话框或长任务状态直接写板。

代码上它包含：

- `AI_TOOL_BASE / AI_TOOL_DEFINITION`；
- `AI_TOOL_REGISTRY`；
- `AI_MODEL_TOOL_PROJECTION`；
- `AI_TOOL_EXECUTOR`；
- `AI_TOOL_RESULT_ENVELOPE`。

工具完整定义保留在 C++：

- name；
- description；
- parameter schema；
- effect class；
- capability flags；
- target requirements；
- policy requirements；
- `Execute`。

暴露给模型的只是 model projection：

- name；
- description；
- parameters/schema；
- 少量使用约束。

模型不看到 C++ handler、raw KiCad pointer、UI renderer、权限实现、undo/journal 细节或内部 target binding。

Tool 模块必须始终区分三种视图，不能混写：

1. **Runtime definition**：完整 C++ 工具定义，只存在于进程内 registry。它包含 handler、editor dependency、target binding、effect class、policy requirement、runtime-only metadata 和 `Execute` 实现。
2. **Model projection**：provider-visible 工具说明，只包含模型正确调用工具所需的信息。它可以说明工具能力、参数 schema、状态影响、必要约束和 result envelope 形状，但不能暴露 handler、raw pointer、undo/journal/publish/accept 内部机制，也不能写 retry / fallback 策略。
3. **Model-visible result**：每次调用后由 executor 统一生成的 `AI_TOOL_RESULT_ENVELOPE`。具体工具可以返回内部结构化 payload 或抛出 runtime error，但 provider 最终只能看到统一 envelope；执行成功、失败、blocked、partial、conflict、invalid argument、no change 等语义都在这里事实化。

这三个视图的边界是硬约束。新增工具时，先写 C++ runtime definition，再由 registry 投影出 model projection，最后只通过 executor 生成 result envelope；不能让某个 handler 自己拼一套 provider-facing tool schema，也不能让工具结果绕过 envelope 成为第二套模型协议。

当前实现状态补充：Chat provider-facing 主路径以 `AI_TOOL_REGISTRY::ProjectModelTools()` 为准。`AI_SESSION_TOOL_CALL_HANDLER::ToolCatalogJson()` 这类 handler-local catalog 只能作为内部能力定义来源，不能成为另一套模型协议。任何 direct-live model projection 都必须经过 chat-direct sanitization：去掉 `requires_journal`、`requires_exact_journal_replay`、`journal_policy`、`session_journal`、`attempt_session_journal`、accept/publish gate 和 shadow/session-only 字段，只保留当前板工具调用需要的能力、参数和有限使用约束。新增或修改工具时，应先更新 C++ tool registry projection；不能新增 handler-local model-facing 协议。OpenAI function catalog 只能由 OpenAI adapter 在网络边界从 typed tools 生成。

当前实现状态补充：Chat direct sanitization 必须是字段/契约感知的投影步骤，不能做无差别全局字符串替换。它可以隐藏 session 管理、journal、shadow、accept/publish gate 等内部字段，也可以把内部说明里的 session-only / journal 概念移除；但不能改写脚本 SDK 的代码标识符。Provider-facing schema 和失败返回里的 `$defs.python_sdk_contract.entry_object` 必须保持 `session`，示例也必须保持 `session.create_via(...)`、`session.query_items(...)` 等真实 Python facade 名称。否则模型会按不存在的对象名写脚本，工具失败语义也会误导模型。

`AI_TOOL_EXECUTOR` 是唯一执行入口，负责：

- tool lookup；
- argument validation；
- profile/policy check；
- target binding；
- live board / shadow board / panel surface binding；
- execution id / attempt id allocation or binding；
- 调用 C++ tool `Execute`；
- 捕获异常或 runtime error；
- result normalization；
- event logging；
- 生成 model-visible result envelope。

`AI_TOOL_EXECUTOR` 以一次 provider tool call 为执行和结果边界：每次调用独立生成 execution id、日志和事实性 result envelope。Chat profile 不绑定 request editing boundary，也不把同一条用户消息内的 mutation tool calls 收集为一个 KiCad commit。具体 mutation 工具可以使用 KiCad 自带的 `BOARD_COMMIT` 或其他原生编辑路径；没有自然 commit 的工具，框架不额外制造一个。`kisurf_undo` 是显式调用编辑器原生 Undo 的普通工具。Next Action profile 下，mutation tool 绑定 active hidden attempt / speculative context，只有 workflow gate 通过后才能 publish preview，只有 Accept 通过后才能 replay/promote 到 live board。

Executor 的 policy check 只能检查结构化事实，例如工具是否被当前 profile 投影、参数是否符合 schema、目标是否仍有效。编辑器 busy、目标存在性和写入条件可以由具体工具的 editor adapter 返回。Executor 不能扫描用户原句来判断删除是否合法，也不能扫描 assistant 正文来判断回答是否与工具结果矛盾。Chat 请求中的 `DeleteItems` 可以是重新布线、替换布局或其他复合任务的正常内部步骤。

脚本内的批量删除同样受原子操作契约约束。Chat 与 Next Action 在解析目标前校验同一份筛选条件；不能忽略未知字段、类型错误或空条件，扩大为整层或整板删除。读取结果的分页参数不是删除条件。失败返回具体参数错误，该次原子操作不改板；显式按类型、层或网络批量删除不需要额外确认。

删除目标遵循 KiCad 的所有权：删除封装也删除其焊盘；同时指定父子对象不能产生两次删除。单独删除焊盘只影响该焊盘。隐藏会话的查询、日志、检查点回退和原生重放必须保持这种关系，不能根据可编辑的 metadata 推断父子归属。

隐藏板对封装的相对平移或绝对定位，也必须同步改变所属焊盘的板坐标。模型下一次查询应看到与原生重放相同的位置；日志只记录模型指定的移动对象，不额外生成焊盘移动指令。

当前实现状态补充：executor 不只检查工具是否注册以及是否支持当前 profile，还会检查该工具是否实际出现在当前 profile 的 model projection 中。注册但未投影的 runtime helper 会返回事实性的 `tool_not_projected_for_profile` / `no_state_change`，不会进入工具实现；返回的 valid tool facts 也只列当前模型真正可调用的投影。Next Action 已直接删除 `placement_create_via`、`placement_move_items`、`placement_set_footprint_orientation`、`routing_create_segment`、`routing_create_polyline`、`surface_apply_patch` 六个重复 model-facing wrapper，也删除了单原子顶层入口；对应能力统一由 `kisurf_run_script` 调用 `session.*` SDK 方法，再 lowering 为 typed atomic operations。`routing_create_bus_segments` 因为封装了稳定的多 lane lowering 语义，继续作为克制保留的 reusable wrapper。候选事实只给出 `suggested_atomic_arguments`（SDK method + arguments），不能产生已经删除的顶层工具名。

当前实现状态：PCB live-board adapter 在每个具体编辑工具开始自身操作前检查 editor command-acceptance gate；PCB frame 路径默认绑定 `PCB_EDIT_FRAME::CanAcceptApiCommands()`，测试路径可注入 gate。gate 拒绝时工具返回结构化 blocked / no-state-change result，也不修改当前 board。Executor 只负责把该工具事实包装成统一 envelope。

### 2.3.1 In-Process Runtime Admission Checklist

`In-Process Tool Architecture for an AI-Native KiCad Editor.md` 的核心结论应转成工具准入清单，而不是继续停留在抽象层数争论上。后续任何进入 provider catalog 的工具，必须同时满足：

- **in-process execution**：真实执行在 KiCad 进程内，IPC / Python API 只作为 schema、stable-id、typed payload 的参考，不作为 KiSurf Agent 的主执行边界；
- **C++ registry projection**：完整 runtime definition 留在 C++ registry，provider 只拿最小 tool projection，不能看到 handler、permission implementation、raw pointer、undo/journal/publish/accept internals；
- **stable target**：对象定位必须通过 stable handle、明确 scope、typed filter 或 surface id，不能要求模型传 raw `BOARD*`、`BOARD_ITEM*`、`SCH_ITEM*` 或 unrestricted Python object；
- **runtime-owned execution context**：Chat live mutation、Next Action hidden mutation、script execution、candidate application、render、validation 都必须由 runtime 绑定 execution context，普通工具不能自行 open session、publish preview 或 accept replay；
- **per-tool native execution**：Chat 工具直接作用于 live board；具体工具在自身实现中按 KiCad 原生语义使用或不使用 `BOARD_COMMIT`，框架不为一条用户消息强制创建共享 transaction。Chat Agent 需要回撤时调用显式 `kisurf_undo`；Next Action mutation 则进入 hidden attempt journal；
- **busy-state arbitration**：是否能执行由具体工具的 editor integration 判断，尤其是 active tool、modal dialog、long-running operation、interactive routing / move / zone-fill 等状态；
- **factual result envelope**：成功、失败、blocked、partial、conflict、validation issue、clamp、no-change 都必须通过 `AI_TOOL_RESULT_ENVELOPE` 返回事实，不把 retry / correction / fallback 策略写进工具描述或工具失败结果；
- **on-demand observation**：board state、visual frame、DRC、activity、panel state、memory search 都是 scoped / bounded 工具结果，不是每轮 provider input 的默认大包。

这份清单是实现准入条件。一个封装即使很方便，如果不能通过这些条件，就只能作为内部 helper 或研究原型，不能成为 model-facing tool。

### 2.3.2 Execution Context Contract

每一次 provider tool call 都由 executor 创建轻量 execution context；该 context 只提供 request、profile、execution id 和 workflow binding，不代表全局 transaction。

Chat execution context：

- 默认绑定 live board；
- 成功 mutation 进入当前真实编辑器状态；
- 每次工具或脚本调用都有独立 execution id 和可审计 result envelope；
- 是否使用 `BOARD_COMMIT` 由具体工具实现决定，executor 不感知也不合并；
- `kisurf_run_script` 在工具内部用一个原子操作批次保证部分失败不会留下与返回语义不一致的 staged edit；
- 失败、blocked、invalid argument 必须返回 no-state-change 或 partial facts，不能伪装成功。

Next Action execution context：

- 默认绑定 speculative / hidden target；
- hidden attempt 中可以多轮调用工具、render、validate、rollback；
- render 只产生 internal attempt artifact；
- publish 是 runtime promotion，不是普通工具副作用；
- Accept 只能由 runtime gate 校验 lease、token、base fingerprint、context version、validation facts 后 replay/promote 到 live board；
- Accept 通过 editor adapter 应用到 live board；是否产生原生 Undo 由该 adapter 的 KiCad 实现自然决定。

模型可见的显式 execution 控制应保持很少：正常工具调用是 fire-and-report；需要时只提供 `inspect_execution(execution_id)` 查询历史事实。Next Action preview 的 accept / dismiss 默认是用户 UI/runtime action，不是模型普通工具；execution id、state fingerprint、hidden attempt serialization、preview promotion、accept ownership 和 bulky output trimming 都由 runtime 拥有。

当前实现状态：Chat tool registry 提供 `kisurf_inspect_execution`。它是只读 `AI_TOOL_BASE` 工具，通过共享 `AI_ACTIVITY_LOG` 查询此前 tool result envelope 中的 `execution_id`，返回 tool name、request id、tool call id、参数、执行结果、error/status/message 等事实。未知 execution id 返回统一 `execution_not_found` / no-state-change envelope。框架不提供 `kisurf_revert_execution`，也不维护 execution id 到 KiCad Undo 的映射。

Chat tool registry 另提供显式 `kisurf_undo`。它不接受 execution id，不建立 transaction，只调用当前 PCB 编辑器已有 Undo 栈的顶部动作，并返回 `undone`、`undo_stack_empty`、`undo_blocked` 或 `undo_unavailable` 等事实。Next Action 不暴露该 live-board 工具，hidden attempt 的修正继续使用 checkpoint/rollback。

当前实现状态补充：`AI_TOOL_EXECUTOR` 的 execution id 分配会从共享 `AI_ACTIVITY_LOG` 中已有 tool result envelope 恢复最大 `execution_id + 1`。因此即使 panel 重新配置工具 registry / executor，新的 executor 也不会在同一个 activity log 中重复使用旧 execution id，`kisurf_inspect_execution` 的引用语义保持单调且可审计。

Next Action runtime 同样必须在整个 runtime 生命周期内持有一份共享 tool activity log。decision turn、hidden-attempt mutation、render / validation 和 review turn 创建的临时 executor 都写入这份 log，不能为每个阶段创建从 `execution_id=1` 开始的局部 log。这样一次语义 episode 内的 observation、attempt 和 review 结果具有严格递增且唯一的 execution id，attempt provenance 才能可靠引用具体执行。

### 2.3.3 Final Tool Module Contract

2026-06 thread `019ec6bd-4abd-7f30-a8b6-926b7e3389c7` 的最终结论应作为 Tool 模块规范，而不是只作为历史讨论记录。

模型可见的工具 surface 只有两类；不要把 execution runtime / policy plane 误读为第三类可调用工具：

- **Atomic capability**：稳定、typed、可观察的 editor capability。它不是字段级 setter，也不是 raw KiCad action 字符串，而是能在 stable handle / 明确 scope 上工作并返回固定 result envelope 的中等粒度能力。Next Action profile 的 mutation 还必须能写入 hidden journal。
- **Wrapper capability**：在 atomic capability 之上提供控制流或稳定复用能力的工具。脚本执行是最重要的 wrapper；少数确有产品语义的能力包装可以存在。普通几步组合不应继续增加一次性 model-facing 工具，应通过脚本或 recipe 组合 atomic capability。

Execution runtime / policy plane 是系统内部平面，不是第三类 model-facing 工具。共享 executor 负责 execution context、profile binding、execution id、failure normalization 和 observability；具体工具负责自己的 editor target 与 busy-state 检查；Next Action runtime 负责 attempt id、checkpoint / rollback、preview publish 和 accept replay。模型只调用工具并读取事实性 tool result。

Wrapper capability 的准入要比 atomic capability 更克制。线程末尾确认的判断是：wrapper 只保留三类长期稳定入口：

- **control-flow wrapper**：例如 `kisurf_run_script`，让模型用 Python 变量、循环、分支和批量逻辑组合 atomic capability；
- **runtime workflow wrapper**：例如只读的 inspect execution 这类引用型事实查询。Next Action 的 preview publish / accept / dismiss 属于 UI/runtime command 和 gate，不作为普通 provider-facing 工具暴露；
- **stable reusable capability wrapper**：确实高频、跨任务复用、能显著降低模型负担、且内部仍完整 lower 到 atomic operation / runtime envelope 的能力。

不属于这三类的组合动作，即使当前看起来方便，也不能继续增加成 model-facing tool。它应作为脚本示例、recipe、internal helper 或候选生成算法存在，由模型通过 atomic capability / script wrapper 组合调用。

脚本执行必须统一。目标架构中，Chat Agent 和 Next Action Agent 使用同一个 `AI_SCRIPT_EXECUTION_SERVICE`、同一套 Python SDK / capability facade、同一套 operation lowering、同一套 atomic operation registry 和同一套 result envelope。模型侧 canonical wrapper tool 应收敛为 `kisurf_run_script`：

```json
{
  "script": "...",
  "language": "python",
  "max_operation_count": 200,
  "metadata": {}
}
```

返回结果必须至少包含事实性执行信息：

```json
{
  "ok": true,
  "status": "success",
  "execution_id": "exec_...",
  "target": "live_board | hidden_attempt",
  "operation_count": 12,
  "applied_operation_count": 12,
  "version_id_before": "v_...",
  "version_id_after": "v_...",
  "created_handles": [],
  "changed_handles": [],
  "validation": {},
  "diagnostics": []
}
```

Chat 与 Next Action 的差异来自 `AI_EXECUTION_PROFILE`，不是来自两套脚本工具：

- Chat profile：`kisurf_run_script` 绑定 live board；脚本产生的 atomic operation 逐个执行。遇错停止，报告此前实际生效的修改；不添加脚本级事务，不替 KiCad 创建或回滚 Undo。
- Next Action profile：同一个 `kisurf_run_script` 绑定 hidden / speculative attempt；脚本降低出的 operation 进入 hidden journal；runtime 强制 render / validate / review；只有 runtime gate 通过后才能 publish preview，Accept 后再 replay/promote 到 live board。

当前 Chat 与 Next Action 的 model-facing script wrapper 名称都收敛到 canonical `kisurf_run_script`。`AI_SCRIPT_EXECUTION_SERVICE` 已落地为共享脚本执行服务边界：它集中管理 `kisurf_run_script` 的基础参数 contract，包括 `script`、`language=python`、`metadata` / `script_id`、`max_operation_count` 和 profile-specific `queries[]` prefetch policy；Chat 与 Next Action 的基础参数失败语义不再各自复制。它还集中负责 Python script request binding、Python worker invocation、worker result target validation、operation budget enforcement 和 run-script result payload assembly。Chat profile 绑定 current-board Python execution path；Next Action profile 接入同一个 `AI_PYTHON_WORKER` script execution path，并把 Python SDK 产生的 typed operations lowering 到 hidden-attempt journal。Next Action 内部仍复用 `AI_SCRIPT_OPERATION_RUNTIME` 完成 checkpoint-first hidden-attempt application、rollback-on-failure、journal merge 和 provenance 记录；旧工具名、旧参数或旧 operation-bundle 分支直接删除，不设置兼容入口。

Atomic operation 只定义一份。不同 Agent 看到的是同一份 registry 的不同 policy projection：

- Chat projection：live-safe query、observation、validation、唯一通用 mutation wrapper `kisurf_run_script` 和 execution inspect。Mutation atomic capability 通过脚本 SDK contract 暴露，不再各自成为顶层模型工具。
- Next Action projection：hidden-attempt query/observation、同一个 `kisurf_run_script`、必要的 candidate/validation/rollback wrapper，以及 runtime 允许的 preview publication preparation。用户可见 accept / dismiss 默认由编辑器 UI 或快捷键触发，runtime 负责 gate 和 replay / invalidate；它不是模型用来完成 hidden attempt 的普通工具。

工具返回语义必须事实化：`success`、`no_change`、`partial`、`blocked`、`invalid`、`conflict`、`failed`、affected handles、operation count、validation facts、diagnostics、execution id / attempt id。工具描述和失败结果不写 retry / retryable / retry_hint / fallback strategy；是否重试、如何调整参数、是否改用其他工具，是 Agent prompt / policy / model 的职责，不是工具 contract 的职责。

Observation 必须按需调用。Board state、visual frame、activity timeline、DRC、panel state、memory search 都是 scoped tool result，不是每轮 provider input 的默认大包。板上图像能力只保留一个纯观察工具 `kisurf_get_board_view({})`：它原样捕获当前可见 canvas，不改变 scope、center、zoom、layers、item filters 或 overlays，也不为 Chat、Next Action、live board、hidden attempt 增加平行图像工具。

视图控制按单一职责拆成 `kisurf_set_board_layer_visibility` 与 `kisurf_navigate_board_view`。前者只对 named board layers 执行 show / hide / only，后者只执行 zoom、fit、center 等 viewport navigation；两者直接更新用户当前正在看的共享 KIGFX view，并且工具完成后不自动恢复。模型要观察变化后的结果，必须再调用 `kisurf_get_board_view`。Next Action 可以维护 hidden board mutation state，但不能维护一套独立 viewport / layer truth。

### 2.3.4 Native Editor Evidence Normalized Into Rules

`In-Process Tool Architecture for an AI-Native KiCad Editor.md` 的核心价值不是给 KiSurf 增加另一套抽象名词，而是把 KiCad / CAD editor 已经存在的机制转成硬性实现规则：

- KiCad 的 `TOOL_ACTION` / `TOOL_MANAGER` 说明 editor capability 可以被命名、调度和绑定到当前编辑状态；但这些 action 不是直接给模型调用的 tool catalog。模型 catalog 必须来自 `AI_TOOL_REGISTRY` 的投影。
- KiCad 的 `COMMIT` / `BOARD_COMMIT` 是具体编辑工具可复用的原生机制，但不是 Agent Core contract。工具自然经过该机制时 KiCad 会产生对应 Undo；没有经过时，框架不额外补造 commit。脚本降低后的每个 operation 只走它自己的原生编辑路径，脚本工具不为了 Undo 人为增加 batch。
- `PCB_EDIT_FRAME::CanAcceptApiCommands()` 这类 command-acceptance gate 说明 busy/modal/blocked editor state 是 runtime policy，不是某个工具临时判断。工具执行入口必须先过 editor integration gate。
- KiCad IPC / Python API 的 stable-id、typed payload、query/update/delete schema 可以作为模型工具 schema 的参考；但 IPC transport、raw SWIG Python binding、`pcbnew.GetBoard()` 和旧 action-plugin 直接对象访问不能成为 KiSurf Agent 的主执行面。
- CAD 类 preview/transaction 经验统一指向同一个结论：Next Action 的 hidden attempt 必须先在 speculative state 中尝试、观察和验证；用户 Accept 时由 runtime 选择 promote、replay+revalidate 或 invalidate，模型不能把 preview publish / accept 当成普通 mutation side effect。

因此，后续实现评审时，不能只问“这个工具模型会不会用”。必须先问：它是否保留 KiCad 原生 undo 语义，是否经过 command-acceptance gate，是否使用 stable handle / typed scope，是否可被 execution id 追踪，是否能在 Chat live target 和 Next Action hidden target 下用同一 capability contract 表达。

### 2.4 Profile / Workflow Runtime

Chat Agent 和 Next Action Agent 共用 Core、Session Runtime 和 Tool Runtime，但使用不同 profile。

Chat profile：

- user-driven；
- 默认 live board target；
- 工具直接作用于真实 board；
- 每个 tool call 独立执行并返回 execution id；具体工具自然经过 KiCad commit 时产生对应 Undo，框架不按 Chat 用户消息额外合并或补造 transaction；
- 工具和脚本仍分别返回 execution id，但 execution id 不是 Undo grouping key；
- 不需要 Show / Accept / Reject；
- 用户回退使用 KiCad Undo 或显式 rollback/undo 工具。
- Chat 模型应根据工具返回的实际修改结果向用户报告完成情况；只查询过板子就不能声称已完成修改。这是系统提示词对模型的要求，不是根据自然语言强制调用工具、拦截或改写回答的程序规则。
- Provider 明确返回完成、失败或取消状态。运行时错误在时间线中标为 System，不作为 assistant 消息回送模型，也不把错误文本计为模型输出。若失败发生在已生效的编辑之后，保留工具执行事实和上游错误原因；不会因为回复中出现“HTTP 502”等字样而改写正常回答。

Next Action profile：

- event-driven；
- 默认 hidden attempt / shadow target；
- 工具可以多轮尝试、观察、验证、回滚；
- raw editor event 热路径只记录轻量语义事件并重启调度，不构建完整 board index、视觉帧或 observation packet；
- debounce 到期且上下文仍稳定时才在主线程采样一次 editor snapshot，再把 immutable snapshot 交给后台 runtime；
- 新的用户语义事件必须使正在运行的 episode generation 失效；后台 loop 在 provider turn、tool call、hidden attempt、render、validate 和 publish gate 之间检查 cancellation，过期 episode 不能继续占用主线程 editor service 或发布 preview；
- hidden reasoning / attempt 不持有 live document write ownership，只有最终 Accept replay 才申请 live write ownership；
- worker 线程不能直接读取 wxWindow、BOARD 或 KIGFX 对象；所有 native editor sampler / render / validation 调用必须经过明确的主线程 bridge，并保持短时、可取消、按需；
- 后台工作永远让位于用户输入、当前交互工具和 Chat 请求，不能因为 Next Action 开启而降低正常编辑可用性；
- 只有 review/gate 通过后才 publish preview；
- preview 在编辑器画布或原生工作界面上显示；
- Accept 校验 lease/token/base hash/context version/validation state；
- Accept 后通过 editor adapter replay/promote journal 到 live board。

### 2.5 Agent Core 不拥有的职责

后续实现时，以下内容不能放进 `AI_AGENT_CORE`：

- 具体工具名称的 if/else；
- PCB item CRUD 的业务逻辑；
- Python script 的执行细节；
- live board 与 shadow board 的 mutation 细节；
- preview lease / accept token / base hash gate；
- DRC、间距、连通性等验证实现；
- wxWidgets UI 状态；
- Next Action scheduler；
- Chat panel 的按钮或展示逻辑；
- routing / placement / autofill 的候选生成算法。

如果某个变化需要知道 KiCad 对象、board mutation、validation、preview 或 workflow policy，它就属于 Tool Runtime、Editor Integration 或 Profile/Workflow Runtime，不属于 Core。

## 3. Shared Agent Core

`Shared Agent Core` 是一个通用执行流，不依赖具体工具类，也不直接知道 Chat/Next Action 的业务流程。

Core 的职责：

- 根据当前 profile 组装 provider request；
- 调 provider；
- 解析 assistant text 和 tool calls；
- 把 tool call 交给统一 executor；
- 把 tool result append 到 message list；
- 根据 provider stop condition、cancellation、terminal failure、重复调用保护和 provider error 决定继续或结束；
- 产生 typed runtime events 和 prompt trace。

每轮 provider call 的输入形态是：

```text
AI_PROVIDER_CONTEXT {
  systemPrompt,
  historySummary,
  messages,
  tools,
  responseFormat,
  toolChoice
}
```

这里的字段都是 KiSurf canonical types，不是任一厂商的请求 JSON。`messages` 中的文字、tool call、tool result 和图像保持类型；`tools` 只包含模型执行调用所需的 name、description 和 parameter schema。Provider adapter 负责最后一跳 wire serialization，Core 不解析或拼装厂商 JSON。

Core 不直接调用 `CreateVia`、`MoveFootprint`、`RenderPreview`、`RunScript` 等具体工具实现。所有工具调用都走 `AI_TOOL_EXECUTOR`。

## 4. Agent Session Runtime

Session Runtime 管理运行生命周期，模型不显式管理 session。

职责：

- new chat / current chat；
- transcript persistence；
- `AI_SESSION_ENTRY` 持久化；
- `AI_AGENT_MESSAGE_LIST` 维护；
- context budget；
- memory backend management and search-tool access；
- execution / attempt lifecycle records；
- cancellation；
- rollback metadata；
- recovery / observability。

模型只负责调用工具和解释结果。是否创建会话、绑定哪个 board、如何记录执行、如何生成 execution id、如何持久化 transcript，都由 runtime 自动处理。

## 5. C++ Tool Base-Class Model

工具系统使用一份 C++ 定义。Chat 和 Next Action 不各自维护工具协议。

### Final Tool Module Decision

线程 `019ec6bd-4abd-7f30-a8b6-926b7e3389c7` 末尾确认的 Tool 模块规范如下，后续实现和评审以这一组规则为准：

- Model-facing tool surface 只有两类：atomic capability 和 wrapper capability。Execution runtime / policy plane 是内部运行平面，负责 live/speculative target、undo、rollback、preview、accept、execution id、attempt id 和 profile filtering；它不是第三类模型可见工具。
- 所有工具都是 C++ runtime module。完整定义只注册到 `AI_TOOL_REGISTRY`；模型只接收 profile 过滤后的 provider projection，包括 name、description、parameter schema、必要 effect / result 语义和少量调用约束。`capability flags`、target / policy requirements、observability metadata 等 runtime metadata 默认留在 C++ registry / internal projection，不直接进入 provider function catalog。
- Agent Core 与具体工具实现无关。Core 只维护 system prompt、message list、provider turn、tool-call loop、tool result append、cancel/stop condition；解析到 tool call 后只调用 `AI_TOOL_EXECUTOR`。
- `AI_TOOL_EXECUTOR` 是唯一执行入口。一次 provider tool call 固定经过 lookup、schema validation、profile/policy check、target binding、execution context binding、C++ `Execute()`、result normalization 和 logging。
- 脚本执行是 wrapper tool，canonical model-facing name 是 `kisurf_run_script`。Chat Agent 和 Next Action Agent 必须共享同一个 script backend、Python capability facade、atomic operation registry 和 result envelope；差异只来自 profile policy。
- Chat profile 下，mutation-capable tool execution 直接作用于 live board；Agent Core 不感知 Undo，也不按用户消息组织 commit。脚本依次执行 lowered operations；若后续 operation 失败，tool result 必须如实报告此前已经发生的修改，而不是声称单个工具已自动回滚整条消息。
- Next Action profile 下，同一个脚本和 atomic capability 绑定 hidden/speculative attempt；修改先进入 attempt journal，经 render / validate / review / preview gate 后才可能发布 preview，Accept 后再 replay/promote 到 live board。
- 模型不管理 Next Action hidden session、checkpoint 或 accept ownership。Runtime 自动创建 execution context、绑定 board/editor/surface、分配 `execution_id` / `attempt_id`、记录版本指纹和 execution record；模型通过 inspect / observation 等工具引用这些事实。
- 工具成功或失败只返回事实。Result envelope 说明 status、error code、invalid field、blocked reason、changed state、handles、validation facts、diagnostics、execution id / attempt id；不写 retry、fallback 或“应该改用某工具”的策略。
- 不保留旧 tool contract 兼容。旧工具名、旧参数形状、handler-side fallback 和隐式归一化在替换时直接删除；模型只按当前 registry projection 和 schema 调用工具。
- Wrapper tool 准入必须克制：脚本执行、引用型 runtime workflow、稳定高频可复用 capability 可以作为 wrapper；一次性组合动作、特定布局/布线习惯、临时算法结果不能直接变成 provider-facing tool，应沉到 script / recipe / internal helper / candidate generator。

### 5.1 AI_TOOL_BASE / AI_TOOL_DEFINITION

概念上的 `AI_TOOL_BASE` 或 `AI_TOOL_DEFINITION` 是所有工具的统一 C++ 基类，提供：

- name；
- description；
- parameter schema；
- result schema 或 result kind；
- effect class，例如 read-only、live mutation、hidden mutation、runtime-only promotion；
- capability flags；
- target requirements；
- policy requirements；
- `Execute`。

具体工具可以是查询、原子修改、脚本执行、候选生成、验证、渲染、rollback 等能力，但都通过同一个基类注册和执行。Next Action 的 published preview 只能由 runtime gate / promotion path 产生，不能由普通 model-facing 工具直接 publish。

当前实现状态：`AI_TOOL_BASE` 已提供 `ResultSchemaJson()`、`UseConstraints()`、`CapabilityFlagsJson()`、`TargetRequirementsJson()`、`PolicyRequirementsJson()` 和 `ObservabilityMetadataJson()` 这类 projection hooks。默认实现为空，具体工具可以只暴露模型需要的 capability、target、policy 和 observability 事实，不需要暴露 C++ handler、UI 或权限实现。

### 5.2 AI_TOOL_REGISTRY

`AI_TOOL_REGISTRY` 保存完整 runtime definition：

- 工具 C++ 实例；
- 参数校验；
- effect class；
- profile allow/deny metadata；
- target binding requirement；
- editor integration dependency；
- internal error handling；
- observability metadata。

Registry 支持按 `Agent Profile` 过滤。例如 Chat profile 可拿到 live-board mutation 工具，Next Action profile 默认拿到 hidden-attempt mutation、render、validation 和 observation 工具；published preview promotion 只走 runtime gate。

### 5.3 AI_MODEL_TOOL_PROJECTION

`AI_MODEL_TOOL_PROJECTION` 是从 registry 投影给模型的最小信息：

- name；
- description；
- parameters/schema；
- 必要的 effect / result 语义；
- result schema；
- 少量使用约束。

它不暴露：

- C++ handler；
- UI renderer；
- permission implementation；
- raw KiCad pointer；
- internal target binding；
- undo/journal 细节；
- retry 策略。

模型只需要知道“这个工具叫什么、能做什么、参数怎么填、结果大概是什么语义”。完整 runtime metadata 可以存在于 internal projection 中供 executor、测试、审计和 profile filtering 使用；provider function catalog 不应直接暴露 `capability_flags`、`target_requirements`、`policy_requirements`、`observability_metadata`、handler、journal、publish / accept gate 或 target binding 细节。

当前实现状态：`AI_TOOL_REGISTRY::ProjectTools()` 会从 C++ tool instance 投影 effect class、result schema、use constraints、capability flags、target requirements、policy requirements 和 observability metadata，供 runtime、profile、测试和审计使用；`ProjectModelTools()` 再生成 provider-neutral 的 name、description 和 parameter schema。provider adapter 只把这份 typed projection 转成对应厂商的 wire tool catalog，不会暴露 runtime handler、permission implementation、raw KiCad pointer、journal / accept / publish gate 或 target binding 细节。

### 5.4 AI_TOOL_EXECUTOR

`AI_TOOL_EXECUTOR` 是唯一执行入口，类似 `ToolExecute`。

Agent Core 解析到 provider tool call 后，只调用 executor。Executor 负责：

- tool lookup；
- argument validation；
- profile/policy check；
- target binding；
- document/session binding；
- execution id 或 attempt id allocation / binding；
- 调用 C++ tool `Execute`；
- 捕获异常或 runtime error；
- 结果标准化；
- event logging；
- append-ready result envelope 生成。

Core 不写工具 if/else。新增工具只注册到 registry。

### 5.5 AI_TOOL_RESULT_ENVELOPE

`AI_TOOL_RESULT_ENVELOPE` 是模型可见结果格式，由 executor 统一生成。它支持：

- success；
- failure；
- no_change；
- partial；
- blocked；
- invalid；
- conflict；
- artifact；
- handles；
- execution id；
- attempt id；
- changed objects；
- warnings；
- validation facts；
- no-state-change facts。

Model-facing status vocabulary 应保持小而稳定：`success` 表示目标动作完成并返回事实；`no_change` 表示调用有效但没有改变状态；`partial` 表示只有一部分目标完成且必须列出已变更和未变更对象；`blocked` 表示 editor/runtime 状态阻止执行，例如 busy gate、lease、policy 或 accept gate；`invalid` 表示参数或 schema 不合法；`conflict` 表示目标状态、base fingerprint、handle generation 或 ownership 与调用假设冲突；`failed` 表示运行时错误或工具内部能力失败。clamp、normalization、skipped target、validation issue 这类信息进入 `diagnostics`，例如 `VALUE_CLAMPED`，不能只写在自然语言 message 里。

具体工具内部可以返回结构化结果，也可以抛出 runtime error；但 provider 看到的 tool result 必须经过 executor 统一包装。

当前实现状态：`AI_TOOL_RESULT_ENVELOPE` 已作为公开 C++ 类型落地，包含 tool、ok/status、effect、execution id、attempt id、blocking state、error code/message、diagnostics、state/board changed 和 payload。`AI_TOOL_EXECUTOR` 的 model-visible JSON 结果通过该类型生成，避免每个工具自行拼装失败/成功语义。普通 provider-facing 工具的参数会在 executor 入口按 tool parameter schema 校验；缺必填字段、类型不匹配等错误在下发到具体工具实现之前返回统一 `invalid_arguments` 失败 envelope。Registry executor 在一次 tool call 入口分配 execution id；即使失败发生在 unknown tool、profile denied、invalid JSON 或 schema validation 阶段，返回给模型的 no-state-change envelope 也带可引用的 execution id。Chat registry 只注册只读的 `kisurf_inspect_execution` 来查询结构化历史事实，不提供框架级 execution revert。

当前实现状态补充：`AI_TOOL_RESULT_ENVELOPE::ToJson()` 会在唯一 model-visible 出口归一化顶层 `status`，provider 看到的 status 必须落在 `success`、`no_change`、`partial`、`blocked`、`invalid`、`conflict`、`failed`。`invalid_arguments`、`tool_schema_invalid`、`invalid_json`、`unknown_tool` 会投影为 `invalid`；busy / denied / disabled / unavailable / blocked 类错误会投影为 `blocked`；stale / mismatch / not_found 类错误会投影为 `conflict`。原始细节仍保留在 `error_code`、`message`、`blocking_state`、`diagnostics` 和 payload 内。Chat session tools、semantic workspace / UI tools、Next Action runtime tools、`kisurf_inspect_execution` 和 `kisurf_search_memory` 的 provider-visible `Result schema` 声明同一 envelope 字段、稳定 status enum 和 effect enum。共享 schema 由 `AiToolResultEnvelopeSchemaJson(...)` 生成；各工具只补充自己的 payload schema。

当前实现状态补充：`AI_AGENT_CORE` 在极端 fallback 场景下如果没有配置 `AI_TOOL_EXECUTOR`，也会把 `no_tool_handler` 写成同一 `AI_TOOL_RESULT_ENVELOPE`，顶层 status 为 `blocked`、effect 为 `no_state_change`。这条路径不再返回 legacy `{action, allowed, executed, status:"denied"}` 结构，避免 provider-facing tool result 在 executor 缺失时分裂成第二套 schema。

当前实现状态补充：Next Action provider-callable runtime tools 已通过 `AI_NEXT_ACTION_RUNTIME_TOOL` 注册为 `AI_TOOL_BASE` 并由 `AI_TOOL_EXECUTOR` 调用。由于 Next Action 内部 validator 仍需要保留细粒度 runtime failure，例如 malformed JSON、forbidden capability、bounded script rollback、surface/placement edit partial failure，wrapper 仍允许 raw-payload 委托。但稳定 required 参数会在 context binding 前先做统一 precheck：例如 `kisurf_run_script` 缺少 `script`、`rollback_attempt` 缺少 `checkpoint_id` 时，会直接返回 `invalid_arguments` / no-state-change envelope，而不是退化成 `missing_next_action_context` 或更晚的内部 runtime failure。

当前实现状态补充：Next Action internal tool catalog 已从旧的 `layer=integrated/script` 语义收敛到 `capability_kind=atomic|wrapper`。脚本、edit、candidate 这类差异通过 `wrapper_subtype` / namespace / role 表达，不再作为第三个并列工具层暴露；publication policy 仍然是 runtime gate 记录，不带普通工具 metadata。

当前实现状态补充：Chat runtime tools 已通过 `AI_SESSION_RUNTIME_TOOL` 作为 C++ `AI_TOOL_BASE` 注册到 `AI_TOOL_REGISTRY`，包括唯一的通用 mutation 工具 `kisurf_run_script`，以及 current-board query / validation tools。`session.create_via`、`session.move_items` 等原子能力只属于 Python SDK 和 C++ typed-operation 内核，不再各自投影为顶层模型工具。registry projection 保留统一 result envelope schema、capability flags、target requirements、policy requirements 和 observability metadata：`kisurf_run_script` 被标注为 script wrapper，query tools 被标注为 observation/read-only；mutation tool 的 runtime metadata 只声明 `single_tool_call` execution scope，不承诺请求级或脚本级 Undo 分组。模型不管理 commit，只能在需要回撤当前编辑器状态时显式调用 `kisurf_undo`。

### 5.6 Tool Contract Implementation Checklist

本节是 2.3.3 最终 Tool 模块规范的实现检查清单。若本节与 2.3.3 冲突，以 2.3.3 为准；本节只把规范落到 registry、projection、executor 和 result envelope 的工程检查项上。

1. 所有工具都是 C++ runtime module
   - 每个工具继承统一 C++ tool base class 或等价 definition type。
   - 工具完整定义只存在一份，注册到 `AI_TOOL_REGISTRY`。
   - Chat Agent 和 Next Action Agent 不维护两套工具协议，也不复制两套脚本执行框架。

2. Registry 保存完整定义，模型只看到 projection
   - Registry 保存 C++ instance、schema、effect class、capability flags、policy metadata、target requirements、observability metadata。
   - `AI_MODEL_TOOL_PROJECTION` 只暴露 name、description、parameters/schema、effect class、少量使用约束和结果语义。
   - 不能把 C++ handler、UI renderer、permission implementation、raw pointer、undo/journal 实现、runtime target binding 暴露给模型。
   - “定义了工具”不等于“暴露给模型”。具体暴露集合由 Agent Profile / mode / editor state 过滤。

3. Agent Core 不知道具体工具
   - Agent Core 只维护 system prompt、message list、provider call、tool-call loop、tool result append、cancel/stop condition。
   - Core 解析到 provider tool call 后，只调用 `AI_TOOL_EXECUTOR`。
   - 新增工具不修改 Agent Core，不在 Core 里增加工具 if/else。

4. `AI_TOOL_EXECUTOR` 是唯一执行入口
   - Provider tool call 进入 executor 后，固定走 lookup、schema validation、profile/policy check、target binding、execution context binding、`Execute()`、result normalization、logging。
   - Chat profile 的 executor 逐个执行和记录 tool call，不为同一用户消息创建共享 editor transaction。具体工具是否使用 KiCad 原生 commit 由工具实现决定；显式回撤通过 `kisurf_undo`。
   - Next Action profile 的 mutation 由 executor 绑定到 hidden attempt / speculative context，进入 journal/checkpoint/validation/render/review 流程。
   - Script execution 本身也是一次 tool execution；Chat 中 lowered operations 各自走原生编辑路径，Next Action 中它们进入 hidden attempt journal。

5. Runtime 管 execution，Next Action runtime 管 speculative lifecycle
   - 模型不显式管理 Next Action hidden session、checkpoint、preview lease 或 accept ownership。
   - Runtime 自动创建 execution context、绑定当前 board/editor/panel/scope、生成 execution id / attempt id。
   - 工具结果返回 execution id / attempt id，模型可以通过只读 inspect 工具引用历史执行。

6. 工具失败语义只返回事实
   - 工具描述和失败结果不写 retry、correction、fallback 策略。
   - 失败结果必须说明 status、error_code、message、effect、invalid field、blocking state、whether board changed、execution id / attempt id、diagnostics。
   - 模型是否重试、换工具、调整参数，由系统提示词、profile policy 和模型自身推理决定。

## 6. Tool Categories

工具能力可以分层，但定义机制只有一套。这里的“层”不是代码分叉，也不是 Chat/Next Action 各自一套，而是同一 registry/executor 下的能力颗粒度划分。

更准确的运行结构是：

```text
Model-facing tool taxonomy
  - Atomic capabilities
    - observation/query
    - edit/apply
    - validation/render
  - Wrapper capabilities
    - script
    - stable reusable workflow helpers

Execution runtime / policy
  - live vs speculative context
  - busy-state arbitration
  - preview publication / acceptance
  - execution ids / state fingerprints
  - capability filtering by agent profile

Atomic operation kernel
  - stable-handle typed queries
  - stable-handle typed mutations
  - targeted validation
  - targeted rendering / diff extraction
```

Execution runtime / policy 不是 model-facing tool category，也不是 wrapper tool。它是工具执行的状态边界。Wrapper tools 只能调用它，不能绕过它。

因此，后续评审工具设计时不能只问“这是 atomic 还是 wrapper”。更关键的问题是：这次调用是否有明确 execution context、是否经过工具自己的 busy-state gate、是否能返回稳定 result envelope、是否能在 Chat live target 和 Next Action speculative target 下由同一 capability facade 表达。Next Action mutation 还必须能进入 hidden journal。

这也是判断一个工具是否能进入 provider catalog 的硬门槛：

- 它必须通过 stable handle 或明确 scope 定位对象，不能要求模型传 raw pointer 或内部 C++ 对象；
- 它必须声明 effect class，并能被 profile policy 映射到 live target 或 speculative target；
- Chat mutation 必须通过受控 editor adapter 执行；Next Action mutation 必须能进入 attempt journal / rollback boundary；
- 它的失败必须能被 executor 标准化为 factual `AI_TOOL_RESULT_ENVELOPE`；
- 它不能直接拥有 Next Action publish / accept 权限，除非它是 runtime-only gate path，而不是 provider-callable tool。

### 6.1 Atomic Capabilities

Atomic capabilities 不是“最小 setter”，而是最小的、语义上有意义、可观察的 KiCad 编辑能力。它通常应该是 medium-grain editor capability，而不是 `set_x`、`set_y`、`toggle_bit` 这种微粒度字段写入。

判断一个能力是否适合作为 atomic capability，用这几个标准：

- 是否基于 stable handle 或明确 scope，而不是 raw pointer；
- runtime 是否能固定总结它的结果，例如 created / modified / removed / clamped / blocked / no_change；
- 是否能通过受控 editor adapter 执行，并在 Next Action profile 下进入 hidden journal；
- 是否非 modal，或者它明确声明自己是受控 interactive handoff；
- 是否能在 Chat live target 和 Next Action speculative target 下复用同一语义。

典型 atomic capability 应该回答三类问题之一：

- inspected：查询了什么状态；
- changed：改变了哪些对象；
- derived：根据当前设计推导出了什么结果。

Atomic capabilities 覆盖四类能力：

- query：selection、item lookup、bbox、neighbor、net membership、connectivity、visibility、design rules、layers、stackup；
- mutation：create、update、delete、move/rotate、assign net/layer/class、selection change、rule change、controlled route/fill/refill；
- validation：DRC/ERC subset、connectivity rebuild、collision/clearance check、rule parsing、manufacturability check；
- rendering：2D snapshot、layer-filtered snapshot、selection/region render、diff overlay、必要时的 3D/export render。

因此，atomic vocabulary 的合理粒度通常是 `create_items`、`update_items`、`remove_items_by_id`、`move_or_rotate_items`、`assign_net_or_layer`、`refill_zones`、`run_validation(scope)`、`render_snapshot(scope)`、`query_connectivity(handles)` 这类 editor capability。字段级修改可以放进 typed patch object，例如 `update_items` 的 geometry / property patch；不应膨胀成大量 model-facing micro tools。

约束：

- 原子能力只定义一份；
- 不按 Chat/Next Action 分叉实现；
- 是否允许 live mutation 由 profile 决定；
- 所有 mutation 都必须经过 executor 和 target binding。
- Chat live-board mutation 由具体工具直接执行；是否自然产生 KiCad Undo 取决于工具使用的原生编辑器路径。
- Next Action hidden mutation 进入 attempt journal / checkpoint / accept replay。
- 原子能力不暴露 raw `BOARD*`、`BOARD_ITEM*`、`SCH_ITEM*` 或 unrestricted editor globals。
- 细粒度字段修改可以存在于 typed patch object 内，但不应膨胀成大量 model-facing micro tools。

### 6.2 Wrapper Capabilities

Wrapper capabilities 是基于原子能力的常用封装：

- 脚本执行工具；
- 常用几何或 PCB 操作包装；
- routing/placement candidate generator；
- validation helper；
- render/observation helper；
- panel/table helper。

Wrapper 工具只是模型完成任务的路径之一。它们不能绕过 registry/executor，也不能直接拥有 Next Action publish 权限。候选生成、脚本、渲染和验证都只能产生 facts、artifacts 或 hidden attempt changes；published preview 必须由 runtime-only gate / promotion path 产生。

Wrapper 的准入标准必须严格。只有当一个能力提供以下至少一种价值时，才应做成 dedicated wrapper：

- control flow：例如脚本执行、recipe、批量 patch；
- human-facing workflow：例如 preview artifact、用户可理解的 structured diff；
- cross-operation reuse：例如稳定复用的 routing / placement / surface helper。

如果一个高层行为只是少量 atomic capability 的组合，应优先作为脚本、recipe 或 internal helper 运行，而不是新增一堆一次性 model-facing 工具。反过来，如果一个封装有产品语义、固定验证逻辑、专门 artifact 或 UI/approval 行为，则可以成为 wrapper，但仍必须通过同一 executor / execution context。

### 6.3 Script Execution Tool

脚本执行本身是一个 wrapper tool。模型传入脚本内容，由 runtime 管理执行。

脚本执行框架应被 Chat 和 Next Action 共用：

- Chat profile：默认绑定 live target，脚本工具内部执行一个原子操作 batch。
- Next Action profile：默认绑定 hidden attempt target，结果进入 attempt journal 和 preview/review 流程。

脚本不能拿 raw board object，也不能绕过 atomic kernel 直接写 KiCad 内部对象。脚本运行时拿到的是 capability facade：查询、创建、更新、删除、渲染、验证和 inspect execution 等能力都通过同一个 operation lowering。脚本可以循环和分支，但每个 state-changing action 都必须降低成 typed atomic operation。

脚本执行的核心合同是“同一段脚本、同一套 capability facade、不同 profile policy”。Chat profile 绑定 live execution context，降低后的 operations 逐个调用受控 editor adapter；每个 operation 是否使用 `BOARD_COMMIT` 由自身原生实现决定，中途失败时返回 `partially_applied` 和已经发生的 board change facts。Next Action profile 绑定 speculative execution context，脚本产生的 operation log / journal 只能用于 hidden attempt、render/validate/review 和 preview gate，不能直接写 live board。

当前实现状态：`kisurf_run_script` 的 Python SDK helper 是 operation-lowering facade。脚本仍不能拿 raw board object，也没有 mid-cell live C++ query RPC；但 Chat current-board 路径已经支持同一次工具调用内的 `queries[]` 预取。若模型需要在 Python 变量中使用当前 board facts，例如按 footprint 尺寸排序再移动，应在 `kisurf_run_script` 参数中传入 `queries:[{"kind":"query.items","filter":{"type":"footprint"}}]`。runtime 会先通过 current-board adapter 执行 bounded query，把结果注入 Python worker 的 runtime-managed prefetched query cache，于是 `session.query_items(...)`、`session.query_board_summary()` 能在同一个 cell 内同步返回匹配 facts。如果没有 `queries[]`，这些 query helper 仍会 emit query operation，结果只会作为工具执行结果返回给模型，不能被当前 Python 代码继续使用。provider-facing schema 和 SDK contract 已声明 `same_tool_query_prefetch=true`、`synchronous_prefetched_facts=true`，并且 tool result 只返回紧凑 `prefetched_queries` 摘要，避免把完整 query payload 再次塞进模型上下文。当前 Python SDK 的 model-facing 预取入口只接受 `queries[]`；query filter 的 `type` 必须使用 canonical item type，例如 `routing`、`track_segment`、`via`、`zone`、`footprint`、`pad`、`shape`、`drawing`、`item`，不再接受 `tracks`、`routes`、`footprints`、`vias` 这类别名。这个设计保持 board truth 只通过工具按需获取，同时让脚本可以对已观察事实做排序、循环和批量 mutation。

模型不需要显式 open/close session。脚本工具执行完成后返回 execution id 或 attempt id，后续 inspect 可以通过 id 指向历史执行。Chat 中一次脚本工具调用可以执行任意数量的原生 atomic operations；Next Action 中一次脚本工具执行对应 hidden attempt 内的一批 journaled changes。

## 7. Tool Contract

For `pcb.set_item_properties`, the resolved PCB item type determines the
writable keys. Chat live edits, hidden attempts and native replay must reject
empty patches, unknown keys and keys belonging to a different item type before
changing the target. A mixed valid/invalid patch is not a partial write.
Errors identify the target type and offending property; do not report a
successful edit for ignored input. For a valid layer-scoped operation, a fresh
query and the saved board must agree on which objects and widths changed.

Routing cross-sections (track width and via diameter/drill) and graphic
stroke width are the same native dimensions whether edited through a
geometry patch or a typed property patch. A hidden attempt must expose the
last write in both projections, including the dimensions used for preview
objects and observation bounds. Rollback restores that state in both;
neither editing nor observing it mutates the live board before acceptance.

Distinguish routed copper arcs (`track_arc`, with start, mid, end and
width) from straight `track_segment` items in live and hidden queries,
counts, edits and previews. The `routing` group includes both and vias.
A straight segment cannot use a copper arc as its parallel reference.
Preview and replay of an existing arc must retain its native curved copper
geometry, including after a midpoint edit. No separate model tool is needed.

工具是模型影响 KiSurf 的唯一正式入口。工具描述只描述能力和参数，不写模型策略。

工具定义需要表达：

- tool name；
- purpose；
- parameter schema；
- allowed targets；
- effect class；
- success semantics；
- failure semantics；
- artifact/handle reference semantics；
- execution id 或 attempt id 语义。

Status 语义必须稳定，不能由各工具自行发明一套成功/失败词。默认 vocabulary 是 `success`、`no_change`、`partial`、`blocked`、`invalid`、`conflict`、`failed`；如果工具需要表达 value clamp、自动归一化、跳过部分对象、DRC warning、connectivity stale、preview stale 等更细事实，应放入 `diagnostics`、`validation`、`blocking_state` 或 `details`，而不是扩展成新的顶层策略词。

失败语义由 executor 标准化。一个 model-visible failure envelope 可以是：

```json
{
  "status": "failed",
  "error_code": "invalid_filter",
  "message": "The query filter did not match the tool schema.",
  "effect": "no_state_change",
  "details": {
    "field": "item_type",
    "allowed_values": ["track", "via", "footprint", "zone", "shape"]
  },
  "execution_id": "exec_123"
}
```

这里的重点是事实反馈：

- 错在哪；
- 哪个参数或状态不合法；
- 是否已经改变 board；
- 有没有可引用的 execution/attempt；
- 模型接下来能依据哪些事实判断。

不要在工具描述或失败结果里写“请重试”“你应该改用某工具”。retry、correction、fallback 属于 system prompt、profile policy 或 Agent Loop 行为，不属于单个工具合同。

当前实现状态补充：failed mutation 的事实只存在于对应 `AI_TOOL_RESULT_ENVELOPE` 中，包括 `ok/status`、`effect`、`state_changed` / `board_changed`、`error_code`、`message` 和 diagnostics。该 tool result 的模型可见投影进入下一轮 provider context，由模型判断是否继续调用工具或如何向用户说明。Runtime 不扫描 assistant 正文，也不把模型输出替换为 `Required mutation tool missing`、`Tool-grounding conflict` 或其他硬编码回答。

## 8. Context And Memory

KiSurf 的 provider context 不是巨大 board packet。上下文主干是 message list。

### 8.1 Runtime Records

The desktop default data location is unchanged. An isolated run may set
`KISURF_AI_DATA_HOME` to an absolute data home: traces, memory, artifacts
and both agents' session stores then share its `ai` subdirectory. Explicit
store paths and provider profiles/credentials are outside that override.
Common and PCB QA processes must each allocate a fresh private temporary home
before any test can instantiate an agent, even if a home was inherited. They
must not read, modify, or clean up an engineer's existing AI data. Parallel
runs must not see each other's transcripts or compete for the same trace file.

`AI_SESSION_ENTRY` 是持久化记录，可包含：

- user message；
- assistant message；
- tool call；
- tool result；
- execution summary；
- memory summary；
- event reference；
- artifact reference。

不是所有 `AI_SESSION_ENTRY` 都进入模型上下文。

### 8.2 Model Context

`AI_AGENT_MESSAGE_LIST` 是运行上下文主干。每次执行把以下内容 append 到 messages：

- user message；
- assistant response；
- tool call；
- tool result；
- compacted summary message，必要时。

最终 provider input 是：

```text
AI_PROVIDER_CONTEXT =
  systemPrompt
  + historySummary
  + transformed AI_AGENT_MESSAGE_LIST
  + AI_MODEL_TOOL_PROJECTION
  + responseFormat / toolChoice
```

`historySummary` 是独立字段。达到配置 context length 的 80% 之前为空；达到阈值后由 Context Transform 填入，并与保留的最近完整 message 后缀一起发送。它不能伪装成当前 user message，也不能覆盖 live board truth。

Provider-neutral message contract：

- `user` message 可包含 text 和 typed image；
- `assistant` message 可包含 normal text 和 structured tool calls；
- `tool` message 必须保留 tool-call id、tool name、result envelope 和 error facts；
- provider adapter 可以改变 wire shape，但不能丢失这些语义；
- OpenAI-compatible wire JSON 只存在于 OpenAI adapter 和对应 adapter tests 中。

### 8.3 Context Transform

`AI_CONTEXT_TRANSFORM` 在 provider call 前执行：

- message filtering；
- 根据累计模型输出 token 触发 message-list compaction；
- optional summary injection only for already-selected session summaries；
- keep-recent selection；
- unresolved-task preservation；
- execution id preservation。

它优化的是 message list 和 session-visible summaries，不是 live board truth。

### 8.4 On-Demand Workspace Context

以下信息默认不注入 messages：

- board summary；
- item list；
- selected objects；
- nets/layers/rules；
- viewport；
- visual frame；
- DRC/validation；
- panel/table state；
- activity timeline；
- durable memory / local text memory search。

它们作为工具能力提供。模型需要时主动调用工具，工具结果再作为 tool result append 到 message list。

当前实现状态：Chat 与 Next Action 共用同一个 C++ `AI_BOARD_VIEW_TOOL` 和 provider-facing 名称 `kisurf_get_board_view`。它的参数 contract 是严格空对象 `{}`，只在模型主动调用时原样捕获当前实际 canvas。工具结果中的 `AI_VISUAL_SNAPSHOT` 是 typed image sidecar；provider message compiler 把它追加为多模态 image message，JSON payload 只保留图像元数据和当前 center / scale，不重复嵌入 base64。

执行目标由 Agent Profile/runtime 绑定，模型不传 `live` / `shadow` / `hidden`：Chat 捕获当前 live board；Next Action 有 active hidden attempt 时先把该 attempt materialize 到 native preview scene，再捕获实际画布并清理临时 scene。相同工具因此能用于 Chat 的工作区观察，也能用于 Next Action 的 `act -> observe -> validate -> review` 内循环，而不会形成两个视觉协议。

图层和 viewport 的改变分别由 `AI_BOARD_LAYER_VISIBILITY_TOOL` / `kisurf_set_board_layer_visibility` 与 `AI_BOARD_VIEWPORT_NAVIGATION_TOOL` / `kisurf_navigate_board_view` 承担。它们不返回图片，也不被计作 board mutation / undo；成功后改变会持续保留在用户与 Agent 共用的 KIGFX view 中。截图工具不再包含任何旧控制参数，也不保留兼容解析。

Next Action 的首轮 provider input 只内联有界的 semantic-event envelope：work state、触发原因、dependency / viewport / cursor fingerprints、active tool 与 attempt policy。placement / routing / structured-surface work-state packet 不得内联；模型需要时必须显式调用 `observation_read`，由该工具在调用时从本轮绑定的 context snapshot 生成有界结构化事实。该结果限制数组数量、嵌套深度、超长字符串和总序列化体积；超限时返回 `observation_truncated`、`omitted_sections` 与对应的 board-query / visual tool 指引，而不是把大对象原样送进下一轮。`observation_read` 不是第二个图像接口，也不能改变画布。旧 workspace-view、visual-reference resolver 和 model-facing hidden-render 工具已经直接删除，不保留别名或兼容入口。需要 grounding 时，图像 sidecar 与结构化 board query/handle facts 共同提供证据，pixel-only 信息仍不能作为 mutation truth。

Provider input compiler 的 on-demand context hint 必须由当前 tool projection 推导：catalog 含 `kisurf_get_board_view` 时才提示模型按需调用；需要不同画面时先调用已投影的图层或 viewport 控制工具，再显式截图。没有投影的工具不能出现在提示中。工具参数错误按各自 schema 返回事实性 failure envelope，不暴露旧参数或旧工具名。

Observation 工具必须是 scoped、filterable、bounded 的，不应变成“实时大包”。最小 observation surface 应覆盖：

- structural query：board / schematic / surface 的概要、nets、layers、rules、selection；
- scoped geometry query：按 handle、region、net、layer、item type 查询 bbox、邻近对象、连接关系；
- targeted validation：按 scope 运行 DRC/ERC subset、clearance、connectivity、surface validation；
- render snapshot：通过 `kisurf_get_board_view({})` 捕获当前 canvas；需要 region / selection / zoom 时先调用 viewport navigation，需要 board layers 时先调用 layer visibility；preview/hidden/live target 由 runtime profile 绑定；
- delta inspection：比较一次 execution / attempt 前后的 created / modified / removed / validation changes。

视觉图像只是 observation tool 的一种 artifact。它必须带 provenance、scope、state version 和可解析 sidecar；pixel coordinate 只能作为证据，不能直接成为最终 mutation truth。

### 8.5 Context Budget Policy

当前默认 policy：

- 能从模型配置读取 context length 时，以其 80% 作为累计模型输出 token 的压缩阈值；
- 读取不到模型 context length 时，按 200K 处理，阈值为 160K 模型输出 token；
- Profile 的正整数窗口是手动覆盖值；留空（持久化为 0）表示自动。在激活自动 Profile 时只向该 Base URL 异步读取一次模型目录，按精确模型 ID 取已报告的上下文窗口，不把最大生成长度当作窗口。Chat 和 Next Action 共享本次激活的结果；每次组装请求时取一次值。目录不可用、尚未返回或没有窗口时立即使用 200K，不阻塞编辑器，不把旧 Profile 的响应套到新模型，也不把目录放入模型上下文。
- 不要每次 provider call 都压缩；
- provider usage 中的 completion/output token 是首选计数；缺失时才估算 assistant text 和模型生成的 tool-call 内容；
- user/system text、tool catalog、tool execution result 和类型化图像当前都不计入这个阈值；
- Chat 与 Next Action 共用这一条 policy，不增加 tool-result、visual、activity、memory 或 request-kind 专用预算。

这只是 KiSurf 当前默认 policy，不是模型真实 context-window 占用的精确测量。它严格按当前产品决策实现，后续只有在明确修改规范时才调整。

当前阶段 memory/retrieval 只做本地纯文本检索，不引入 embedding。

## 9. Chat Agent Profile

Chat Agent 是用户主动指挥的执行型 Agent。

规则：

- 默认 target 是 live board；
- 修改直接作用于真实 board；
- Agent Core、Chat Runtime 和 Executor 不按用户消息管理 Undo 或 request transaction；具体工具自然使用 KiCad 原生 commit 时保留其行为；
- 纯查询工具不会产生 Undo；`kisurf_undo` 只调用当前编辑器 Undo 栈，不创建新的 transaction；
- 脚本工具不建立额外 Undo/batch；部分成功时必须返回准确的 partial-change facts；
- 不使用 ShadowBoard 作为默认执行目标；
- 不需要 Show / Accept / Reject；
- 如果执行失败，tool result 返回结构化失败事实；
- 如果执行成功，返回 execution id、变更摘要、changed handles、warnings；
- 用户需要回退时使用 KiCad 自己提供的 Undo。

Chat Agent 不被动接收完整 board state、截图或 activity timeline。它需要这些信息时，通过工具按需获取。

Chat UI 使用一条统一事件时间线，不再拆成 `Chat` / `Log` 页签。用户输入、reasoning block、normal assistant text、每次 tool call 和最终 assistant 输出按发生顺序形成独立条目。tool result 完整内容只进入模型 message list，UI 仅更新对应 tool item 的 running / success / failed 状态并显示工具名，不显示参数、JSON payload 或返回图像。reasoning 完成后默认折叠；`New Chat` 同时清空显示时间线并开启新的模型会话。显示时间线与 `AI_AGENT_MESSAGE_LIST` 是两个边界：前者可以展示运行事件，后者只按 context policy 投影模型真正需要的消息，不能因为 UI 需要可观察性而把全部活动日志自动塞回 provider context。

## 10. Next Action Agent Profile

Next Action Agent 是后台事件驱动的建议型 Agent。

规则：

- 由 semantic editor event 驱动；
- raw mouse move 不直接触发 LLM；
- 纯 Zoom/Pan 与 view revision 不构成新语义 step，也不取消正在生成的建议；
- routing/placement 激活状态优先来自 KiCad 工具生命周期；
- 默认 target 是 shadow board 或 hidden surface；
- hidden attempt 可以多轮调用工具、观察、验证、回滚；
- 用户只看到通过 review 和 runtime gate 的 published preview；
- preview 出现在工程师工作界面，不属于 chat panel；
- Accept 校验 preview lease、accept token、base hash、context version、validation state；
- Accept 后通过 editor adapter replay/promote exact journal 到 live board。

Accept 路径采用 promote-or-replay 策略：如果 live board 与 hidden attempt 的 base fingerprint 仍一致，可以 fast-path promote / apply validated result；如果 live board 已变化，runtime 必须 invalidate preview，或按 journal 在新 live state 上 replay 并重新 validation。模型不直接决定这个分支，runtime 依据 lease、base hash、context version、attempt journal 和 validation facts 判断。

Next Action 可以共享 Chat 的底层工具和脚本执行能力，但 profile 会限制 target 和 effect class。

当前实现状态补充：Panel 侧 Next Action 触发入口已收敛为 semantic event dispatch。开启 Background / Next Action Agent 不会启动周期性 idle polling，也没有 one-shot debounce timer；同一 UI event-loop 批次内的语义事件通过单个 `CallAfter` 合并，只调度一次 `HandleNextActionSemanticEvent()`。Routing 由 route start/corner commit，Placement 由 object attach/离散 transform/place commit，Board Setup 表格由 cell leave/cell changed 驱动。raw mouse move 与纯 Zoom/Pan 不触发、不 supersede，fingerprint 只使用 document/selection revision 和稳定工具/面板语义，不使用 view revision。旧 `PulseNextActionAgent` / `ShouldContinueNextActionIdlePulse` / `m_NextActionPulseTimer` 命名和接口已移除，避免把 Next Action runtime 重新导向定时轮询模型。

## 11. Current Transition State

当前 Chat production path 已经收敛到统一 registry / executor，不再通过 runtime-level handler fallback 执行模型工具调用。剩余 `AI_TOOL_CALL_HANDLER` 只作为 session tool target、semantic target 或线程封送接口存在；它不能成为 Agent Core 的执行入口。旧 `AI_TOOL_CALL_DISPATCHER` 类已从生产源码中删除，后续不能再恢复“逐个 handler 试探 unknown_tool”的执行路径。

后续新增或迁移工具必须继续落到：

```text
AI_TOOL_BASE / AI_TOOL_DEFINITION
  -> AI_TOOL_REGISTRY
  -> AI_MODEL_TOOL_PROJECTION
  -> AI_TOOL_EXECUTOR
  -> AI_TOOL_RESULT_ENVELOPE
```

已有 handler 能力只能迁移为具体 `AI_TOOL_BASE` implementation，或作为某个 tool 的内部 target；model-facing 工具定义必须来自统一 registry projection。

## 12. Source Spike Status And Remaining Verification

On the PCB canvas, an event captures the document revision, native selection
and current tool, not a board index or content hash. A routing suggestion is
bound to the fixed start, net and layer, never the moving end. Selection
identity is the unordered set of selected UUIDs. The same event capture is
used for publication and acceptance. A deferred inventory is unknown, not
empty. Only an explicit observation or candidate tool may request the
detailed canvas index. Read native facts in separate editor callbacks; carry
only IDs and owned observations between callbacks. Recheck the originating
event and board revision before continuing. If either changes, discard the
entire partial observation. Sort the assembled value data off the editor
thread, then check the event again before returning it. The detailed index
is not part of the event history.

The PCB editor's user-level tool stack owns the active placement action.
Clearing the selection, activating a generic drawing coroutine or moving the
cursor does not replace that action. Once the native tool is popped, a prior
command name must not resurrect a via placement. A routing tool must also
have a fixed start before opening a routing episode. The native router signals
successful start, intermediate fix, unfix and end transitions. The editor's
monotonic routing slot distinguishes successive gestures even at the same
pad, net, layer and width. Scheduling and acceptance both depend on this
slot; hover and refused fixes do not advance it.

The activity timeline is an audit trail, not an episode clock. Compare the
current native work slot to the dispatched slot before cancelling a request
or expiring a lease. Pointer movement (including keyboard nudges) must not
cancel the response or invalidate acceptance. Bind inspection, publication
and acceptance to the initiating semantic tick, not the newest log entry.

For native two-point graphic placement (line, rectangle, circle), a gesture
starts when the drawing tool is armed. Fixing the first point changes the
slot; pointer motion does not. Finishing, cancelling, or starting another
gesture at the same coordinates invalidates the previous slot. A reviewed
shape must match the active tool, layer, stroke width, and any fixed origin.
Only the native drawing loop may finish it; acceptance must not leave an
unfinished duplicate under the cursor or bypass another tool's busy state.

For a new footprint, arming Place Footprint or opening its library chooser
is not a placement episode. Start only once the native placement tool owns
the selected footprint. Observation identifies that instance by UUID,
library ID, reference, side/layer and orientation. Its changing cursor
position is not the suggested landing position or a lease dependency.
Replacing the instance, rotating, flipping, placing manually or cancelling
invalidates work for the previous slot. Observing the attachment neither
inserts it into the board nor authorizes acceptance; only the native
placement tool may finish that gesture.
An explicit `observation_read` with `scope: "active_tool"` reads the event's
native tool facts without indexing the canvas. A full workspace read remains
available independently; a tool-only read makes no claim about board contents.

A footprint-placement attempt binds its attached UUID at session creation
and retains it through journal rehydration. An absolute `move_items` of
that instance is the landing instruction. Preview clones its actual library
geometry; native DRC replays on a private board that contains that footprint
exactly once, whether the original was staged by the picker or inserted by
another command. Do not publish a placement gesture containing an unrelated
edit or cursor-relative motion. Tab finishes the native placement of the
same object at the reviewed position; a manual click or Esc wins instead.

While Board Setup owns the workspace, the suspended canvas tool is not the
current work state. A native grid commit or cell transition can start one
structured-surface step; opening the dialog or typing does not. A published
proposal is bound to the focused table/cell and its observed values. A later
semantic event must check that binding before deciding to keep the proposal.
Capture the focused dialog before considering the canvas. A table event or a
publish/accept check in Board Setup must not enumerate board geometry, hash
items, evaluate DRC or build the canvas action catalog. Keep the document
identity and revision, enabled layers, design minimums and observed table
state. Unobserved geometry is not evidence of an empty board.
Tab applies only the displayed, reviewed cells to the dialog, not to the
project. Board Setup's own OK and Cancel retain their native meanings.

The same contract applies to PCB Table Properties: the surface is bound to
the particular table UUID and dialog instance. Initial cursor positioning,
typing and opening the dialog are not decisions. The model observes and
addresses displayed rows and columns, including the reversed columns of a
back-layer table. A covered cell is not an editable target. Tab accepts only
a reviewed proposal outside the cell editor; only the dialog's native OK
writes the draft to the board. Cancel must leave the original table intact.

统一 tool registry / executor 已经成为 Chat production path 和 Next Action provider loop 的主入口。本节不再描述“迁移前置条件”，而是保留必须持续验证的源码 spike 主题：它们用于证明 execution runtime / policy plane 能稳定承载 Chat live execution 和 Next Action speculative execution，并指导后续新增工具不要绕开当前边界。

1. **Speculative state representation**
   - 验证 hidden attempt 应先采用 full board clone、copy-on-write overlay，还是 journaled delta replay。
   - 第一阶段优先选择可靠的 speculative board boundary；性能优化不能早于语义正确性。
   - 默认方向应先保证真实 speculative state boundary 能支持“尝试、观察、验证、发布前不污染 live board”；即便 MVP 使用较粗的 clone，也比一开始只靠 live model replay 更符合 Next Action 产品语义。
   - spike 必须覆盖 routing、zone fill、connectivity cache、selection、preview item provenance 和 accept replay。
   - 模型决定尝试后，PCB 布局和布线会话才从编辑器读取已有对象，在此基础上创建检查点。整个隐藏板仅由本次 attempt 持有；退出、取消或发布后释放。持久记录保留操作日志、变更对象与审阅证据，不保留整块隐藏板。发布前不修改真实板，画布预览须通过 review、gate 和 lease，接受时再校验 token 并重放日志。仍需验证布线、覆铜、连接性缓存、大板性能和真实 GUI 的预览与接受。

2. **Replay determinism**
   - 验证 hidden attempt 的 operation log / journal replay 到 live board 后，是否能产生与 preview 一致的结果。
   - router、zone refill、DRC、auto-generated geometry、netclass clamp 等会受当前 editor state 影响的能力必须记录足够的输入和结果事实。
   - 若无法证明 deterministic replay，Accept 必须走 invalidate / revalidate，而不是直接套用旧 preview。

3. **KiCad busy-state arbitration**
   - 验证 `PCB_EDIT_FRAME::CanAcceptApiCommands()`、active tool、modal dialog、long-running operation、interactive routing / move / zone-fill 等状态下，具体工具的 editor adapter 应如何拒绝调用。
   - Executor 只标准化工具返回的事实，不在 Agent Core 中复制 editor 状态机。

4. **Tool execution consistency**
   - 验证多个 live mutation 的 tool result / execution id 可区分，且框架不为 request 添加 commit。
   - `kisurf_run_script` 中途失败时，核对成功的 operation、未执行的 operation 和真实板状态；`kisurf_undo` 只撤销编辑器现有栈顶。
   - Next Action Accept 由其 editor adapter 负责 journal replay/promote；Agent Core 不管理 Undo。

5. **Script capability facade**
   - 验证 Python-first script 能否只拿 capability facade，而不拿 raw `BOARD*`、`BOARD_ITEM*` 或 `pcbnew.GetBoard()`。
   - 所有 state-changing call 必须进入同一 executor / atomic kernel / journal 路径。
   - Chat 和 Next Action 共享同一个 script backend，只通过 profile policy 切换 live target 或 speculative target。

6. **Result summarization quality**
   - 验证工具失败、blocked、partial、clamped、no_change、validation issue、artifact reference、affected handles、execution id / attempt id 是否足够模型继续推理。
   - 工具结果只返回事实，不写 retry / correction / fallback 策略。

这些 spike 的结论必须继续回写到实现文档和测试里。不能在没有源码验证的情况下，把新的 full clone、overlay、journal replay、Python embedding、preview promote 或 busy-state handling 假设当成已经成立的长期事实。

## 13. Implementation Direction And Current Status

实现顺序和当前落地状态：

1. **C++ tool base class**
   - 定义 `AI_TOOL_BASE` / `AI_TOOL_DEFINITION`、effect class、capability flags、parameter schema、Execute contract。

2. **Unified registry and projection**
   - 建立 `AI_TOOL_REGISTRY`。
   - 按 Agent Profile 生成 `AI_MODEL_TOOL_PROJECTION`。
   - 禁止模型看到 runtime handler 和内部权限实现。
   - 明确普通 model-facing 工具不能直接 publish Next Action preview。

3. **Unified executor**
   - 建立 `AI_TOOL_EXECUTOR`。
   - 集中处理 lookup、validation、policy、target binding、execution、failure normalization、event logging。
   - Executor 不暴露 execution-specific revert，也不按 request id 管理 Undo；具体编辑操作沿用 KiCad 原生语义。
   - 具体 PCB 工具通过 editor adapter 接入 KiCad 原生 busy-state / command-acceptance gate，避免 active modal tool、dialog、long-running operation 期间错误执行。
   - `kisurf_run_script` 由 Python worker lowering 成任意数量的 typed atomic operations，`current_board_operation_loop` 将这些 operations 逐个交给 current-board adapter。每个 operation 独立使用其原生 KiCad 编辑路径；脚本不建立额外 commit/batch。任一 operation 失败时停止后续执行，并以 `script_partially_applied`、`board_mutated` 和 operation results 准确说明已经发生的修改。
   - `kisurf_run_script` 的 model-facing registry projection 必须包含 Python SDK contract：脚本入口对象是 `session`，常用方法包括 `session.create_via(...)`、`session.create_track_segment(...)`、`session.create_track_polyline(...)`、`session.move_items(...)`、`session.delete_items(...)`、`session.query_items(...)`、`session.query_board_summary()` 等；Chat 投影的 execution target 是 `current_board`。这必须进入 `AI_TOOL_REGISTRY::ProjectModelTools()` 的 provider-neutral tool definition，再由具体 provider adapter 转成 wire catalog；模型只看到 SDK facade 和参数 schema，不看到 Python worker、raw board pointer、handler-local catalog 或 commit implementation。Chat direct `kisurf_run_script` 的顶层参数支持 `queries[]`，runtime 在 Python worker 执行前预取 current-board facts；tool result 只返回紧凑 `prefetched_queries` 摘要。
   - 当前 executor 已在 registry dispatch 前执行 parameter schema validation。以 `kisurf_run_script` 为例，缺少 `script` 时不会进入 Python/session handler，而是直接返回 `invalid_arguments`、`no_state_change`、diagnostics 和 factual message。`AcceptsRawArguments()` 的内部 raw-payload 工具可跳过这道 schema gate，但普通 model-facing 工具不能绕过它。`kisurf_run_script` 的 provider schema 通过 `python_sdk_contract` 发布可用 `session.*` 方法、atomic operation entries 和参数约束，让模型能构造脚本，而不是依赖内部 handler 知识。
   - Chat 与 Next Action 的 provider function catalog 都只投影同一个 model-facing `kisurf_run_script`。它通过共享 `script_runtime_contract`、`python_sdk_contract` 和 `atomic_operation_entries` 告诉模型怎样调用 `session.*` SDK；atomic kind 和 per-kind contract 只维护在 `KISURF_AI_SCRIPT_TOOL_CONTRACT`。Chat 将 typed operations 交给 current-board batch；Next Action 将同一批 operations 应用到 active hidden attempt，只有发布并接受后才 replay 到 live board。

4. **Tool result envelope**
   - 统一 success/failure/partial/artifact/handle/execution id/attempt id 语义。
   - 工具失败必须返回事实，不写 retry 策略。
   - 当前已落地公开 `AI_TOOL_RESULT_ENVELOPE` 类型，executor 使用它生成统一 model-visible result JSON；后续新增工具不得绕过 executor 自行定义另一套 tool result envelope。executor 已支持从 tool output 提升顶层 `attempt_id`，Next Action review / hidden-attempt 工具在绑定 attempt frame 时会把数字 attempt id 写入 model-visible envelope，避免模型只能从 payload 中猜测 attempt provenance。`kisurf_get_board_view` 的失败按统一 schema 返回，并通过 typed `AI_VISUAL_SNAPSHOT` 携带成功图像；JSON envelope 不复制图像像素。
   - 具体工具被 busy-state gate 或 command-acceptance gate 拒绝时，工具返回事实性的 blocked / no-state-change 信息，executor 再包装为统一 envelope；结果不包含 retry / fallback 策略。

5. **Agent Core extraction**
   - 从现有 runtime 中抽出 provider loop、tool-call loop、message append、cancellation、prompt trace。
   - Core 只依赖 executor 接口。
   - 明确禁止 Core 直接知道具体工具名、KiCad mutation、preview/accept 业务规则或 UI 行为。
   - 当前 `AI_AGENT_CORE` 已由 `AI_RUNTIME::Submit()` 注入 `AI_AGENT_PROFILE_POLICY` 和 agent kind；Chat grounding / required-tool / post-tool verification 逻辑留在 profile policy，不再由 core 直接创建 Chat policy。Core 生成 visual artifact provenance 时使用注入的 agent kind，避免共享 Core Loop 把 Next Action 产物错误标成 Chat。Core 还支持 `m_ToolProfileContext` 透传，并由 `SharedAgentCorePassesWorkflowProfileContextToExecutor` 锁定：共享 loop 可以把 workflow runtime binding 交给 executor/tool，但 Core 自身仍不依赖具体 workflow 类型。当前 Next Action provider/tool-call loop 已切换到共享 Core；Next Action 的 validation artifact、large result archive、attempt safety policy/provenance 和 tool-round observability 通过 Core context hooks 注入，而不是在 Core 里写 Next Action 专用分支。tool round 只记录执行轨迹，不产生独立预算失败。

6. **Message-list context runtime**
   - 明确 `AI_SESSION_ENTRY`、`AI_AGENT_MESSAGE_LIST`、`AI_PROVIDER_CONTEXT`、`AI_CONTEXT_TRANSFORM`。
   - 实现“模型 context length 的 80%，未知则 200K/160K”的单一 model-output-token policy。
   - 当前 `AI_AGENT_SESSION_RUNTIME` 只累计 assistant/model 生成的输出 token；provider usage 优先，缺失时使用估算值。User text、system prompt、tool catalog、tool execution result 和类型化图像不计入这一阈值。达到阈值前不做 message compaction；达到阈值后只投影最近的完整消息后缀，并把省略历史写入独立 `historySummary`。Provider continuation 使用交付层返回的 JSON 预览或完整结果。读取归档不触发 message compaction，也不改变类型化图像的交付。
   - Board/visual/activity/panel 信息都不自动注入。结构化事实由对应 bounded query 按需获取；板上图像只由 `kisurf_get_board_view` 在模型调用时捕获一次，避免定时截图或每轮把工作区状态重新塞入 message list。
   - 当前 `kisurf_query_items` 已按 bounded observation 原则收敛：current-board adapter 和 session/shadow query 默认最多返回 200 个 item，模型可通过 `filter.max_items` 显式控制返回量，硬上限 1000，并可通过 0-based `filter.offset` 翻页。工具结果会同时返回 `total_count`、`returned_count`、`truncated`、`max_items`、`offset`；如果 `truncated=true`，模型应通过更具体的 `filter` 或 `filter.offset + filter.max_items` 后续查询继续获取所需对象，而不是依赖一次全量 board dump。真实项目 E2E 必须把默认 bounded query 和显式大页查询分开验证：默认查询验证 `total_count / truncated` 语义，只有显式 `filter.max_items` 足够覆盖目标集合时，才允许用返回 handles 做全量枚举式 mutation。
   - 当前 provider input compiler 的 context-access hint 从实际 catalog 投影：Chat 与 Next Action 都可按需使用 `kisurf_get_board_view` 获取图像；Next Action 另用 `observation_read` 获取本轮有界 work-state facts。Next Action decision / review input 只内联有界 semantic-event envelope 和 callable tool names，不携带 visible-object details、board summary、panel schema 或 `work_state_packet`；模型主动调用后的 observation tool result 也必须保持有界，详细对象、规则和画面继续通过相应专用工具取得。

7. **Current handler migration plan**
   - 把现有 `AI_TOOL_CALL_HANDLER` / `AI_SESSION_TOOL_CALL_HANDLER` 当成迁移来源。
   - 先把每个硬编码工具描述迁移为 `AI_TOOL_BASE` 实例。
   - 再让 catalog 从 registry projection 生成。
   - 旧 `AI_TOOL_CALL_DISPATCHER` 已删除；不能再设计一个 dispatcher 逐个 handler 试探 `unknown_tool`，也不能把它改造成 executor 的外壳。
   - 当前生产 Panel 装配已前进一层：`AI_AGENT_PANEL::ConfigureActionToolCalls()` 不再创建 legacy dispatcher，也不再把 Chat session tools 经由 “dispatcher 逐个 handler 试探” 路径执行。Panel 直接持有 `AI_SESSION_TOOL_CALL_HANDLER`，用 `AI_MARSHALLED_TOOL_CALL_HANDLER` 只做 registry tool 内部线程封送；`RegisterChatSessionRuntimeTools()` 注册出的 `AI_TOOL_BASE` session tools 委托到这个 marshalled session target。Chat runtime / panel model 已删除 legacy `SetToolCallHandler()` 执行入口，provider tool calls 只通过 `AI_TOOL_EXECUTOR` 执行。scoped semantic UI action 已作为独立 registry tool 暴露，用于受控 UI semantic tree action；broad legacy `kisurf_run_action` / `kisurf_check_action` 及其 action handler / registry tool class 已从生产源码中删除，不再进入 Chat provider catalog。旧 handler-backed executor / action runner / action policy 类也已从生产源码中删除；剩余 `AI_TOOL_CALL_HANDLER` 只作为 session / semantic target 的内部桥接接口，不是 Agent Core 的执行入口。

8. **Chat live-board execution**
   - Chat 默认 live target。
   - 去掉 Chat UI 的 Show / Accept / Reject。
   - 基础 CRUD 必须能在真实项目上成功。
   - 所有 live mutation 必须经过 executor 和受控 editor adapter，不能由模型或 Python 直接改 raw board object；是否使用 KiCad commit 是具体工具实现细节。
   - 当前 PCB adapter / executor 路径已用 QA 覆盖 current-board CRUD，包括 `kisurf_query_items` 按 `{"filter":{"type":"routing"}}` 返回 track segment + via，以及 `kisurf_run_script` 内调用 `session.delete_items(filter={"type":"routing"})` 批量删除当前板布线对象。该路径经过 `AI_TOOL_REGISTRY -> AI_TOOL_EXECUTOR -> AI_SESSION_TOOL_CALL_HANDLER -> KISURF_AI_PCB_SESSION_APPLY_ADAPTER`。脚本即使内部降低为多条 atomic ops，也仍是一次 provider tool call、一个 `execution_id`；各 operation 使用自己的原生编辑路径，部分失败会如实返回已经完成的修改。对于“删除所有布线 / 清空某类对象”这类全局或大集合修改，模型应在脚本中使用明确 `filter`；先默认查询 200 条再按 handles 删除，只能表示“删除已返回的这 200 条”，不能表示删除全部。

9. **Next Action hidden-attempt execution**
   - 保持 event-driven scheduler。
   - hidden attempt 使用 shadow target。
   - published preview 必须经过 review/gate。
   - accept replay 到 live board。
   - 明确实现 hidden attempt state representation spike：先用可靠的 speculative board boundary，再评估 full clone、copy-on-write overlay 或 journal replay 优化。
   - 当前实现状态：`AI_NEXT_ACTION_RUNTIME::buildAttempt()` 会创建独立 `AI_EXECUTION_SESSION`，记录 base checkpoint / hidden step / session journal，并把 render、validation、budget counters、candidate tool provenance 写入 `AI_NEXT_ACTION_ATTEMPT_RECORD`。`publishAttempt()` 只发布经过 review gate 的 suggestion，并把 `preview_lease`、`accept_token`、`attempt_id`、dependency fingerprint 和 preview gate result 写入 runtime provenance。`AddPublishedSuggestion()` 已加 runtime publish admission gate：legacy route / zone / shape / panel-fill / action / anchor-focus operation suggestion 不能再绕过 runtime gate 直接进入 published suggestion store；非 runtime provenance 的 preview/edit object payload 会被拒绝，仅伪造 `{"runtime":"next_action"}` 但缺少完整 `preview_lease` / `accept_token` publish envelope 的可见 preview 也会被拒绝。候选和旧 operation preview 必须先进入 hidden attempt / review / gate 流程。`RuntimeHiddenAttemptExecutesAtomicOperationIntoShadowJournal`、`RuntimeExecutesShadowApplyCandidateToolAgainstHiddenAttempt`、`RuntimeValidateToolRefreshesAttemptSessionAfterScriptInSameReviewLoop`、`RuntimeRollbackToolRestoresAttemptJournalBeforeValidationInSameReviewLoop`、`RuntimeRejectsNonRuntimePublishedPreviewObjects`、`RuntimeRejectsRuntimePreviewObjectsWithoutPublishEnvelope` 等测试覆盖了 hidden mutation、script hidden-attempt operation batch、render/validation freshness、rollback 后再观察、publish gate，以及 publish 前不直接修改 live board 的路径。

10. **Verification on real project**
   - 不能只测空项目。
   - 必须打开真实 KiCad project。
   - 测试 Chat 的基础增删改查。
   - 测试 Next Action 开启后不阻塞 UI。
   - 编译和运行时检查 Visual Studio / GUI 弹窗。
   - 当前已加入并验证 `AiPcbActualProjectE2E` suite：从 `demos/pic_programmer/pic_programmer.kicad_pcb` 和 `demos/video/video.kicad_pcb` 加载真实 demo board 到内存，覆盖 shadow seeding 与真实 track/via count 对齐、session query/create/update/delete/accept、Chat direct-live create/query/move/delete、footprint size facts、alias reuse、relative point reference、routing 删除等路径。该验证不写回 demo 文件。
   - 当前 GUI smoke 已通过 Visual Studio x64 环境和 `tools/run_from_build.ps1 -BuildDir .\out\build\x64-release -App pcbnew -AppArgs .\demos\pic_programmer\pic_programmer.kicad_pcb` 打开真实 demo board。Agent panel 只保留一条统一时间线以及 `Model...`、`New Chat`、`Next Action Agent`、输入框、`Send`、`Stop`；旧 `Chat` / `Log` 页签和 Show / Accept / Reject 按钮均不存在。真实 provider 回合中，user、working、thinking、tool call、tool result、provider error 和 final answer 已按独立条目显示；`New Chat` 会恢复空时间线。`kisurf_get_board_view` 成功捕获实际画布像素附件，Chat direct-live CRUD 在真实 `pic_programmer` board 上验证了 via 创建、别名查询、移动和删除，状态栏计数 6 -> 7 -> 6，三个 mutation execution 分别对应 `AI chat current-board edit #2/#4/#5` undo 项，并已通过原生 Edit/Undo 菜单逐项撤销。Computer Use 对该机器的 KIGFX canvas 捕获仍显示白色，但实际对象 hit-test、属性面板、board counts 和 board-view tool 像素附件均可用，因此不能把白色自动化截图误判为未加载 board。启用 `Next Action Agent` 后用一次真实 Pad 选择触发 semantic event，5 秒观测内进程 `Responding=True`，随后正常关闭后台开关，未出现 DLL / 系统错误 / fatal error 顶层窗口。真实 GUI 快捷键 Accept 和完整 provider-driven preview / Accept GUI 端到端仍必须作为后续 GUI smoke / manual validation 项，不能用 headless QA 或进程响应替代。
   - 当前已补语义 UI 递归防回归：`SemanticUiTree()` 不能调用 `contextSnapshotWithPanelState()`。后者会插入 panel state，而 panel state 又需要 `SemanticUiTree()`；当 provider recovery artifact 存在时会造成启动期 stack overflow。实现上改为 `baseContextSnapshot()` 读取不带 panel-state 的 editor context，`contextSnapshotWithPanelState()` 再统一 upsert panel state。
   - 当前已补真实 board 级 provider / preview / accept E2E：`AiPcbActualProjectE2E/PicProgrammerNextActionProviderPreviewAndAcceptAddsVia` 加载 `demos/pic_programmer/pic_programmer.kicad_pcb`，使用 scripted Next Action provider 生成 placement suggestion，经过 hidden render / validation / review gate，调用 `model.PreviewSuggestion()` 将 published preview object materialize 到 `KISURF_AI_PCB_PREVIEW_ADAPTER`，再通过 `AcceptAiPcbSuggestion()` replay attempt journal 到真实 board，验证 GND via 数量增加且 suggestion 进入 Accepted 状态。该测试覆盖真实 board 上 provider-generated suggestion、native preview object materialization、accept replay 和 commit boundary；真实 GUI 人工快捷键 Accept 仍作为 GUI smoke / manual validation 项，而不是当前 headless QA 的 blocker。

PCB Placement has since passed a native GUI Tab-accept test on a copy of ECC83:
moving P5 and refilling zones was observed in the editor and persisted on disk.
Cursor motion alone is not a publish, expiry or accept dependency. Document,
selection, tool and semantic-event changes remain dependencies. The same GUI
test rejected a second published proposal without modifying the board.

Board Setup / Text & Graphics / Defaults passed a Visual Studio native GUI
test on a temporary PIC programmer project with a loopback provider. A grid
transition triggered observation, a Python surface patch, render, validation
and review. Silk line width displayed 0.23 mm as a highlighted proposal.
Moving to another cell removed it before a new proposal appeared. Tab accepted
the displayed value into the dialog; Cancel and reopen restored 0.1 mm.
Repeating Tab, OK and Save persisted silk_line_width=0.23 in the project file,
without changing copper_line_width=0.2. This verifies the editor interaction,
not the quality of a commercial model's autofill suggestions or every grid type.

## 14. Final Architecture Rule

Board Setup grid contract: observing a cell reads committed dialog values and never
finishes an engineer's active edit. A proposed value is drawn at its target without
calling the table setter. The visible proposal belongs to that dialog, page, table
and set of reviewed cells. Acceptance must preflight all cells before the first
write: an active editor, stale value or read-only target invalidates the proposal.
Accepted values are dialog edits; the ordinary Board Setup OK/Cancel path owns
persistence. Neither observing, rejecting nor expiring a suggestion changes the table.

后续任何新功能都按这条规则判断：

```text
Can this be expressed as a registered C++ tool plus an Agent Profile policy?
```

如果可以，就不要新建一套 Agent runtime。

如果它改变的是：

- provider loop；
- tool-call loop；
- message list；
- context transform；
- memory backend / search tool；
- tool execution；
- tool result envelope；
- provider failure handling；

那它属于共享底座。

如果它改变的是：

- 是否 live mutation；
- 是否 hidden attempt；
- 是否 preview；
- 是否需要 accept；
- 何时触发；
- 何时取消；
- 是否允许 publish；

那它属于 Agent Profile / Workflow Policy。

Tool 模块还必须遵守下面的最终规则：

这一组规则来自 Codex 线程 `019ec6bd-4abd-7f30-a8b6-926b7e3389c7` 最后部分关于 Tool 模块的讨论。它是本文档的最新收敛版本。若本文前文的历史描述、阶段性实现说明或调研摘录与下面规则冲突，以这里为准。

- 模型可见工具只有两类：atomic capability 和 wrapper capability。Execution runtime / policy plane 不是第三类工具，不进入 provider catalog。
- 所有工具都是 C++ runtime module，必须继承统一 tool base class 或等价 definition type。完整定义只注册在 `AI_TOOL_REGISTRY`；定义了工具不等于暴露给模型，模型只能看到 Agent Profile 过滤后的 `AI_MODEL_TOOL_PROJECTION`。
- Provider-facing projection 只包含模型调用所需的信息：tool name、description、parameter schema、必要 effect / result 语义和少量约束。不得把 C++ handler、UI renderer、permission implementation、raw pointer、undo/journal implementation、runtime target binding、preview / accept gate 或 internal policy metadata 暴露给模型。
- 不能在 prompt、provider request、handler 或 workflow 里手写另一套工具协议。Provider catalog 必须由 registry projection 生成。
- Agent Core 不依赖任何具体工具类。Core 只维护 system prompt、message list、provider turn、tool-call loop、tool result append、cancel/stop condition；解析到 tool call 后只能交给 `AI_TOOL_EXECUTOR`。
- `AI_TOOL_EXECUTOR` 是唯一执行入口。每次 provider tool call 固定经过 lookup、schema validation、profile/policy check、target binding、execution context binding、C++ `Execute()`、result normalization 和 logging。
- Atomic capability 只定义一份；Chat 和 Next Action 通过 profile projection 暴露不同子集和不同 target，不复制两套原子操作定义。
- `kisurf_run_script` 是 canonical script wrapper tool；Chat 和 Next Action 共用同一个脚本执行服务、Python SDK facade、operation lowering、atomic operation contract 和 result envelope，只由 profile 绑定 live board 或 hidden attempt。
- `kisurf_get_board_view` 是唯一的 board-image tool；Chat 和 Next Action 共用同一个定义与参数 schema，只由 runtime profile 绑定 live board 或 active hidden attempt。图像作为 typed multimodal tool result 进入 provider messages，不作为默认 context、轮询流或 JSON base64 大包。
- Wrapper capability 只允许三类长期稳定入口：脚本/control-flow、引用型 runtime workflow，以及高频跨任务复用的 stable capability；普通几步组合只能进入 script、recipe、internal helper 或 candidate generator。
- 模型不管理 Next Action hidden session、checkpoint、preview lease 或 accept ownership。Runtime 自动创建 execution context，返回 `execution_id` / `attempt_id`，并只向模型投影必要的只读引用工具，例如 inspect execution。Next Action accept / dismiss 默认由用户 UI/runtime command 触发，不能被当成普通 provider-facing mutation tool。
- Chat profile 下，每个 tool call 独立执行并返回结果；Agent Core、Runtime 和 Tool Executor 不按用户消息组织 Undo 或共享 commit，具体工具保留自身 KiCad 原生行为，显式回撤使用 `kisurf_undo`。
- Next Action profile 下，mutation 进入 hidden attempt / journal；只有 review / gate 通过后 publish preview，Accept 后再 replay / promote 到 live board。
- 决策阶段可按需调用只读的 `kisurf_query_candidates`。它只返回当前语义事件的候选，空列表也是成功。只有模型显式选择本轮最近一次查询返回的索引，才把候选带入隐藏尝试；不选则从空尝试开始。查询不写板、不发布预览，失败后不沿用旧索引。决策和审阅的工具执行记录都只来自 executor，模型正文中同名字段不构成执行证据。
- Tool description、parameter schema 和 failure result 只表达工具能力、参数、约束和事实性结果，不写 retry、retryable、retry hint、correction 或 fallback strategy。
- Tool result 必须由 executor 包装成统一 `AI_TOOL_RESULT_ENVELOPE`。成功、失败、blocked、invalid、conflict、partial、no_change、changed handles、validation facts、diagnostics、execution id / attempt id 都是事实；工具内部不得绕过 envelope 形成第二套模型可见结果协议。
- 上下文主干是 `system prompt + message list + tools projection`。Board state、visual frame、activity timeline、DRC、memory search 等能力通过工具按需获取，作为 tool result 进入 message list；唯一压缩阈值只累计模型输出 token，达到配置 context length 的 80%（未知则 200K/160K）时才优化 message list。工具结果和类型化图像不计入该阈值，也不设置独立预算。
- 不做旧 schema、旧工具名、旧参数快捷写法的兼容层。规范变化时按最新 registry projection 直接替换。

这就是 KiSurf 后续开发需要遵守的边界。
