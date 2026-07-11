#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_activity_log.h>
#include <kisurf/ai/ai_types.h>

#include <functional>
#include <memory>
#include <set>
#include <vector>

#include <nlohmann/json.hpp>

class AI_TOOL_CALL_HANDLER;
class AI_MEMORY_STORE;
class AI_LOCAL_TEXT_MEMORY_INDEX;
class AI_TOOL_REGISTRY;

enum class AI_AGENT_PROFILE_KIND
{
    Chat,
    NextAction
};

enum class AI_TOOL_EFFECT_CLASS
{
    ReadOnly,
    LiveMutation,
    HiddenMutation,
    RuntimeOnlyPromotion
};

struct KICOMMON_API AI_MODEL_TOOL_PROJECTION
{
    wxString             m_Name;
    wxString             m_Description;
    wxString             m_ParametersSchemaJson;
    wxString             m_ResultSchemaJson;
    AI_TOOL_EFFECT_CLASS m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    wxString             m_UseConstraints;
    wxString             m_CapabilityFlagsJson;
    wxString             m_TargetRequirementsJson;
    wxString             m_PolicyRequirementsJson;
    wxString             m_ObservabilityMetadataJson;
    wxString             m_RuntimeHandlerOpaqueId;
};

struct KICOMMON_API AI_TOOL_EXECUTION_CONTEXT
{
    AI_PROVIDER_REQUEST     m_Request;
    AI_TOOL_CALL_RECORD     m_ToolCall;
    AI_AGENT_PROFILE_KIND   m_Profile = AI_AGENT_PROFILE_KIND::Chat;
    uint64_t                m_ExecutionId = 0;
    const void*             m_ProfileContext = nullptr;
};

struct KICOMMON_API AI_TOOL_EXECUTION_OUTPUT
{
    bool     m_Allowed = true;
    bool     m_Succeeded = false;
    wxString m_Status;
    wxString m_Message;
    wxString m_ErrorCode;
    wxString m_PayloadJson;
    wxString m_ModelVisibleResultJson;
    bool     m_StateChanged = false;
    bool     m_HasAttemptId = false;
    uint64_t m_AttemptId = 0;
};

struct KICOMMON_API AI_TOOL_RESULT_ENVELOPE
{
    wxString             m_ToolName;
    bool                 m_Ok = false;
    wxString             m_Status;
    AI_TOOL_EFFECT_CLASS m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    uint64_t             m_ExecutionId = 0;
    bool                 m_HasAttemptId = false;
    uint64_t             m_AttemptId = 0;
    wxString             m_ErrorCode;
    wxString             m_Message;
    wxString             m_PayloadJson;
    bool                 m_StateChanged = false;
    bool                 m_BoardChanged = false;

    nlohmann::json ToJson() const;
    wxString ToJsonString() const;
};

KICOMMON_API wxString AiToolResultEnvelopeSchemaJson( nlohmann::json aPayloadSchema );
KICOMMON_API wxString AiSummarizeToolCallResultForProviderFailure(
        const AI_TOOL_CALL_RECORD& aToolCall, size_t aMaxChars = 512 );

struct KICOMMON_API AI_EXECUTION_REVERT_RESULT
{
    bool     m_Ok = false;
    wxString m_Status;
    wxString m_ErrorCode;
    wxString m_Message;
    wxString m_PayloadJson;
    bool     m_StateChanged = false;
};

class KICOMMON_API AI_EXECUTION_REVERT_SERVICE
{
public:
    virtual ~AI_EXECUTION_REVERT_SERVICE() = default;

    virtual AI_EXECUTION_REVERT_RESULT RevertExecution( uint64_t aExecutionId ) = 0;
};

class KICOMMON_API AI_TOOL_BASE
{
public:
    virtual ~AI_TOOL_BASE() = default;

    virtual wxString Name() const = 0;
    virtual wxString Description() const = 0;
    virtual wxString ParametersSchemaJson() const = 0;
    virtual wxString ResultSchemaJson() const;
    virtual AI_TOOL_EFFECT_CLASS EffectClass() const = 0;
    virtual wxString UseConstraints() const;
    virtual wxString CapabilityFlagsJson() const;
    virtual wxString TargetRequirementsJson() const;
    virtual wxString PolicyRequirementsJson() const;
    virtual wxString ObservabilityMetadataJson() const;
    virtual bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const;
    virtual bool VisibleToModel( AI_AGENT_PROFILE_KIND aProfile ) const;
    virtual bool AcceptsRawArguments() const;

    virtual AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                              const nlohmann::json& aArguments ) = 0;
};


class KICOMMON_API AI_ATOMIC_OPERATION_TOOL : public AI_TOOL_BASE
{
public:
    using EXECUTION_CALLBACK = std::function<AI_TOOL_EXECUTION_OUTPUT(
            const AI_TOOL_EXECUTION_CONTEXT&, const nlohmann::json& )>;

    AI_ATOMIC_OPERATION_TOOL( AI_TOOL_EFFECT_CLASS aEffectClass,
                              AI_AGENT_PROFILE_KIND aProfile,
                              EXECUTION_CALLBACK aExecutionCallback );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;
    wxString CapabilityFlagsJson() const override;
    wxString TargetRequirementsJson() const override;
    wxString PolicyRequirementsJson() const override;
    wxString ObservabilityMetadataJson() const override;
    bool SupportsProfile( AI_AGENT_PROFILE_KIND aProfile ) const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    AI_TOOL_EFFECT_CLASS  m_EffectClass;
    AI_AGENT_PROFILE_KIND m_Profile;
    EXECUTION_CALLBACK    m_ExecutionCallback;
};


class KICOMMON_API AI_TOOL_EXECUTION_BOUNDARY
{
public:
    virtual ~AI_TOOL_EXECUTION_BOUNDARY() = default;

    virtual bool BeginExecution( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                 const AI_TOOL_BASE& aTool,
                                 wxString& aError ) = 0;
    virtual bool CommitExecution( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                  const AI_TOOL_BASE& aTool,
                                  wxString& aError ) = 0;
    virtual void RollbackExecution( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                    const AI_TOOL_BASE& aTool ) = 0;
};


class KICOMMON_API AI_EXECUTION_INSPECT_TOOL : public AI_TOOL_BASE
{
public:
    explicit AI_EXECUTION_INSPECT_TOOL( const AI_ACTIVITY_LOG& aActivityLog );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    const AI_ACTIVITY_LOG& m_ActivityLog;
};

class KICOMMON_API AI_EXECUTION_REVERT_TOOL : public AI_TOOL_BASE
{
public:
    AI_EXECUTION_REVERT_TOOL( const AI_ACTIVITY_LOG& aActivityLog,
                              AI_EXECUTION_REVERT_SERVICE& aRevertService );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    const AI_ACTIVITY_LOG&       m_ActivityLog;
    AI_EXECUTION_REVERT_SERVICE& m_RevertService;
};


class KICOMMON_API AI_MEMORY_SEARCH_TOOL : public AI_TOOL_BASE
{
public:
    AI_MEMORY_SEARCH_TOOL( AI_MEMORY_STORE* aMemoryStore,
                           AI_LOCAL_TEXT_MEMORY_INDEX* aLocalTextMemoryIndex );

    wxString Name() const override;
    wxString Description() const override;
    wxString ParametersSchemaJson() const override;
    wxString ResultSchemaJson() const override;
    AI_TOOL_EFFECT_CLASS EffectClass() const override;

    AI_TOOL_EXECUTION_OUTPUT Execute( const AI_TOOL_EXECUTION_CONTEXT& aContext,
                                      const nlohmann::json& aArguments ) override;

private:
    AI_MEMORY_STORE*              m_MemoryStore = nullptr;
    AI_LOCAL_TEXT_MEMORY_INDEX*   m_LocalTextMemoryIndex = nullptr;
};


KICOMMON_API void RegisterMemorySearchTool(
        AI_TOOL_REGISTRY& aRegistry,
        AI_MEMORY_STORE* aMemoryStore,
        AI_LOCAL_TEXT_MEMORY_INDEX* aLocalTextMemoryIndex );


class AI_TOOL_REGISTRY
{
public:
    AI_TOOL_REGISTRY() = default;
    AI_TOOL_REGISTRY( const AI_TOOL_REGISTRY& ) = delete;
    AI_TOOL_REGISTRY& operator=( const AI_TOOL_REGISTRY& ) = delete;
    AI_TOOL_REGISTRY( AI_TOOL_REGISTRY&& ) = default;
    AI_TOOL_REGISTRY& operator=( AI_TOOL_REGISTRY&& ) = default;

    KICOMMON_API bool Register( std::unique_ptr<AI_TOOL_BASE> aTool );
    KICOMMON_API AI_TOOL_BASE* Find( const wxString& aName );
    KICOMMON_API const AI_TOOL_BASE* Find( const wxString& aName ) const;
    KICOMMON_API std::vector<AI_MODEL_TOOL_PROJECTION> ProjectTools(
            AI_AGENT_PROFILE_KIND aProfile ) const;
    KICOMMON_API wxString ProjectToolCatalogJson( AI_AGENT_PROFILE_KIND aProfile ) const;

private:
    std::vector<std::unique_ptr<AI_TOOL_BASE>> m_Tools;
};

class KICOMMON_API AI_TOOL_EXECUTOR
{
public:
    AI_TOOL_EXECUTOR( AI_TOOL_REGISTRY& aRegistry,
                      AI_AGENT_PROFILE_KIND aProfile,
                      AI_ACTIVITY_LOG& aActivityLog );

    AI_TOOL_INVOCATION_RESULT HandleToolCall(
            const AI_PROVIDER_REQUEST& aRequest,
            const AI_TOOL_CALL_RECORD& aToolCall,
            const void* aProfileContext = nullptr );
    void SetExecutionBoundary( AI_TOOL_EXECUTION_BOUNDARY* aBoundary );

private:
    void recordToolCallRequest( const AI_PROVIDER_REQUEST& aRequest,
                                const AI_TOOL_CALL_RECORD& aToolCall );
    void recordResult( AI_ACTIVITY_KIND aKind, const AI_TOOL_INVOCATION_RESULT& aResult );

    AI_TOOL_REGISTRY*           m_Registry = nullptr;
    AI_AGENT_PROFILE_KIND       m_Profile = AI_AGENT_PROFILE_KIND::Chat;
    AI_TOOL_EXECUTION_BOUNDARY* m_ExecutionBoundary = nullptr;
    AI_ACTIVITY_LOG&            m_ActivityLog;
    uint64_t                    m_NextExecutionId = 1;
};
