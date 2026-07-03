#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_semantic_ui.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <functional>

using AI_SEMANTIC_UI_TREE_PROVIDER = std::function<AI_SEMANTIC_UI_TREE()>;

using AI_SEMANTIC_UI_ACTION_INVOKER =
        std::function<AI_SEMANTIC_UI_ACTION_RESULT( const AI_SEMANTIC_UI_ACTION_REQUEST& )>;

class KICOMMON_API AI_WORKSPACE_VIEW_TOOL : public AI_TOOL_BASE
{
public:
    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;
};

class KICOMMON_API AI_SEMANTIC_UI_ACTION_TOOL : public AI_TOOL_BASE
{
public:
    AI_SEMANTIC_UI_ACTION_TOOL() = default;
    AI_SEMANTIC_UI_ACTION_TOOL( AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
                                AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    AI_SEMANTIC_UI_TREE_PROVIDER  m_SemanticUiTreeProvider;
    AI_SEMANTIC_UI_ACTION_INVOKER m_SemanticUiActionInvoker;
};

class KICOMMON_API AI_SEMANTIC_TOOL_CALL_HANDLER : public AI_TOOL_CALL_HANDLER
{
public:
    AI_SEMANTIC_TOOL_CALL_HANDLER() = default;
    AI_SEMANTIC_TOOL_CALL_HANDLER( AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
                                   AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker );

    AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall ) override;

private:
    AI_SEMANTIC_UI_TREE_PROVIDER  m_SemanticUiTreeProvider;
    AI_SEMANTIC_UI_ACTION_INVOKER m_SemanticUiActionInvoker;
};
