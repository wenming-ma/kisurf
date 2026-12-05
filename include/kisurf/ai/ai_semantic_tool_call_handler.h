#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_semantic_ui.h>
#include <kisurf/ai/ai_tool_execution.h>

#include <functional>

class AI_EXECUTION_SESSION;

using AI_SEMANTIC_UI_TREE_PROVIDER = std::function<AI_SEMANTIC_UI_TREE()>;

using AI_SEMANTIC_UI_ACTION_INVOKER =
        std::function<AI_SEMANTIC_UI_ACTION_RESULT( const AI_SEMANTIC_UI_ACTION_REQUEST& )>;

struct KICOMMON_API AI_BOARD_VIEW_RESULT
{
    static AI_BOARD_VIEW_RESULT FromSnapshot( AI_VISUAL_SNAPSHOT aSnapshot, const wxString& aTarget,
                                               double aCenterX, double aCenterY, double aScale,
                                               size_t aHiddenItems = 0 );

    bool               m_Ok = false;
    wxString           m_ErrorCode;
    wxString           m_Message;
    wxString           m_ResultJson = wxS( "{}" );
    AI_VISUAL_SNAPSHOT m_Visual;
};

class KICOMMON_API AI_BOARD_VIEW_SERVICE
{
public:
    virtual ~AI_BOARD_VIEW_SERVICE() = default;

    virtual AI_BOARD_VIEW_RESULT CaptureBoardView(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_EXECUTION_SESSION* aHiddenSession ) = 0;
};

struct KICOMMON_API AI_BOARD_VIEW_CONTROL_RESULT
{
    bool     m_Ok = false;
    wxString m_ErrorCode;
    wxString m_Message;
    wxString m_ResultJson = wxS( "{}" );
};

class KICOMMON_API AI_BOARD_VIEW_CONTROL_SERVICE
{
public:
    virtual ~AI_BOARD_VIEW_CONTROL_SERVICE() = default;

    virtual AI_BOARD_VIEW_CONTROL_RESULT SetLayerVisibility(
            const wxString& aArgumentsJson ) = 0;
    virtual AI_BOARD_VIEW_CONTROL_RESULT NavigateBoardView(
            const AI_PROVIDER_REQUEST& aRequest,
            const wxString& aArgumentsJson ) = 0;
};

using AI_BOARD_VIEW_SESSION_RESOLVER = std::function<const AI_EXECUTION_SESSION*( const AI_TOOL_EXECUTION_CONTEXT& )>;

class KICOMMON_API AI_BOARD_VIEW_TOOL : public AI_TOOL_BASE
{
public:
    using LIVE_CAPTURE = std::function<AI_BOARD_VIEW_RESULT()>;
    explicit AI_BOARD_VIEW_TOOL( LIVE_CAPTURE aCapture );
    explicit AI_BOARD_VIEW_TOOL( AI_BOARD_VIEW_SERVICE*         aService = nullptr,
                                 AI_BOARD_VIEW_SESSION_RESOLVER aSessionResolver = {} );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    nlohmann::json ResultPayloadSchema() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    std::function<AI_BOARD_VIEW_RESULT( const AI_TOOL_EXECUTION_CONTEXT& )> m_Capture;
};

class KICOMMON_API AI_BOARD_LAYER_VISIBILITY_TOOL : public AI_TOOL_BASE
{
public:
    explicit AI_BOARD_LAYER_VISIBILITY_TOOL(
            AI_BOARD_VIEW_CONTROL_SERVICE* aService = nullptr );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    nlohmann::json ResultPayloadSchema() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute(
            const AI_TOOL_EXECUTION_CONTEXT& aContext,
            const nlohmann::json& aArguments ) override;

private:
    AI_BOARD_VIEW_CONTROL_SERVICE* m_Service = nullptr;
};

class KICOMMON_API AI_BOARD_VIEWPORT_NAVIGATION_TOOL : public AI_TOOL_BASE
{
public:
    explicit AI_BOARD_VIEWPORT_NAVIGATION_TOOL(
            AI_BOARD_VIEW_CONTROL_SERVICE* aService = nullptr );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    nlohmann::json ResultPayloadSchema() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute(
            const AI_TOOL_EXECUTION_CONTEXT& aContext,
            const nlohmann::json& aArguments ) override;

private:
    AI_BOARD_VIEW_CONTROL_SERVICE* m_Service = nullptr;
};

class KICOMMON_API AI_SEMANTIC_UI_ACTION_TOOL : public AI_TOOL_BASE
{
public:
    using RUN_ON_UI_THREAD = std::function<bool( std::function<void()> )>;
    AI_SEMANTIC_UI_ACTION_TOOL() = default;
    AI_SEMANTIC_UI_ACTION_TOOL( AI_SEMANTIC_UI_TREE_PROVIDER aSemanticUiTreeProvider,
                                AI_SEMANTIC_UI_ACTION_INVOKER aSemanticUiActionInvoker,
                                RUN_ON_UI_THREAD aRunOnUiThread = {} );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    nlohmann::json ResultPayloadSchema() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    RUN_ON_UI_THREAD              m_RunOnUiThread;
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
