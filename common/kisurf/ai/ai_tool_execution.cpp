#include <kisurf/ai/ai_tool_execution.h>

#include <kisurf/ai/ai_local_text_memory.h>
#include <kisurf/ai/ai_memory_store.h>
#include <kisurf/ai/ai_runtime.h>
#include <kisurf/ai/ai_script_tool_contract.h>
#include <remote_provider_utils.h>

#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace
{
std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


const char* effectClassName( AI_TOOL_EFFECT_CLASS aEffectClass )
{
    switch( aEffectClass )
    {
    case AI_TOOL_EFFECT_CLASS::ReadOnly: return "read_only";
    case AI_TOOL_EFFECT_CLASS::LiveMutation: return "live_mutation";
    case AI_TOOL_EFFECT_CLASS::HiddenMutation: return "hidden_mutation";
    case AI_TOOL_EFFECT_CLASS::RuntimeOnlyPromotion: return "runtime_only_promotion";
    }

    return "unknown";
}


wxString boundedText( wxString aText, size_t aMaxChars )
{
    if( aMaxChars == 0 || static_cast<size_t>( aText.length() ) <= aMaxChars )
        return aText;

    if( aMaxChars <= 3 )
        return aText.Left( aMaxChars );

    return aText.Left( aMaxChars - 3 ) + wxS( "..." );
}


wxString jsonValueForSummary( const nlohmann::json& aValue, size_t aMaxChars )
{
    if( aValue.is_string() )
        return boundedText( fromUtf8String( aValue.get<std::string>() ), aMaxChars );

    if( aValue.is_boolean() )
        return aValue.get<bool>() ? wxS( "true" ) : wxS( "false" );

    if( aValue.is_number_integer() || aValue.is_number_unsigned()
        || aValue.is_number_float() )
    {
        return fromUtf8String( aValue.dump() );
    }

    if( aValue.is_null() )
        return wxS( "null" );

    return boundedText( fromUtf8String( aValue.dump() ), aMaxChars );
}


void appendSummaryField( std::vector<wxString>& aParts,
                         const nlohmann::json& aObject,
                         const char* aKey,
                         size_t aMaxValueChars = 120 )
{
    if( !aObject.is_object() || !aObject.contains( aKey ) )
        return;

    const nlohmann::json& value = aObject[aKey];

    if( value.is_null() )
        return;

    aParts.push_back( fromUtf8String( aKey ) + wxS( "=" )
                      + jsonValueForSummary( value, aMaxValueChars ) );
}


wxString joinSummaryParts( const std::vector<wxString>& aParts )
{
    wxString text;

    for( const wxString& part : aParts )
    {
        if( !text.IsEmpty() )
            text += wxS( "; " );

        text += part;
    }

    return text;
}


nlohmann::json diagnosticsJson( bool aOk, const wxString& aStatus,
                                 const wxString& aErrorCode,
                                const wxString& aMessage )
{
    nlohmann::json diagnostics = nlohmann::json::array();

    if( aOk && aErrorCode.IsEmpty() )
        return diagnostics;

    diagnostics.push_back(
            { { "code", aErrorCode.IsEmpty() ? toUtf8String( aStatus )
                                             : toUtf8String( aErrorCode ) },
              { "message", toUtf8String( aMessage ) } } );
    return diagnostics;
}


nlohmann::json detailsJson( bool aOk, const nlohmann::json& aPayload )
{
    nlohmann::json details = nlohmann::json::object();

    if( aOk || !aPayload.is_object() )
        return details;

    if( aPayload.contains( "details" ) && aPayload["details"].is_object() )
        return aPayload["details"];

    static const std::vector<const char*> detailKeys = {
        "invalid_field", "invalid_fields", "missing_field", "missing_fields",
        "blocked_reason", "conflict", "warnings", "validation",
        "affected_handles", "created", "modified", "removed"
    };

    for( const char* key : detailKeys )
    {
        if( aPayload.contains( key ) )
            details[key] = aPayload[key];
    }

    return details;
}


nlohmann::json envelopeResultSchemaJson( nlohmann::json aPayloadSchema )
{
    if( !aPayloadSchema.is_object() )
        aPayloadSchema = { { "type", "object" } };

    return {
        { "type", "object" },
        { "required",
          nlohmann::json::array( { "tool", "ok", "status", "effect",
                                   "execution_id", "error_code", "message",
                                   "details", "diagnostics", "state_changed",
                                   "board_changed", "payload" } ) },
        { "properties",
          { { "tool", { { "type", "string" } } },
            { "ok", { { "type", "boolean" } } },
            { "status",
              { { "type", "string" },
                { "enum",
                  nlohmann::json::array( { "success", "no_change",
                                            "partial", "blocked",
                                            "invalid", "conflict",
                                            "failed" } ) } } },
            { "effect",
              { { "type", "string" },
                { "enum",
                  nlohmann::json::array( { "read_only", "live_mutation",
                                            "hidden_mutation",
                                            "runtime_only_promotion",
                                            "no_state_change" } ) } } },
            { "execution_id", { { "type", "integer" } } },
            { "attempt_id", {} },
            { "blocking_state", { { "type", "string" } } },
            { "error_code", { { "type", "string" } } },
            { "message", { { "type", "string" } } },
            { "details", { { "type", "object" } } },
            { "diagnostics", { { "type", "array" } } },
            { "state_changed", { { "type", "boolean" } } },
            { "board_changed", { { "type", "boolean" } } },
            { "payload", std::move( aPayloadSchema ) } } }
    };
}


std::string blockingStateText( bool aOk, const wxString& aErrorCode )
{
    if( aOk )
        return "none";

    return aErrorCode.IsEmpty() ? std::string( "failed" )
                                : toUtf8String( aErrorCode );
}


std::string jsonPointerFieldPath( std::string aPointer )
{
    if( aPointer.empty() || aPointer[0] != '/' )
        return aPointer;

    std::string path;
    std::string segment;

    auto flushSegment =
            [&]()
            {
                if( path.empty() )
                    path = segment;
                else
                    path += "." + segment;

                segment.clear();
            };

    for( size_t ii = 1; ii < aPointer.size(); ++ii )
    {
        const char ch = aPointer[ii];

        if( ch == '/' )
        {
            flushSegment();
            continue;
        }

        if( ch == '~' && ii + 1 < aPointer.size() )
        {
            const char next = aPointer[ii + 1];

            if( next == '0' )
            {
                segment += '~';
                ++ii;
                continue;
            }

            if( next == '1' )
            {
                segment += '/';
                ++ii;
                continue;
            }
        }

        segment += ch;
    }

    if( !segment.empty() || path.empty() )
        flushSegment();

    return path;
}


std::string trimLeadingSpaces( std::string aText )
{
    while( !aText.empty() && aText.front() == ' ' )
        aText.erase( aText.begin() );

    return aText;
}


std::string extractQuotedValueAfter( const std::string& aText,
                                     const std::string& aNeedle )
{
    const size_t start = aText.find( aNeedle );

    if( start == std::string::npos )
        return std::string();

    const size_t valueStart = start + aNeedle.size();
    const size_t valueEnd = aText.find( '\'', valueStart );

    if( valueEnd == std::string::npos || valueEnd <= valueStart )
        return std::string();

    return aText.substr( valueStart, valueEnd - valueStart );
}


wxString schemaValidationFailurePayloadJson( const wxString& aValidationMessage )
{
    nlohmann::json payload = {
        { "status", "invalid_arguments" },
        { "schema_error", toUtf8String( aValidationMessage ) }
    };

    std::string message = toUtf8String( aValidationMessage );
    const size_t colon = message.find( ':' );

    if( colon != std::string::npos )
    {
        const std::string pointer = message.substr( 0, colon );
        const std::string errorText = trimLeadingSpaces( message.substr( colon + 1 ) );

        payload["schema_pointer"] = pointer;
        payload["schema_error"] = errorText;

        const std::string fieldPath = jsonPointerFieldPath( pointer );

        if( !fieldPath.empty() )
            payload["invalid_field"] = fieldPath;
    }

    const std::string missingField =
            extractQuotedValueAfter( message, "required property '" );

    if( !missingField.empty() )
        payload["missing_field"] = missingField;

    const std::string text = payload.dump();
    return wxString::FromUTF8( text.c_str() );
}


wxString normalizedModelStatus( bool aOk, const wxString& aStatus,
                                const wxString& aErrorCode )
{
    const wxString status = aStatus.Lower();

    if( status == wxS( "success" ) || status == wxS( "no_change" )
        || status == wxS( "partial" ) || status == wxS( "blocked" )
        || status == wxS( "invalid" ) || status == wxS( "conflict" ) )
    {
        return status;
    }

    if( status == wxS( "no_state_change" ) )
        return wxS( "no_change" );

    if( aOk )
        return wxS( "success" );

    const wxString errorCode = aErrorCode.Lower();

    if( errorCode == wxS( "invalid_arguments" )
        || errorCode == wxS( "tool_schema_invalid" )
        || errorCode == wxS( "invalid_json" )
        || errorCode == wxS( "unknown_tool" )
        || errorCode.Contains( wxS( "invalid" ) ) )
    {
        return wxS( "invalid" );
    }

    if( errorCode.Contains( wxS( "busy" ) )
        || errorCode.Contains( wxS( "blocked" ) )
        || errorCode.Contains( wxS( "denied" ) )
        || errorCode.Contains( wxS( "disabled" ) )
        || errorCode.Contains( wxS( "unavailable" ) )
        || errorCode.Contains( wxS( "not_allowed" ) ) )
    {
        return wxS( "blocked" );
    }

    if( errorCode.Contains( wxS( "mismatch" ) )
        || errorCode.Contains( wxS( "conflict" ) )
        || errorCode.Contains( wxS( "stale" ) )
        || errorCode.Contains( wxS( "not_found" ) )
        || errorCode.Contains( wxS( "not_revertible" ) )
        || errorCode.Contains( wxS( "not_at_undo_top" ) ) )
    {
        return wxS( "conflict" );
    }

    return wxS( "failed" );
}

} // namespace


wxString AiToolResultEnvelopeSchemaJson( nlohmann::json aPayloadSchema )
{
    const std::string text =
            envelopeResultSchemaJson( std::move( aPayloadSchema ) ).dump();
    return wxString::FromUTF8( text.c_str() );
}


nlohmann::json AI_TOOL_RESULT_ENVELOPE::ToJson() const
{
    nlohmann::json payload = nlohmann::json::object();

    if( !m_PayloadJson.IsEmpty() )
    {
        payload = nlohmann::json::parse( toUtf8String( m_PayloadJson ), nullptr, false );

        if( payload.is_discarded() )
            payload = { { "text", toUtf8String( m_PayloadJson ) } };
    }

    nlohmann::json attemptId = nullptr;

    if( m_HasAttemptId )
        attemptId = m_AttemptId;

    const bool mutationNoStateChange =
            !m_StateChanged && m_EffectClass != AI_TOOL_EFFECT_CLASS::ReadOnly;
    const char* effect =
            !m_StateChanged && ( !m_Ok || mutationNoStateChange )
                    ? "no_state_change"
                    : effectClassName( m_EffectClass );
    wxString status = normalizedModelStatus( m_Ok, m_Status, m_ErrorCode );

    if( m_Ok && mutationNoStateChange && status == wxS( "success" ) )
        status = wxS( "no_change" );

    nlohmann::json details = detailsJson( m_Ok, payload );

    return {
        { "tool", toUtf8String( m_ToolName ) },
        { "ok", m_Ok },
        { "status", toUtf8String( status ) },
        { "effect", effect },
        { "execution_id", m_ExecutionId },
        { "attempt_id", std::move( attemptId ) },
        { "blocking_state", blockingStateText( m_Ok, m_ErrorCode ) },
        { "error_code", toUtf8String( m_ErrorCode ) },
        { "message", toUtf8String( m_Message ) },
        { "details", std::move( details ) },
        { "diagnostics", diagnosticsJson( m_Ok, status, m_ErrorCode, m_Message ) },
        { "state_changed", m_StateChanged },
        { "board_changed", m_BoardChanged },
        { "payload", std::move( payload ) }
    };
}


wxString AI_TOOL_RESULT_ENVELOPE::ToJsonString() const
{
    const std::string text = ToJson().dump();
    return wxString::FromUTF8( text.c_str() );
}


wxString AiSummarizeToolCallResultForProviderFailure(
        const AI_TOOL_CALL_RECORD& aToolCall, size_t aMaxChars )
{
    std::vector<wxString> parts;
    parts.push_back( wxS( "tool=" ) + aToolCall.m_ToolName );
    parts.push_back( wxS( "allowed=" )
                     + wxString( aToolCall.m_Allowed ? wxS( "true" )
                                                      : wxS( "false" ) ) );
    parts.push_back( wxS( "executed=" )
                     + wxString( aToolCall.m_Executed ? wxS( "true" )
                                                       : wxS( "false" ) ) );

    nlohmann::json result = nlohmann::json::parse(
            toUtf8String( aToolCall.m_ResultJson ), nullptr, false );

    if( result.is_object() )
    {
        static const std::vector<const char*> topLevelKeys = {
            "ok", "status", "effect", "execution_id", "attempt_id",
            "error_code", "message", "state_changed", "board_changed",
            "board_mutated"
        };

        for( const char* key : topLevelKeys )
            appendSummaryField( parts, result, key );

        if( result.contains( "payload" ) && result["payload"].is_object() )
        {
            const nlohmann::json& payload = result["payload"];

            static const std::vector<const char*> payloadKeys = {
                "status", "effect", "execution_id", "attempt_id",
                "error_code", "message", "state_changed", "board_changed",
                "board_mutated", "created_handles", "affected_handles",
                "created", "modified", "deleted", "operation_count"
            };

            for( const char* key : payloadKeys )
                appendSummaryField( parts, payload, key );
        }
        else if( result.contains( "payload" ) )
        {
            appendSummaryField( parts, result, "payload" );
        }
    }
    else if( !aToolCall.m_ResultJson.IsEmpty() )
    {
        parts.push_back( wxS( "result=" )
                         + boundedText( aToolCall.m_ResultJson, 160 ) );
    }

    if( !aToolCall.m_ErrorCode.IsEmpty() )
        parts.push_back( wxS( "error_code=" ) + aToolCall.m_ErrorCode );

    if( !aToolCall.m_Message.IsEmpty() )
        parts.push_back( wxS( "tool_message=" )
                         + boundedText( aToolCall.m_Message, 160 ) );

    return boundedText( joinSummaryParts( parts ), aMaxChars );
}


namespace
{


wxString modelVisibleEnvelopeJson( const wxString& aToolName,
                                    const wxString& aStatus,
                                    bool aOk,
                                   AI_TOOL_EFFECT_CLASS aEffectClass,
                                   uint64_t aExecutionId,
                                   const wxString& aMessage,
                                   const wxString& aErrorCode,
                                   const wxString& aPayloadJson,
                                   bool aStateChanged,
                                   bool aHasAttemptId = false,
                                   uint64_t aAttemptId = 0 )
{
    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aToolName;
    envelope.m_Ok = aOk;
    envelope.m_Status = aStatus;
    envelope.m_EffectClass = aEffectClass;
    envelope.m_ExecutionId = aExecutionId;
    envelope.m_HasAttemptId = aHasAttemptId;
    envelope.m_AttemptId = aAttemptId;
    envelope.m_Message = aMessage;
    envelope.m_ErrorCode = aErrorCode;
    envelope.m_PayloadJson = aPayloadJson;
    envelope.m_StateChanged = aStateChanged;
    envelope.m_BoardChanged =
            aStateChanged
            && ( aEffectClass == AI_TOOL_EFFECT_CLASS::LiveMutation
                 || aEffectClass
                            == AI_TOOL_EFFECT_CLASS::RuntimeOnlyPromotion );
    return envelope.ToJsonString();
}


wxString noStateChangeFailureEnvelopeJson( const wxString& aToolName,
                                           const wxString& aStatus,
                                           const wxString& aErrorCode,
                                           const wxString& aMessage,
                                           uint64_t aExecutionId = 0,
                                           const wxString& aPayloadJson = wxString() )
{
    AI_TOOL_RESULT_ENVELOPE envelope;
    envelope.m_ToolName = aToolName;
    envelope.m_Ok = false;
    envelope.m_Status = aStatus;
    envelope.m_EffectClass = AI_TOOL_EFFECT_CLASS::ReadOnly;
    envelope.m_ExecutionId = aExecutionId;
    envelope.m_ErrorCode = aErrorCode;
    envelope.m_Message = aMessage;
    envelope.m_PayloadJson = aPayloadJson;
    return envelope.ToJsonString();
}


nlohmann::json validToolNamesJson( const AI_TOOL_REGISTRY& aRegistry,
                                   AI_AGENT_PROFILE_KIND aProfile )
{
    nlohmann::json names = nlohmann::json::array();

    for( const AI_MODEL_TOOL_PROJECTION& projection :
         aRegistry.ProjectTools( aProfile ) )
    {
        names.push_back( toUtf8String( projection.m_Name ) );
    }

    return names;
}


nlohmann::json toolParameterSchemaPayload( const AI_TOOL_BASE& aTool )
{
    nlohmann::json schema = nlohmann::json::parse(
            toUtf8String( aTool.ParametersSchemaJson() ), nullptr, false );

    if( schema.is_discarded() )
        return nlohmann::json::object();

    return schema;
}


uint64_t nextExecutionIdFromActivityLog( const AI_ACTIVITY_LOG& aActivityLog )
{
    uint64_t maxExecutionId = 0;

    for( const AI_ACTIVITY_RECORD& record : aActivityLog.Records() )
    {
        if( record.m_Kind != AI_ACTIVITY_KIND::ToolResult )
            continue;

        nlohmann::json parsed =
                nlohmann::json::parse( toUtf8String( record.m_ResultJson ), nullptr,
                                       false );

        if( parsed.is_discarded() || !parsed.is_object() )
            continue;

        const uint64_t executionId =
                parsed.value( "execution_id", static_cast<uint64_t>( 0 ) );
        maxExecutionId = std::max( maxExecutionId, executionId );
    }

    if( maxExecutionId == std::numeric_limits<uint64_t>::max() )
        return maxExecutionId;

    return maxExecutionId + 1;
}


bool validateToolArguments( const AI_TOOL_BASE& aTool,
                            const nlohmann::json& aArguments,
                            wxString& aErrorCode,
                            wxString& aMessage )
{
    if( aTool.AcceptsRawArguments() )
        return true;

    const wxString schemaText = aTool.ParametersSchemaJson();

    if( schemaText.IsEmpty() )
        return true;

    nlohmann::json schema =
            nlohmann::json::parse( toUtf8String( schemaText ), nullptr, false );

    if( schema.is_discarded() || !schema.is_object() )
    {
        aErrorCode = wxS( "tool_schema_invalid" );
        aMessage = wxS( "Tool parameter schema is not a JSON object." );
        return false;
    }

    try
    {
        nlohmann::json_schema::json_validator validator;
        validator.set_root_schema( schema );

        COLLECTING_JSON_ERROR_HANDLER errorHandler;
        validator.validate( aArguments, errorHandler );

        if( errorHandler.HasErrors() )
        {
            aErrorCode = wxS( "invalid_arguments" );
            aMessage = errorHandler.FirstError();
            return false;
        }
    }
    catch( const std::exception& e )
    {
        aErrorCode = wxS( "tool_schema_invalid" );
        aMessage = wxString::Format(
                wxS( "Tool parameter schema validation failed: %s" ),
                wxString::FromUTF8( e.what() ) );
        return false;
    }

    return true;
}


} // namespace


wxString AI_TOOL_BASE::ResultSchemaJson() const
{
    return wxString();
}


wxString AI_TOOL_BASE::UseConstraints() const
{
    return wxString();
}


wxString AI_TOOL_BASE::CapabilityFlagsJson() const
{
    return wxString();
}


wxString AI_TOOL_BASE::TargetRequirementsJson() const
{
    return wxString();
}


wxString AI_TOOL_BASE::PolicyRequirementsJson() const
{
    return wxString();
}


wxString AI_TOOL_BASE::ObservabilityMetadataJson() const
{
    return wxString();
}


bool AI_TOOL_BASE::SupportsProfile( AI_AGENT_PROFILE_KIND ) const
{
    return true;
}


bool AI_TOOL_BASE::VisibleToModel( AI_AGENT_PROFILE_KIND aProfile ) const
{
    return SupportsProfile( aProfile );
}


bool AI_TOOL_BASE::AcceptsRawArguments() const
{
    return false;
}


AI_ATOMIC_OPERATION_TOOL::AI_ATOMIC_OPERATION_TOOL(
        AI_TOOL_EFFECT_CLASS aEffectClass,
        AI_AGENT_PROFILE_KIND aProfile,
        EXECUTION_CALLBACK aExecutionCallback ) :
        m_EffectClass( aEffectClass ),
        m_Profile( aProfile ),
        m_ExecutionCallback( std::move( aExecutionCallback ) )
{
}


wxString AI_ATOMIC_OPERATION_TOOL::Name() const
{
    return wxS( "kisurf_run_atomic_operation" );
}


wxString AI_ATOMIC_OPERATION_TOOL::Description() const
{
    return wxS( "Run one typed atomic operation against the active PCB "
                "execution target." );
}


wxString AI_ATOMIC_OPERATION_TOOL::ParametersSchemaJson() const
{
    const std::string schema = KISURF_AI_SCRIPT_TOOL_CONTRACT::
            AtomicOperationParametersJson().dump();
    return wxString::FromUTF8( schema.c_str() );
}


wxString AI_ATOMIC_OPERATION_TOOL::ResultSchemaJson() const
{
    return AiToolResultEnvelopeSchemaJson(
            { { "type", "object" }, { "additionalProperties", true } } );
}


AI_TOOL_EFFECT_CLASS AI_ATOMIC_OPERATION_TOOL::EffectClass() const
{
    return m_EffectClass;
}


wxString AI_ATOMIC_OPERATION_TOOL::CapabilityFlagsJson() const
{
    return wxS( R"({"capability_kind":"atomic","namespace":"atomic",)"
                R"("role":"edit_apply","raw_board_access":false,)"
                R"("direct_publish":false})" );
}


wxString AI_ATOMIC_OPERATION_TOOL::TargetRequirementsJson() const
{
    if( m_Profile == AI_AGENT_PROFILE_KIND::Chat )
    {
        return wxS( R"({"editor":"pcb","target":"current_board",)"
                    R"("current_board_implicit":true,)"
                    R"("requires_current_board_apply_adapter":true})" );
    }

    return wxS( R"({"editor":"pcb","target":"active_hidden_attempt",)"
                R"("requires_attempt_context":true})" );
}


wxString AI_ATOMIC_OPERATION_TOOL::PolicyRequirementsJson() const
{
    if( m_EffectClass == AI_TOOL_EFFECT_CLASS::LiveMutation )
    {
        return wxS( R"({"mutation_target":"current_board",)"
                    R"("undo_policy":"one_undo_commit_per_tool_execution"})" );
    }

    return wxS( R"({"mutation_target":"hidden_attempt",)"
                R"("publish_allowed":false})" );
}


wxString AI_ATOMIC_OPERATION_TOOL::ObservabilityMetadataJson() const
{
    const nlohmann::json metadata = {
        { "trace_kind", "tool_execution" },
        { "records_execution_id", true },
        { "records_tool_call", true },
        { "records_result_envelope", true },
        { "records_board_changed",
          m_EffectClass == AI_TOOL_EFFECT_CLASS::LiveMutation },
        { "source", "kisurf_run_atomic_operation" }
    };

    return fromUtf8String( metadata.dump() );
}


bool AI_ATOMIC_OPERATION_TOOL::SupportsProfile(
        AI_AGENT_PROFILE_KIND aProfile ) const
{
    return aProfile == m_Profile;
}


AI_TOOL_EXECUTION_OUTPUT AI_ATOMIC_OPERATION_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    return m_ExecutionCallback( aContext, aArguments );
}


AI_EXECUTION_INSPECT_TOOL::AI_EXECUTION_INSPECT_TOOL(
        const AI_ACTIVITY_LOG& aActivityLog ) :
        m_ActivityLog( aActivityLog )
{
}


wxString AI_EXECUTION_INSPECT_TOOL::Name() const
{
    return wxS( "kisurf_inspect_execution" );
}


wxString AI_EXECUTION_INSPECT_TOOL::Description() const
{
    return wxS( "Inspect a previous AI tool execution by execution_id." );
}


wxString AI_EXECUTION_INSPECT_TOOL::ParametersSchemaJson() const
{
    nlohmann::json schema = {
        { "type", "object" },
        { "properties",
          { { "execution_id",
              { { "type", "integer" },
                { "minimum", 1 },
                { "description",
                  "The execution_id returned by a prior tool result envelope." } } } } },
        { "required", nlohmann::json::array( { "execution_id" } ) },
        { "additionalProperties", false }
    };

    return wxString::FromUTF8( schema.dump().c_str() );
}


wxString AI_EXECUTION_INSPECT_TOOL::ResultSchemaJson() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "inspected_execution",
              { { "type", "object" },
                { "description",
                  "Recorded tool-call facts for the requested execution_id." } } } } }
    };

    return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
}


AI_TOOL_EFFECT_CLASS AI_EXECUTION_INSPECT_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::ReadOnly;
}


AI_TOOL_EXECUTION_OUTPUT AI_EXECUTION_INSPECT_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    (void) aContext;

    const uint64_t targetExecutionId =
            aArguments.value( "execution_id", static_cast<uint64_t>( 0 ) );
    const std::vector<AI_ACTIVITY_RECORD> records = m_ActivityLog.Records();

    const AI_ACTIVITY_RECORD* resultRecord = nullptr;
    nlohmann::json resultEnvelope;

    for( const AI_ACTIVITY_RECORD& record : records )
    {
        if( record.m_Kind != AI_ACTIVITY_KIND::ToolResult )
            continue;

        nlohmann::json parsed =
                nlohmann::json::parse( toUtf8String( record.m_ResultJson ), nullptr,
                                       false );

        if( parsed.is_discarded() || !parsed.is_object() )
            continue;

        if( parsed.value( "execution_id", static_cast<uint64_t>( 0 ) )
            != targetExecutionId )
        {
            continue;
        }

        resultRecord = &record;
        resultEnvelope = std::move( parsed );
        break;
    }

    if( !resultRecord )
    {
        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "failed" );
        output.m_ErrorCode = wxS( "execution_not_found" );
        output.m_Message = wxS( "No recorded tool result has this execution_id." );
        return output;
    }

    const AI_ACTIVITY_RECORD* requestRecord = nullptr;

    for( const AI_ACTIVITY_RECORD& record : records )
    {
        if( record.m_Kind != AI_ACTIVITY_KIND::ModelToolRequest )
            continue;

        if( record.m_Sequence > resultRecord->m_Sequence )
            break;

        if( record.m_RequestId == resultRecord->m_RequestId
            && record.m_ToolCallId == resultRecord->m_ToolCallId
            && record.m_ActionName == resultRecord->m_ActionName )
        {
            requestRecord = &record;
        }
    }

    nlohmann::json arguments = nlohmann::json::object();
    wxString argumentsRaw;

    if( requestRecord && !requestRecord->m_ArgumentsJson.IsEmpty() )
    {
        argumentsRaw = requestRecord->m_ArgumentsJson;
        arguments = nlohmann::json::parse( toUtf8String( argumentsRaw ), nullptr,
                                           false );

        if( arguments.is_discarded() )
            arguments = nlohmann::json::object();
    }

    nlohmann::json inspected = {
        { "execution_id", targetExecutionId },
        { "sequence", resultRecord->m_Sequence },
        { "request_id", resultRecord->m_RequestId },
        { "tool_call_id", toUtf8String( resultRecord->m_ToolCallId ) },
        { "tool", toUtf8String( resultRecord->m_ActionName ) },
        { "arguments", std::move( arguments ) },
        { "arguments_raw", toUtf8String( argumentsRaw ) },
        { "allowed", resultRecord->m_Allowed },
        { "executed", resultRecord->m_Executed },
        { "error_code", toUtf8String( resultRecord->m_ErrorCode ) },
        { "message", toUtf8String( resultRecord->m_Message ) },
        { "result", std::move( resultEnvelope ) }
    };

    if( requestRecord )
        inspected["request_sequence"] = requestRecord->m_Sequence;

    nlohmann::json payload = {
        { "inspected_execution", std::move( inspected ) }
    };

    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_Allowed = true;
    output.m_Succeeded = true;
    output.m_Status = wxS( "execution_inspected" );
    output.m_Message = wxS( "Execution record found." );
    output.m_PayloadJson = wxString::FromUTF8( payload.dump().c_str() );
    output.m_StateChanged = false;
    return output;
}


AI_EXECUTION_REVERT_TOOL::AI_EXECUTION_REVERT_TOOL(
        const AI_ACTIVITY_LOG& aActivityLog,
        AI_EXECUTION_REVERT_SERVICE& aRevertService ) :
        m_ActivityLog( aActivityLog ),
        m_RevertService( aRevertService )
{
}


wxString AI_EXECUTION_REVERT_TOOL::Name() const
{
    return wxS( "kisurf_revert_execution" );
}


wxString AI_EXECUTION_REVERT_TOOL::Description() const
{
    return wxS( "Revert a prior successful live-board AI execution by execution_id." );
}


wxString AI_EXECUTION_REVERT_TOOL::ParametersSchemaJson() const
{
    nlohmann::json schema = {
        { "type", "object" },
        { "properties",
          { { "execution_id",
              { { "type", "integer" },
                { "minimum", 1 },
                { "description",
                  "The execution_id returned by the live-board tool execution to revert." } } } } },
        { "required", nlohmann::json::array( { "execution_id" } ) },
        { "additionalProperties", false }
    };

    return wxString::FromUTF8( schema.dump().c_str() );
}


wxString AI_EXECUTION_REVERT_TOOL::ResultSchemaJson() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "reverted_execution_id",
              { { "type", "integer" },
                { "description", "The execution_id requested for revert." } } },
            { "service_result",
              { { "type", "object" },
                { "description",
                  "Runtime-specific facts returned by the editor revert service." } } } } }
    };

    return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
}


AI_TOOL_EFFECT_CLASS AI_EXECUTION_REVERT_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::RuntimeOnlyPromotion;
}


AI_TOOL_EXECUTION_OUTPUT AI_EXECUTION_REVERT_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    wxUnusedVar( aContext );

    const uint64_t targetExecutionId =
            aArguments.value( "execution_id", static_cast<uint64_t>( 0 ) );

    const std::vector<AI_ACTIVITY_RECORD> records = m_ActivityLog.Records();
    nlohmann::json targetEnvelope;
    bool found = false;

    for( const AI_ACTIVITY_RECORD& record : records )
    {
        if( record.m_Kind != AI_ACTIVITY_KIND::ToolResult )
            continue;

        nlohmann::json parsed =
                nlohmann::json::parse( toUtf8String( record.m_ResultJson ), nullptr,
                                       false );

        if( parsed.is_discarded() || !parsed.is_object() )
            continue;

        if( parsed.value( "execution_id", static_cast<uint64_t>( 0 ) )
            != targetExecutionId )
        {
            continue;
        }

        targetEnvelope = std::move( parsed );
        found = true;
        break;
    }

    if( !found )
    {
        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "failed" );
        output.m_ErrorCode = wxS( "execution_not_found" );
        output.m_Message = wxS( "No recorded tool result has this execution_id." );
        return output;
    }

    const bool wasOk = targetEnvelope.value( "ok", false );
    const bool stateChanged = targetEnvelope.value( "state_changed", false );
    const std::string effect = targetEnvelope.value( "effect", std::string() );

    if( !wasOk || !stateChanged || effect != "live_mutation" )
    {
        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "failed" );
        output.m_ErrorCode = wxS( "execution_not_revertible" );
        output.m_Message =
                wxS( "Only successful state-changing live-board executions are revertible." );
        return output;
    }

    AI_EXECUTION_REVERT_RESULT serviceResult =
            m_RevertService.RevertExecution( targetExecutionId );

    nlohmann::json servicePayload =
            nlohmann::json::parse( toUtf8String( serviceResult.m_PayloadJson ),
                                   nullptr, false );

    if( servicePayload.is_discarded() )
    {
        servicePayload = serviceResult.m_PayloadJson.IsEmpty()
                                 ? nlohmann::json::object()
                                 : nlohmann::json{
                                           { "text",
                                             toUtf8String( serviceResult.m_PayloadJson ) } };
    }

    nlohmann::json payload = {
        { "reverted_execution_id", targetExecutionId },
        { "service_result", std::move( servicePayload ) }
    };

    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_Allowed = serviceResult.m_Ok;
    output.m_Succeeded = serviceResult.m_Ok;
    output.m_Status = serviceResult.m_Status.IsEmpty()
                              ? ( serviceResult.m_Ok ? wxString( wxS( "reverted" ) )
                                                     : wxString( wxS( "failed" ) ) )
                              : serviceResult.m_Status;
    output.m_ErrorCode = serviceResult.m_ErrorCode;
    output.m_Message = serviceResult.m_Message;
    output.m_PayloadJson = wxString::FromUTF8( payload.dump().c_str() );
    output.m_StateChanged = serviceResult.m_Ok && serviceResult.m_StateChanged;
    return output;
}


AI_MEMORY_SEARCH_TOOL::AI_MEMORY_SEARCH_TOOL(
        AI_MEMORY_STORE* aMemoryStore,
        AI_LOCAL_TEXT_MEMORY_INDEX* aLocalTextMemoryIndex ) :
        m_MemoryStore( aMemoryStore ),
        m_LocalTextMemoryIndex( aLocalTextMemoryIndex )
{
}


wxString AI_MEMORY_SEARCH_TOOL::Name() const
{
    return wxS( "kisurf_search_memory" );
}


wxString AI_MEMORY_SEARCH_TOOL::Description() const
{
    return wxS( "Search KiSurf's local durable memory and local text memory for "
                "facts relevant to the current task. The tool returns only "
                "retrieved facts and metadata; it does not inspect or modify "
                "the board." );
}


wxString AI_MEMORY_SEARCH_TOOL::ParametersSchemaJson() const
{
    nlohmann::json schema = {
        { "type", "object" },
        { "properties",
          { { "query",
              { { "type", "string" },
                { "minLength", 1 },
                { "description", "Text to search for in local KiSurf memory." } } },
            { "project_id",
              { { "type", "string" },
                { "description",
                  "Optional project filter. Defaults to the current request project." } } },
            { "document_id",
              { { "type", "string" },
                { "description",
                  "Optional board/document filter. Defaults to the current request document." } } },
            { "agent_kind", { { "type", "string" } } },
            { "type", { { "type", "string" } } },
            { "acceptance_state",
              { { "type", "string" },
                { "default", "accepted" },
                { "description",
                  "Filter by acceptance state. Defaults to accepted records." } } },
            { "min_trust_level",
              { { "type", "integer" },
                { "minimum", 0 },
                { "maximum", 100 },
                { "default", 0 } } },
            { "limit",
              { { "type", "integer" },
                { "minimum", 1 },
                { "maximum", 20 },
                { "default", 5 } } },
            { "include_durable_memory",
              { { "type", "boolean" }, { "default", true } } },
            { "include_local_text",
              { { "type", "boolean" }, { "default", true } } } } },
        { "required", nlohmann::json::array( { "query" } ) },
        { "additionalProperties", false }
    };

    return wxString::FromUTF8( schema.dump().c_str() );
}


wxString AI_MEMORY_SEARCH_TOOL::ResultSchemaJson() const
{
    nlohmann::json payloadSchema = {
        { "type", "object" },
        { "properties",
          { { "query", { { "type", "string" } } },
            { "durable_records", { { "type", "array" } } },
            { "local_text_records", { { "type", "array" } } },
            { "durable_count", { { "type", "integer" } } },
            { "local_text_count", { { "type", "integer" } } } } }
    };

    return AiToolResultEnvelopeSchemaJson( std::move( payloadSchema ) );
}


AI_TOOL_EFFECT_CLASS AI_MEMORY_SEARCH_TOOL::EffectClass() const
{
    return AI_TOOL_EFFECT_CLASS::ReadOnly;
}


AI_TOOL_EXECUTION_OUTPUT AI_MEMORY_SEARCH_TOOL::Execute(
        const AI_TOOL_EXECUTION_CONTEXT& aContext,
        const nlohmann::json& aArguments )
{
    const auto stringArg =
            [&]( const char* aName, const wxString& aDefault = wxString() )
            {
                const auto it = aArguments.find( aName );

                if( it == aArguments.end() || !it->is_string() )
                    return aDefault;

                return wxString::FromUTF8( it->get<std::string>().c_str() );
            };

    const wxString queryText = stringArg( "query" );
    const bool includeDurable =
            aArguments.value( "include_durable_memory", true );
    const bool includeLocal =
            aArguments.value( "include_local_text", true );

    if( ( !includeDurable && !includeLocal )
        || ( includeDurable && !m_MemoryStore && includeLocal
             && !m_LocalTextMemoryIndex )
        || ( includeDurable && !m_MemoryStore && !includeLocal )
        || ( includeLocal && !m_LocalTextMemoryIndex && !includeDurable ) )
    {
        AI_TOOL_EXECUTION_OUTPUT output;
        output.m_Allowed = false;
        output.m_Succeeded = false;
        output.m_Status = wxS( "failed" );
        output.m_ErrorCode = wxS( "memory_search_unavailable" );
        output.m_Message =
                wxS( "No selected KiSurf memory search backend is available." );
        return output;
    }

    const wxString projectId =
            stringArg( "project_id", aContext.m_Request.m_ContextSnapshot.m_ProjectId );
    const wxString documentId =
            stringArg( "document_id", aContext.m_Request.m_ContextSnapshot.m_DocumentId );
    const wxString agentKind = stringArg( "agent_kind" );
    const wxString type = stringArg( "type" );
    const wxString acceptanceState =
            stringArg( "acceptance_state", wxS( "accepted" ) );
    const int minTrustLevel =
            std::clamp( aArguments.value( "min_trust_level", 0 ), 0, 100 );
    const size_t limit = static_cast<size_t>(
            std::clamp( aArguments.value( "limit", 5 ), 1, 20 ) );

    nlohmann::json durableRecords = nlohmann::json::array();
    nlohmann::json localTextRecords = nlohmann::json::array();

    if( includeDurable && m_MemoryStore )
    {
        AI_MEMORY_QUERY query;
        query.m_Text = queryText;
        query.m_ProjectId = projectId;
        query.m_DocumentId = documentId;
        query.m_AgentKind = agentKind;
        query.m_Type = type;
        query.m_AcceptanceState = acceptanceState;
        query.m_MinTrustLevel = minTrustLevel;
        query.m_Limit = limit;

        wxString error;
        std::vector<AI_MEMORY_RECORD> records = m_MemoryStore->Query( query, error );

        if( !error.IsEmpty() )
        {
            AI_TOOL_EXECUTION_OUTPUT output;
            output.m_Allowed = false;
            output.m_Succeeded = false;
            output.m_Status = wxS( "failed" );
            output.m_ErrorCode = wxS( "memory_query_failed" );
            output.m_Message = error;
            return output;
        }

        for( const AI_MEMORY_RECORD& record : records )
        {
            durableRecords.push_back(
                    { { "id", toUtf8String( record.m_Id ) },
                      { "project_id", toUtf8String( record.m_ProjectId ) },
                      { "document_id", toUtf8String( record.m_DocumentId ) },
                      { "agent_kind", toUtf8String( record.m_AgentKind ) },
                      { "type", toUtf8String( record.m_Type ) },
                      { "text", toUtf8String( record.m_Text ) },
                      { "source", toUtf8String( record.m_Source ) },
                      { "provenance", toUtf8String( record.m_ProvenanceJson ) },
                      { "acceptance_state",
                        toUtf8String( record.m_AcceptanceState ) },
                      { "trust_level", record.m_TrustLevel },
                      { "sequence", record.m_Sequence } } );
        }
    }

    if( includeLocal && m_LocalTextMemoryIndex && durableRecords.size() < limit )
    {
        AI_LOCAL_TEXT_MEMORY_QUERY query;
        query.m_Text = queryText;
        query.m_ProjectId = projectId;
        query.m_DocumentId = documentId;
        query.m_AgentKind = agentKind;
        query.m_Type = type;
        query.m_AcceptanceState = acceptanceState;

        const size_t localLimit = limit - durableRecords.size();

        for( const AI_LOCAL_TEXT_MEMORY_RESULT& result :
             m_LocalTextMemoryIndex->Search( query, localLimit ) )
        {
            const AI_LOCAL_TEXT_MEMORY_RECORD& record = result.m_Record;

            if( record.m_TrustLevel < minTrustLevel )
                continue;

            localTextRecords.push_back(
                    { { "id", toUtf8String( record.m_Id ) },
                      { "project_id", toUtf8String( record.m_ProjectId ) },
                      { "document_id", toUtf8String( record.m_DocumentId ) },
                      { "agent_kind", toUtf8String( record.m_AgentKind ) },
                      { "type", toUtf8String( record.m_Type ) },
                      { "text", toUtf8String( record.m_Text ) },
                      { "source", toUtf8String( record.m_Source ) },
                      { "provenance", toUtf8String( record.m_ProvenanceJson ) },
                      { "acceptance_state",
                        toUtf8String( record.m_AcceptanceState ) },
                      { "trust_level", record.m_TrustLevel },
                      { "sequence", record.m_Sequence },
                      { "score", result.m_Score } } );
        }
    }

    nlohmann::json payload = {
        { "query", toUtf8String( queryText ) },
        { "project_id", toUtf8String( projectId ) },
        { "document_id", toUtf8String( documentId ) },
        { "limit", limit },
        { "durable_count", durableRecords.size() },
        { "local_text_count", localTextRecords.size() },
        { "durable_records", std::move( durableRecords ) },
        { "local_text_records", std::move( localTextRecords ) }
    };

    AI_TOOL_EXECUTION_OUTPUT output;
    output.m_Allowed = true;
    output.m_Succeeded = true;
    output.m_Status = wxS( "completed" );
    output.m_Message = wxS( "Memory search completed." );
    output.m_PayloadJson = wxString::FromUTF8( payload.dump().c_str() );
    output.m_StateChanged = false;
    return output;
}


void RegisterMemorySearchTool(
        AI_TOOL_REGISTRY& aRegistry,
        AI_MEMORY_STORE* aMemoryStore,
        AI_LOCAL_TEXT_MEMORY_INDEX* aLocalTextMemoryIndex )
{
    aRegistry.Register(
            std::make_unique<AI_MEMORY_SEARCH_TOOL>( aMemoryStore,
                                                     aLocalTextMemoryIndex ) );
}


bool AI_TOOL_REGISTRY::Register( std::unique_ptr<AI_TOOL_BASE> aTool )
{
    if( !aTool || aTool->Name().IsEmpty() || Find( aTool->Name() ) )
        return false;

    m_Tools.push_back( std::move( aTool ) );
    return true;
}


AI_TOOL_BASE* AI_TOOL_REGISTRY::Find( const wxString& aName )
{
    const auto it = std::find_if( m_Tools.begin(), m_Tools.end(),
                                  [&]( const std::unique_ptr<AI_TOOL_BASE>& aTool )
                                  {
                                      return aTool && aTool->Name() == aName;
                                  } );

    return it == m_Tools.end() ? nullptr : it->get();
}


const AI_TOOL_BASE* AI_TOOL_REGISTRY::Find( const wxString& aName ) const
{
    const auto it = std::find_if( m_Tools.begin(), m_Tools.end(),
                                  [&]( const std::unique_ptr<AI_TOOL_BASE>& aTool )
                                  {
                                      return aTool && aTool->Name() == aName;
                                  } );

    return it == m_Tools.end() ? nullptr : it->get();
}


std::vector<AI_MODEL_TOOL_PROJECTION> AI_TOOL_REGISTRY::ProjectTools(
        AI_AGENT_PROFILE_KIND aProfile ) const
{
    std::vector<AI_MODEL_TOOL_PROJECTION> projections;

    for( const std::unique_ptr<AI_TOOL_BASE>& tool : m_Tools )
    {
        if( !tool || !tool->SupportsProfile( aProfile )
            || !tool->VisibleToModel( aProfile ) )
        {
            continue;
        }

        AI_MODEL_TOOL_PROJECTION projection;
        projection.m_Name = tool->Name();
        projection.m_Description = tool->Description();
        projection.m_ParametersSchemaJson = tool->ParametersSchemaJson();
        projection.m_ResultSchemaJson = tool->ResultSchemaJson();
        projection.m_EffectClass = tool->EffectClass();
        projection.m_UseConstraints = tool->UseConstraints();
        projection.m_CapabilityFlagsJson = tool->CapabilityFlagsJson();
        projection.m_TargetRequirementsJson = tool->TargetRequirementsJson();
        projection.m_PolicyRequirementsJson = tool->PolicyRequirementsJson();
        projection.m_ObservabilityMetadataJson =
                tool->ObservabilityMetadataJson();
        projections.push_back( projection );
    }

    return projections;
}


wxString AI_TOOL_REGISTRY::ProjectToolCatalogJson(
        AI_AGENT_PROFILE_KIND aProfile ) const
{
    nlohmann::json tools = nlohmann::json::array();

    for( const AI_MODEL_TOOL_PROJECTION& projection : ProjectTools( aProfile ) )
    {
        wxString description = projection.m_Description;

        description << wxS( "\n\nEffect class: " )
                    << wxString::FromUTF8(
                               effectClassName( projection.m_EffectClass ) );

        if( !projection.m_UseConstraints.IsEmpty() )
        {
            description << wxS( "\n\nUse constraints: " )
                        << projection.m_UseConstraints;
        }

        if( !projection.m_ResultSchemaJson.IsEmpty() )
        {
            description << wxS( "\n\nResult schema: " )
                        << projection.m_ResultSchemaJson;
        }

        nlohmann::json parameters = nlohmann::json::parse(
                toUtf8String( projection.m_ParametersSchemaJson ), nullptr,
                false );

        if( parameters.is_discarded() || !parameters.is_object() )
            parameters = { { "type", "object" } };

        nlohmann::json function = {
            { "name", toUtf8String( projection.m_Name ) },
            { "description", toUtf8String( description ) },
            { "parameters", std::move( parameters ) }
        };

        tools.push_back( { { "type", "function" },
                           { "function", std::move( function ) } } );
    }

    return wxString::FromUTF8( tools.dump().c_str() );
}


AI_TOOL_EXECUTOR::AI_TOOL_EXECUTOR( AI_TOOL_REGISTRY& aRegistry,
                                    AI_AGENT_PROFILE_KIND aProfile,
                                    AI_ACTIVITY_LOG& aActivityLog ) :
        m_Registry( &aRegistry ),
        m_Profile( aProfile ),
        m_ActivityLog( aActivityLog ),
        m_NextExecutionId( nextExecutionIdFromActivityLog( aActivityLog ) )
{
}


void AI_TOOL_EXECUTOR::SetExecutionBoundary( AI_TOOL_EXECUTION_BOUNDARY* aBoundary )
{
    m_ExecutionBoundary = aBoundary;
}


AI_TOOL_INVOCATION_RESULT AI_TOOL_EXECUTOR::HandleToolCall(
        const AI_PROVIDER_REQUEST& aRequest,
        const AI_TOOL_CALL_RECORD& aToolCall,
        const void* aProfileContext )
{
    AI_TOOL_INVOCATION_RESULT result;
    result.m_RequestId = aRequest.m_RequestId;
    result.m_ToolCallId = aToolCall.m_ToolCallId;
    result.m_ActionName = aToolCall.m_ToolName;

    recordToolCallRequest( aRequest, aToolCall );
    const uint64_t executionId = m_NextExecutionId++;

    if( !m_Registry )
    {
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "no_tool_registry" );
        result.m_Message = wxS( "No AI tool registry installed." );
        nlohmann::json payload = {
            { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
            { "valid_tools", nlohmann::json::array() }
        };
        result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                aToolCall.m_ToolName, wxS( "failed" ), result.m_ErrorCode,
                result.m_Message, executionId,
                wxString::FromUTF8( payload.dump().c_str() ) );
        recordResult( AI_ACTIVITY_KIND::ToolResult, result );
        return result;
    }

    AI_TOOL_BASE* tool = m_Registry->Find( aToolCall.m_ToolName );

    if( !tool )
    {
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "unknown_tool" );
        result.m_Message = wxS( "Tool is not registered." );
        nlohmann::json payload = {
            { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
            { "valid_tools", validToolNamesJson( *m_Registry, m_Profile ) }
        };
        result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                aToolCall.m_ToolName, wxS( "failed" ), result.m_ErrorCode,
                result.m_Message, executionId,
                wxString::FromUTF8( payload.dump().c_str() ) );
        recordResult( AI_ACTIVITY_KIND::ToolResult, result );
        return result;
    }

    if( !tool->SupportsProfile( m_Profile ) )
    {
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "tool_not_available_for_profile" );
        result.m_Message = wxS( "Tool is not available for this agent profile." );
        nlohmann::json payload = {
            { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
            { "valid_tools", validToolNamesJson( *m_Registry, m_Profile ) },
            { "requested_tool_effect", effectClassName( tool->EffectClass() ) }
        };
        result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                aToolCall.m_ToolName, wxS( "denied" ), result.m_ErrorCode,
                result.m_Message, executionId,
                wxString::FromUTF8( payload.dump().c_str() ) );
        recordResult( AI_ACTIVITY_KIND::ToolResult, result );
        return result;
    }

    if( !tool->VisibleToModel( m_Profile ) )
    {
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "tool_not_projected_for_profile" );
        result.m_Message =
                wxS( "Tool is not part of the current agent tool projection." );
        nlohmann::json payload = {
            { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
            { "valid_tools", validToolNamesJson( *m_Registry, m_Profile ) },
            { "requested_tool_effect", effectClassName( tool->EffectClass() ) }
        };
        result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                aToolCall.m_ToolName, wxS( "denied" ), result.m_ErrorCode,
                result.m_Message, executionId,
                wxString::FromUTF8( payload.dump().c_str() ) );
        recordResult( AI_ACTIVITY_KIND::ToolResult, result );
        return result;
    }

    nlohmann::json arguments = nlohmann::json::object();

    if( !aToolCall.m_ArgumentsJson.IsEmpty() )
    {
        arguments = nlohmann::json::parse( toUtf8String( aToolCall.m_ArgumentsJson ),
                                           nullptr, false );

        if( arguments.is_discarded() || !arguments.is_object() )
        {
            if( !tool->AcceptsRawArguments() )
            {
                result.m_Allowed = false;
                result.m_Executed = false;
                result.m_ErrorCode = wxS( "invalid_arguments" );
                result.m_Message = wxS( "Tool arguments must be a JSON object." );
                nlohmann::json payload = {
                    { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
                    { "valid_tools", validToolNamesJson( *m_Registry, m_Profile ) },
                    { "expected_arguments", toolParameterSchemaPayload( *tool ) }
                };
                result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                        aToolCall.m_ToolName, wxS( "failed" ), result.m_ErrorCode,
                        result.m_Message, executionId,
                        wxString::FromUTF8( payload.dump().c_str() ) );
                recordResult( AI_ACTIVITY_KIND::ToolResult, result );
                return result;
            }

            arguments = nlohmann::json::object();
        }
    }

    wxString validationErrorCode;
    wxString validationMessage;

    if( !validateToolArguments( *tool, arguments, validationErrorCode,
                                validationMessage ) )
    {
        result.m_Allowed = false;
        result.m_Executed = false;
        result.m_ErrorCode = validationErrorCode;
        result.m_Message = validationMessage;
        nlohmann::json payload = nlohmann::json::parse(
                toUtf8String( schemaValidationFailurePayloadJson(
                        validationMessage ) ), nullptr, false );

        if( payload.is_discarded() || !payload.is_object() )
            payload = nlohmann::json::object();

        payload["requested_tool"] = toUtf8String( aToolCall.m_ToolName );
        payload["valid_tools"] = validToolNamesJson( *m_Registry, m_Profile );
        payload["expected_arguments"] = toolParameterSchemaPayload( *tool );
        result.m_ResultJson = noStateChangeFailureEnvelopeJson(
                aToolCall.m_ToolName, wxS( "failed" ), result.m_ErrorCode,
                result.m_Message, executionId,
                wxString::FromUTF8( payload.dump().c_str() ) );
        recordResult( AI_ACTIVITY_KIND::ToolResult, result );
        return result;
    }

    AI_TOOL_EXECUTION_CONTEXT context;
    context.m_Request = aRequest;
    context.m_ToolCall = aToolCall;
    context.m_Profile = m_Profile;
    context.m_ExecutionId = executionId;
    context.m_ProfileContext = aProfileContext;

    const bool useExecutionBoundary =
            m_ExecutionBoundary && m_Profile == AI_AGENT_PROFILE_KIND::Chat
            && tool->EffectClass() == AI_TOOL_EFFECT_CLASS::LiveMutation;
    bool executionBoundaryOpened = false;

    if( useExecutionBoundary )
    {
        wxString boundaryError;

        if( !m_ExecutionBoundary->BeginExecution( context, *tool, boundaryError ) )
        {
            result.m_Allowed = false;
            result.m_Executed = false;
            result.m_ErrorCode = wxS( "execution_boundary_blocked" );
            result.m_Message =
                    boundaryError.IsEmpty()
                            ? wxString( wxS( "Execution boundary rejected the tool call." ) )
                            : boundaryError;
            nlohmann::json payload = {
                { "status", "execution_boundary_blocked" },
                { "requested_tool", toUtf8String( aToolCall.m_ToolName ) },
                { "blocked_reason", toUtf8String( result.m_Message ) },
                { "valid_tools", validToolNamesJson( *m_Registry, m_Profile ) }
            };
            result.m_ResultJson = modelVisibleEnvelopeJson(
                    aToolCall.m_ToolName, wxS( "blocked" ), false,
                    tool->EffectClass(), context.m_ExecutionId, result.m_Message,
                    result.m_ErrorCode, wxString::FromUTF8( payload.dump().c_str() ),
                    false );
            recordResult( AI_ACTIVITY_KIND::ToolResult, result );
            return result;
        }

        executionBoundaryOpened = true;
    }

    try
    {
        AI_TOOL_EXECUTION_OUTPUT output = tool->Execute( context, arguments );

        if( executionBoundaryOpened )
        {
            if( output.m_Succeeded && output.m_StateChanged )
            {
                wxString commitError;

                if( !m_ExecutionBoundary->CommitExecution( context, *tool, commitError ) )
                {
                    m_ExecutionBoundary->RollbackExecution( context, *tool );

                    output.m_Succeeded = false;
                    output.m_Allowed = false;
                    output.m_Status = wxS( "failed" );
                    output.m_ErrorCode = wxS( "execution_commit_failed" );
                    output.m_Message =
                            commitError.IsEmpty()
                                    ? wxString( wxS( "Execution boundary commit failed." ) )
                                    : commitError;
                    output.m_StateChanged = false;
                }
            }
            else
            {
                m_ExecutionBoundary->RollbackExecution( context, *tool );
                output.m_StateChanged = false;
            }
        }

        result.m_Allowed = output.m_Allowed;
        result.m_Executed = output.m_Succeeded;
        result.m_ErrorCode = output.m_ErrorCode;
        result.m_Message = output.m_Message;

        wxString status = output.m_Status;

        if( status.IsEmpty() )
            status = output.m_Succeeded ? wxString( wxS( "success" ) )
                                        : wxString( wxS( "failed" ) );

        const wxString payloadJson =
                output.m_ModelVisibleResultJson.IsEmpty()
                        ? output.m_PayloadJson
                        : output.m_ModelVisibleResultJson;

        result.m_ResultJson = modelVisibleEnvelopeJson(
                aToolCall.m_ToolName, status, output.m_Succeeded,
                tool->EffectClass(), context.m_ExecutionId, output.m_Message,
                output.m_ErrorCode, payloadJson, output.m_StateChanged,
                output.m_HasAttemptId, output.m_AttemptId );
    }
    catch( const std::exception& e )
    {
        if( executionBoundaryOpened )
            m_ExecutionBoundary->RollbackExecution( context, *tool );

        result.m_Allowed = true;
        result.m_Executed = false;
        result.m_ErrorCode = wxS( "tool_exception" );
        result.m_Message = wxString::FromUTF8( e.what() );
        result.m_ResultJson = modelVisibleEnvelopeJson(
                aToolCall.m_ToolName, wxS( "failed" ), false, tool->EffectClass(),
                context.m_ExecutionId, result.m_Message, result.m_ErrorCode,
                wxString(), false );
    }

    recordResult( AI_ACTIVITY_KIND::ToolResult, result );
    return result;
}


void AI_TOOL_EXECUTOR::recordToolCallRequest( const AI_PROVIDER_REQUEST& aRequest,
                                              const AI_TOOL_CALL_RECORD& aToolCall )
{
    AI_ACTIVITY_RECORD record;
    record.m_RequestId = aRequest.m_RequestId;
    record.m_ToolCallId = aToolCall.m_ToolCallId;
    record.m_Kind = AI_ACTIVITY_KIND::ModelToolRequest;
    record.m_EditorKind = aRequest.m_EditorKind;
    record.m_ActionName = aToolCall.m_ToolName;
    record.m_ArgumentsJson = aToolCall.m_ArgumentsJson;
    record.m_Message = wxS( "execute" );
    m_ActivityLog.Append( record );
}


void AI_TOOL_EXECUTOR::recordResult( AI_ACTIVITY_KIND aKind,
                                     const AI_TOOL_INVOCATION_RESULT& aResult )
{
    AI_ACTIVITY_RECORD record;
    record.m_RequestId = aResult.m_RequestId;
    record.m_ToolCallId = aResult.m_ToolCallId;
    record.m_Kind = aKind;
    record.m_ActionName = aResult.m_ActionName;
    record.m_ResultJson = aResult.m_ResultJson;
    record.m_ErrorCode = aResult.m_ErrorCode;
    record.m_Allowed = aResult.m_Allowed;
    record.m_Executed = aResult.m_Executed;
    record.m_Message = aResult.m_Message;
    m_ActivityLog.Append( record );
}
