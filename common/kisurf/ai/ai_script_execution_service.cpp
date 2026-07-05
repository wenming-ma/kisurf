/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#include <kisurf/ai/ai_script_execution_service.h>
#include <kisurf/ai/ai_script_tool_contract.h>

#include <set>
#include <string>


namespace
{

constexpr uint64_t CHAT_SCRIPT_OPERATION_LIMIT = 256;
constexpr uint64_t NEXT_ACTION_SCRIPT_OPERATION_LIMIT = 32;

wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


bool positiveUint64( const nlohmann::json& aValue, uint64_t& aOut )
{
    if( !aValue.is_number_unsigned() && !aValue.is_number_integer() )
        return false;

    const int64_t value = aValue.get<int64_t>();

    if( value <= 0 )
        return false;

    aOut = static_cast<uint64_t>( value );
    return true;
}


void fail( AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT& aResult,
           const wxString& aErrorCode, const wxString& aMessage )
{
    aResult.m_Ok = false;
    aResult.m_ErrorCode = aErrorCode;
    aResult.m_Message = aMessage;
}


void addStringIfSet( nlohmann::json& aPayload, const char* aKey,
                     const wxString& aValue )
{
    if( !aValue.IsEmpty() )
        aPayload[aKey] = toUtf8String( aValue );
}


void addUintIfSet( nlohmann::json& aPayload, const char* aKey,
                   const std::optional<uint64_t>& aValue )
{
    if( aValue.has_value() )
        aPayload[aKey] = *aValue;
}


void addBoolIfSet( nlohmann::json& aPayload, const char* aKey,
                   const std::optional<bool>& aValue )
{
    if( aValue.has_value() )
        aPayload[aKey] = *aValue;
}


void addJsonIfSet( nlohmann::json& aPayload, const char* aKey,
                   const nlohmann::json& aValue )
{
    if( !aValue.is_null() )
        aPayload[aKey] = aValue;
}


std::set<std::string> currentBoardQueryFilterKeys()
{
    std::set<std::string> keys;
    const nlohmann::json schema =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::CurrentBoardQueryFilterSchemaJson();

    if( !schema.is_object() || !schema.contains( "properties" )
        || !schema["properties"].is_object() )
    {
        return keys;
    }

    for( const auto& [key, value] : schema["properties"].items() )
    {
        wxUnusedVar( value );
        keys.insert( key );
    }

    return keys;
}


std::set<std::string> currentBoardQueryFilterTypes()
{
    std::set<std::string> types;
    const nlohmann::json values =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::
                    CurrentBoardQueryItemTypeFilterEnumJson();

    if( !values.is_array() )
        return types;

    for( const nlohmann::json& value : values )
    {
        if( value.is_string() )
            types.insert( value.get<std::string>() );
    }

    return types;
}


bool queryFilterTypeValueIsCanonical( const nlohmann::json& aValue,
                                      const std::set<std::string>& aValidTypes,
                                      std::string& aRejectedValue )
{
    if( aValue.is_array() )
    {
        for( const nlohmann::json& entry : aValue )
        {
            if( !queryFilterTypeValueIsCanonical( entry, aValidTypes,
                                                  aRejectedValue ) )
            {
                return false;
            }
        }

        return true;
    }

    if( !aValue.is_string() )
    {
        aRejectedValue = aValue.dump();
        return false;
    }

    const std::string type = aValue.get<std::string>();

    if( aValidTypes.count( type ) )
        return true;

    aRejectedValue = type;
    return false;
}


bool runScriptQueryFilterIsCanonical( const nlohmann::json& aFilter,
                                      wxString& aError )
{
    if( !aFilter.is_object() )
    {
        aError = wxS( "kisurf_run_script query filter must be a JSON object." );
        return false;
    }

    const std::set<std::string> validKeys = currentBoardQueryFilterKeys();

    for( const auto& [key, value] : aFilter.items() )
    {
        wxUnusedVar( value );

        if( validKeys.count( key ) )
            continue;

        aError = wxString::Format(
                wxS( "kisurf_query_items filter does not accept '%s'; "
                     "use only the current filter schema." ),
                fromUtf8String( key ) );
        return false;
    }

    if( aFilter.contains( "type" ) )
    {
        static const std::set<std::string> validTypes =
                currentBoardQueryFilterTypes();
        std::string rejectedValue;

        if( !queryFilterTypeValueIsCanonical( aFilter["type"], validTypes,
                                              rejectedValue ) )
        {
            aError = wxString::Format(
                    wxS( "kisurf_query_items filter type does not accept '%s'; "
                         "use only the current filter schema." ),
                    fromUtf8String( rejectedValue ) );
            return false;
        }
    }

    return true;
}


bool runScriptPrefetchQueriesAreCanonical( const nlohmann::json& aArguments,
                                           wxString& aError )
{
    if( !aArguments.contains( "queries" ) )
        return true;

    if( !aArguments["queries"].is_array() )
    {
        aError = wxS( "kisurf_run_script queries must be an array." );
        return false;
    }

    static const std::set<std::string> supportedKinds = {
        "query.items",
        "query.item",
        "query.board_summary",
        "query.nets",
        "query.unplaced_footprints"
    };

    for( size_t i = 0; i < aArguments["queries"].size(); ++i )
    {
        const nlohmann::json& query = aArguments["queries"][i];
        const wxString queryPath =
                wxString::Format( wxS( "queries[%llu]" ),
                                  static_cast<unsigned long long>( i ) );

        if( !query.is_object() )
        {
            aError = wxString::Format(
                    wxS( "kisurf_run_script %s must be a JSON object." ),
                    queryPath );
            return false;
        }

        if( !query.contains( "kind" ) || !query["kind"].is_string() )
        {
            aError = wxString::Format(
                    wxS( "kisurf_run_script %s requires a string kind." ),
                    queryPath );
            return false;
        }

        const std::string kind = query["kind"].get<std::string>();

        if( !supportedKinds.count( kind ) )
        {
            aError = wxString::Format(
                    wxS( "Unsupported kisurf_run_script query kind '%s'." ),
                    fromUtf8String( kind ) );
            return false;
        }

        if( query.contains( "filter" ) && !query["filter"].is_object() )
        {
            aError = wxString::Format(
                    wxS( "kisurf_run_script %s.filter must be a JSON object." ),
                    queryPath );
            return false;
        }

        if( kind == "query.items" || kind == "query.item" )
        {
            if( query.contains( "filter" ) )
            {
                wxString filterError;

                if( !runScriptQueryFilterIsCanonical( query["filter"],
                                                      filterError ) )
                {
                    aError = wxString::Format(
                            wxS( "kisurf_run_script %s %s" ),
                            queryPath, filterError );
                    return false;
                }
            }
        }
        else if( query.contains( "filter" ) && !query["filter"].empty() )
        {
            aError = wxString::Format(
                    wxS( "kisurf_run_script %s.filter is only valid for "
                         "query.items and query.item." ),
                    queryPath );
            return false;
        }

        for( const auto& [key, value] : query.items() )
        {
            wxUnusedVar( value );

            if( key == "kind" || key == "filter" )
                continue;

            aError = wxString::Format(
                    wxS( "kisurf_run_script %s.%s is not part of the current "
                         "query schema; put filters inside %s.filter." ),
                    queryPath, fromUtf8String( key ), queryPath );
            return false;
        }
    }

    return true;
}

} // namespace


AI_SCRIPT_RUN_ARGUMENT_POLICY
AI_SCRIPT_EXECUTION_SERVICE::ChatRunScriptArgumentPolicy()
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy;
    policy.m_AllowQueries = true;
    policy.m_DefaultMaxOperationCount = CHAT_SCRIPT_OPERATION_LIMIT;
    policy.m_MaxOperationCountCap = CHAT_SCRIPT_OPERATION_LIMIT;
    return policy;
}


AI_SCRIPT_RUN_ARGUMENT_POLICY
AI_SCRIPT_EXECUTION_SERVICE::NextActionRunScriptArgumentPolicy()
{
    AI_SCRIPT_RUN_ARGUMENT_POLICY policy;
    policy.m_AllowQueries = false;
    policy.m_DefaultMaxOperationCount = NEXT_ACTION_SCRIPT_OPERATION_LIMIT;
    policy.m_MaxOperationCountCap = NEXT_ACTION_SCRIPT_OPERATION_LIMIT;
    policy.m_OperationLimitExceededErrorCode = wxS( "script_budget_exceeded" );
    policy.m_OperationLimitExceededMessage =
            wxS( "kisurf_run_script max_operation_count exceeded the "
                 "Next Action hidden attempt cap." );
    return policy;
}


nlohmann::json AI_SCRIPT_EXECUTION_SERVICE::AcceptedRunScriptArgumentNamesJson(
        const AI_SCRIPT_RUN_ARGUMENT_POLICY& aPolicy )
{
    nlohmann::json accepted =
            nlohmann::json::array( { "script", "language", "metadata",
                                     "preloaded_facts",
                                     "max_operation_count" } );

    if( aPolicy.m_AllowQueries )
        accepted.push_back( "queries" );

    return accepted;
}


AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT
AI_SCRIPT_EXECUTION_SERVICE::ValidateRunScriptArguments(
        const nlohmann::json& aArguments,
        const AI_SCRIPT_RUN_ARGUMENT_POLICY& aPolicy )
{
    AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT result;
    result.m_AcceptedParameters = AcceptedRunScriptArgumentNamesJson( aPolicy );
    result.m_RuntimeCap = aPolicy.m_MaxOperationCountCap;
    result.m_Arguments.m_MaxOperationCount = aPolicy.m_DefaultMaxOperationCount;

    if( !aArguments.is_object() )
    {
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script requires an arguments object." ) );
        return result;
    }

    if( !aArguments.contains( "script" ) || !aArguments["script"].is_string()
        || aArguments["script"].get_ref<const std::string&>().empty() )
    {
        result.m_ExpectedArgument = wxS( "script" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script requires non-empty script." ) );
        return result;
    }

    std::set<std::string> validKeys =
            { "script", "language", "metadata", "preloaded_facts",
              "max_operation_count" };

    if( aPolicy.m_AllowQueries )
        validKeys.insert( "queries" );

    for( const auto& [key, value] : aArguments.items() )
    {
        wxUnusedVar( value );

        if( validKeys.count( key ) )
            continue;

        result.m_UnsupportedArgument = fromUtf8String( key );
        fail( result, wxS( "malformed_arguments" ),
              wxString::Format(
                      wxS( "kisurf_run_script does not accept '%s'; "
                           "use only the current script schema." ),
                      result.m_UnsupportedArgument ) );
        return result;
    }

    if( aArguments.contains( "language" )
        && ( !aArguments["language"].is_string()
             || aArguments["language"].get_ref<const std::string&>() != "python" ) )
    {
        result.m_ExpectedLanguage = wxS( "python" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script language must be python." ) );
        return result;
    }

    if( aArguments.contains( "metadata" ) && !aArguments["metadata"].is_object() )
    {
        result.m_ExpectedArgument = wxS( "metadata" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script metadata must be an object." ) );
        return result;
    }

    if( aArguments.contains( "preloaded_facts" )
        && !aArguments["preloaded_facts"].is_object() )
    {
        result.m_ExpectedArgument = wxS( "preloaded_facts" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script preloaded_facts must be an object." ) );
        return result;
    }

    if( aPolicy.m_AllowQueries && aArguments.contains( "queries" )
        && !aArguments["queries"].is_array() )
    {
        result.m_ExpectedArgument = wxS( "queries" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "kisurf_run_script queries must be an array." ) );
        return result;
    }

    if( aPolicy.m_AllowQueries )
    {
        wxString queryError;

        if( !runScriptPrefetchQueriesAreCanonical( aArguments, queryError ) )
        {
            result.m_ExpectedArgument = wxS( "queries" );
            fail( result, wxS( "malformed_arguments" ), queryError );
            return result;
        }
    }

    uint64_t maxOperationCount = aPolicy.m_DefaultMaxOperationCount;

    if( aArguments.contains( "max_operation_count" )
        && !positiveUint64( aArguments["max_operation_count"], maxOperationCount ) )
    {
        result.m_ExpectedArgument = wxS( "max_operation_count" );
        fail( result, wxS( "malformed_arguments" ),
              wxS( "max_operation_count must be a positive integer." ) );
        return result;
    }

    if( maxOperationCount > aPolicy.m_MaxOperationCountCap )
    {
        result.m_MaxOperationCount = maxOperationCount;
        wxString message = aPolicy.m_OperationLimitExceededMessage;

        if( message.IsEmpty() )
        {
            message = wxString::Format(
                    wxS( "max_operation_count cannot exceed the runtime cap of %llu." ),
                    static_cast<unsigned long long>(
                            aPolicy.m_MaxOperationCountCap ) );
        }

        fail( result, aPolicy.m_OperationLimitExceededErrorCode, message );
        return result;
    }

    result.m_Ok = true;
    result.m_Arguments.m_Script =
            fromUtf8String( aArguments["script"].get_ref<const std::string&>() );
    result.m_Arguments.m_MaxOperationCount = maxOperationCount;
    result.m_MaxOperationCount = maxOperationCount;

    if( aArguments.contains( "metadata" ) && aArguments["metadata"].is_object() )
    {
        const nlohmann::json& metadata = aArguments["metadata"];

        if( metadata.contains( "script_id" ) && metadata["script_id"].is_string() )
        {
            result.m_Arguments.m_ScriptId =
                    fromUtf8String( metadata["script_id"].get<std::string>() );
        }
        else if( metadata.contains( "id" ) && metadata["id"].is_string() )
        {
            result.m_Arguments.m_ScriptId =
                    fromUtf8String( metadata["id"].get<std::string>() );
        }
    }

    if( aArguments.contains( "preloaded_facts" )
        && aArguments["preloaded_facts"].is_object() )
    {
        result.m_Arguments.m_PreloadedFacts = aArguments["preloaded_facts"];
    }

    if( aPolicy.m_AllowQueries && aArguments.contains( "queries" )
        && aArguments["queries"].is_array() )
    {
        result.m_Arguments.m_Queries = aArguments["queries"];
    }

    return result;
}


nlohmann::json AI_SCRIPT_EXECUTION_SERVICE::ValidationFailurePayload(
        const wxString& aToolName,
        const AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT& aResult )
{
    nlohmann::json payload =
            { { "tool", toUtf8String( aToolName ) },
              { "status", toUtf8String( aResult.m_ErrorCode ) },
              { "accepted_parameters", aResult.m_AcceptedParameters } };

    if( !aResult.m_ExpectedArgument.IsEmpty() )
        payload["expected_argument"] =
                toUtf8String( aResult.m_ExpectedArgument );

    if( !aResult.m_ExpectedLanguage.IsEmpty() )
        payload["expected_language"] =
                toUtf8String( aResult.m_ExpectedLanguage );

    if( !aResult.m_UnsupportedArgument.IsEmpty() )
        payload["unsupported_argument"] =
                toUtf8String( aResult.m_UnsupportedArgument );

    if( aResult.m_RuntimeCap != 0 && aResult.m_MaxOperationCount != 0 )
    {
        payload["max_operation_count"] = aResult.m_MaxOperationCount;
        payload["runtime_cap"] = aResult.m_RuntimeCap;
    }

    return payload;
}


nlohmann::json AI_SCRIPT_EXECUTION_SERVICE::RunScriptResultPayload(
        const AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS& aOptions )
{
    const wxString toolName = aOptions.m_ToolName.IsEmpty()
                                      ? wxString( wxS( "kisurf_run_script" ) )
                                      : aOptions.m_ToolName;

    nlohmann::json payload =
            { { "tool", toUtf8String( toolName ) } };

    addStringIfSet( payload, "status", aOptions.m_Status );
    addStringIfSet( payload, "mode", aOptions.m_Mode );
    addStringIfSet( payload, "execution_target", aOptions.m_ExecutionTarget );
    addStringIfSet( payload, "script_id", aOptions.m_ScriptId );
    addStringIfSet( payload, "python_worker", aOptions.m_PythonWorker );
    addStringIfSet( payload, "script_runtime_backend",
                    aOptions.m_ScriptRuntimeBackend );
    addStringIfSet( payload, "error_code", aOptions.m_ErrorCode );
    addStringIfSet( payload, "message", aOptions.m_Message );
    addStringIfSet( payload, "stdout", aOptions.m_Stdout );
    addStringIfSet( payload, "stderr", aOptions.m_Stderr );

    addUintIfSet( payload, "operation_count", aOptions.m_OperationCount );
    addUintIfSet( payload, "max_operation_count",
                  aOptions.m_MaxOperationCount );
    addUintIfSet( payload, "applied_operation_count",
                  aOptions.m_AppliedOperationCount );
    addUintIfSet( payload, "journaled_operation_count",
                  aOptions.m_JournaledOperationCount );

    addBoolIfSet( payload, "script_argument_recognized",
                  aOptions.m_ScriptArgumentRecognized );
    addBoolIfSet( payload, "raw_board_access", aOptions.m_RawBoardAccess );
    addBoolIfSet( payload, "direct_publish", aOptions.m_DirectPublish );
    addBoolIfSet( payload, "mutation_applied", aOptions.m_MutationApplied );
    addBoolIfSet( payload, "checkpoint_first", aOptions.m_CheckpointFirst );
    addBoolIfSet( payload, "journal_first", aOptions.m_JournalFirst );
    addBoolIfSet( payload, "board_mutated", aOptions.m_BoardMutated );

    addJsonIfSet( payload, "sdk", aOptions.m_Sdk );
    addJsonIfSet( payload, "operation_results",
                  aOptions.m_OperationResults );
    addJsonIfSet( payload, "preloaded_queries",
                  aOptions.m_PreloadedQueries );
    addJsonIfSet( payload, "events", aOptions.m_Events );
    addJsonIfSet( payload, "recorded_events", aOptions.m_RecordedEvents );
    addJsonIfSet( payload, "current_board_apply",
                  aOptions.m_CurrentBoardApply );

    if( aOptions.m_ExtraFields.is_object() )
    {
        for( const auto& [key, value] : aOptions.m_ExtraFields.items() )
            payload[key] = value;
    }

    return payload;
}


AI_SCRIPT_OPERATION_BUDGET_RESULT
AI_SCRIPT_EXECUTION_SERVICE::CheckOperationBudget(
        const AI_SCRIPT_OPERATION_BUDGET_OPTIONS& aOptions )
{
    AI_SCRIPT_OPERATION_BUDGET_RESULT result;

    if( aOptions.m_OperationCount <= aOptions.m_MaxOperationCount )
        return result;

    result.m_Ok = false;
    result.m_ErrorCode = aOptions.m_ErrorCode.IsEmpty()
                                 ? wxString( wxS( "script_budget_exceeded" ) )
                                 : aOptions.m_ErrorCode;
    result.m_Message = aOptions.m_Message.IsEmpty()
                               ? wxString::Format(
                                         wxS( "Python script produced %llu "
                                              "operations, exceeding the "
                                              "max_operation_count limit of "
                                              "%llu." ),
                                         static_cast<unsigned long long>(
                                                 aOptions.m_OperationCount ),
                                         static_cast<unsigned long long>(
                                                 aOptions.m_MaxOperationCount ) )
                               : aOptions.m_Message;

    AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS payloadOptions;
    payloadOptions.m_ToolName = aOptions.m_ToolName;
    payloadOptions.m_Status = result.m_ErrorCode;
    payloadOptions.m_ExecutionTarget = aOptions.m_ExecutionTarget;
    payloadOptions.m_OperationCount = aOptions.m_OperationCount;
    payloadOptions.m_MaxOperationCount = aOptions.m_MaxOperationCount;
    payloadOptions.m_BoardMutated = aOptions.m_BoardMutated;
    payloadOptions.m_MutationApplied = aOptions.m_MutationApplied;

    result.m_Payload = RunScriptResultPayload( payloadOptions );
    return result;
}


AI_PYTHON_SCRIPT_REQUEST AI_SCRIPT_EXECUTION_SERVICE::BuildRunScriptRequest(
        const AI_EXECUTION_SESSION& aSession,
        const AI_SCRIPT_RUN_ARGUMENTS& aArguments )
{
    AI_PYTHON_SCRIPT_REQUEST request;
    request.m_SessionId = aSession.SessionId();
    request.m_BoardId = aSession.BoardId();
    request.m_BaseHash = aSession.BaseHash();
    request.m_Epoch = aSession.Epoch();
    request.m_ScriptText = aArguments.m_Script;
    request.m_ScriptId = aArguments.m_ScriptId;
    request.m_PreloadedFactsJson =
            aArguments.m_PreloadedFacts.is_object()
                    ? fromUtf8String( aArguments.m_PreloadedFacts.dump() )
                    : wxString( wxS( "{}" ) );
    return request;
}


AI_SCRIPT_RUN_INVOCATION_RESULT
AI_SCRIPT_EXECUTION_SERVICE::RunPythonScript(
        AI_PYTHON_WORKER& aWorker,
        const AI_EXECUTION_SESSION& aSession,
        const AI_SCRIPT_RUN_ARGUMENTS& aArguments )
{
    AI_SCRIPT_RUN_INVOCATION_RESULT invocation;
    invocation.m_Request = BuildRunScriptRequest( aSession, aArguments );
    invocation.m_Result = aWorker.RunScript( aSession, invocation.m_Request );
    return invocation;
}


AI_SCRIPT_TARGET_VALIDATION_RESULT
AI_SCRIPT_EXECUTION_SERVICE::ValidatePythonScriptResultTarget(
        const AI_PYTHON_SCRIPT_REQUEST& aRequest,
        const AI_PYTHON_SCRIPT_RESULT& aResult )
{
    AI_SCRIPT_TARGET_VALIDATION_RESULT result;

    if( !aResult.m_Ok && aResult.m_Operations.empty()
        && !aResult.m_HasSessionContext )
    {
        return result;
    }

    if( !aResult.m_HasSessionContext )
    {
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "missing_python_session_context" );
        result.m_Message =
                wxS( "Python worker result did not include session context." );
        return result;
    }

    if( aResult.m_SessionId != aRequest.m_SessionId )
    {
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "stale_python_script_result" );
        result.m_Message = wxString::Format(
                wxS( "Python worker returned session %llu for active session %llu." ),
                static_cast<unsigned long long>( aResult.m_SessionId ),
                static_cast<unsigned long long>( aRequest.m_SessionId ) );
        return result;
    }

    if( aResult.m_BoardId != aRequest.m_BoardId )
    {
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "stale_python_script_result" );
        result.m_Message =
                wxS( "Python worker returned a result for a different board." );
        return result;
    }

    if( aResult.m_BaseHash != aRequest.m_BaseHash )
    {
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "stale_python_script_result" );
        result.m_Message =
                wxS( "Python worker returned a result for a stale base hash." );
        return result;
    }

    if( aResult.m_Epoch != aRequest.m_Epoch )
    {
        result.m_Ok = false;
        result.m_ErrorCode = wxS( "stale_python_script_result" );
        result.m_Message = wxString::Format(
                wxS( "Python worker returned epoch %llu for requested epoch %llu." ),
                static_cast<unsigned long long>( aResult.m_Epoch ),
                static_cast<unsigned long long>( aRequest.m_Epoch ) );
        return result;
    }

    return result;
}
