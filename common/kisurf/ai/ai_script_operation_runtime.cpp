/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#include <kisurf/ai/ai_script_operation_runtime.h>

#include <kisurf/ai/ai_atomic_operation_executor.h>
#include <kisurf/ai/ai_shadow_board.h>

#include <array>
#include <string>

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


nlohmann::json objectFromJsonText( const wxString& aText )
{
    nlohmann::json parsed =
            nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( parsed.is_discarded() || !parsed.is_object() )
        return nlohmann::json::object();

    return parsed;
}


nlohmann::json jsonFromText( const wxString& aText )
{
    nlohmann::json parsed =
            nlohmann::json::parse( toUtf8String( aText ), nullptr, false );

    if( parsed.is_discarded() )
        return nlohmann::json::object();

    return parsed;
}


nlohmann::json warningArrayJson( const std::vector<wxString>& aWarnings )
{
    nlohmann::json warnings = nlohmann::json::array();

    for( const wxString& warning : aWarnings )
        warnings.push_back( toUtf8String( warning ) );

    return warnings;
}


nlohmann::json sessionHandleJson( const AI_SESSION_HANDLE& aHandle )
{
    return {
        { "session_id", aHandle.m_SessionId },
        { "handle_id", aHandle.m_HandleId },
        { "generation", aHandle.m_Generation },
        { "alias", toUtf8String( aHandle.m_Alias ) }
    };
}


nlohmann::json sessionHandleArrayJson(
        const std::vector<AI_SESSION_HANDLE>& aHandles )
{
    nlohmann::json handles = nlohmann::json::array();

    for( const AI_SESSION_HANDLE& handle : aHandles )
        handles.push_back( sessionHandleJson( handle ) );

    return handles;
}


nlohmann::json stringArrayJson( const std::vector<wxString>& aValues )
{
    nlohmann::json values = nlohmann::json::array();

    for( const wxString& value : aValues )
        values.push_back( toUtf8String( value ) );

    return values;
}


nlohmann::json metadataJson( const std::map<wxString, wxString>& aMetadata )
{
    nlohmann::json metadata = nlohmann::json::object();

    for( const auto& [key, value] : aMetadata )
        metadata[toUtf8String( key )] = toUtf8String( value );

    return metadata;
}


nlohmann::json shadowItemJson( const AI_SHADOW_ITEM& aItem )
{
    nlohmann::json result = {
        { "handle", sessionHandleJson( aItem.m_Handle ) },
        { "created_by", toUtf8String( AiSessionOperationKindId( aItem.m_CreatedBy ) ) },
        { "type", toUtf8String( aItem.m_Type ) },
        { "alias", toUtf8String( aItem.m_Alias ) },
        { "net", toUtf8String( aItem.m_Net ) },
        { "layer", toUtf8String( aItem.m_Layer ) },
        { "layers", stringArrayJson( aItem.m_Layers ) },
        { "geometry", objectFromJsonText( aItem.m_GeometryJson ) },
        { "properties", objectFromJsonText( aItem.m_PropertiesJson ) },
        { "metadata", metadataJson( aItem.m_Metadata ) },
        { "created_epoch", aItem.m_CreatedEpoch },
        { "updated_epoch", aItem.m_UpdatedEpoch },
        { "deleted", aItem.m_Deleted }
    };
    if( aItem.m_OwnerHandle.IsValid() )
        result["owner_handle"] = sessionHandleJson( aItem.m_OwnerHandle );
    return result;
}


nlohmann::json shadowItemsJson( const AI_EXECUTION_SESSION& aSession )
{
    nlohmann::json items = nlohmann::json::array();

    for( const AI_SHADOW_ITEM& item : aSession.ShadowBoard().JournalItems( aSession.Journal() ) )
        items.push_back( shadowItemJson( item ) );

    return items;
}


nlohmann::json atomicFailureResultJson(
        const AI_ATOMIC_EXECUTION_RESULT& aExecution,
        const wxString& aStatus )
{
    nlohmann::json payload =
            objectFromJsonText( aExecution.m_ResultJson );

    payload["status"] = toUtf8String( aStatus );

    if( !aExecution.m_ErrorCode.IsEmpty() )
        payload["error_code"] = toUtf8String( aExecution.m_ErrorCode );

    if( !aExecution.m_Message.IsEmpty() )
        payload["message"] = toUtf8String( aExecution.m_Message );

    payload["ok"] = false;
    return payload;
}


nlohmann::json sessionJournalJson( const AI_EXECUTION_SESSION& aSession,
                                   const AI_SESSION_OBSERVATION& aObservation )
{
    nlohmann::json operations = nlohmann::json::array();

    for( const AI_SESSION_OPERATION_RECORD& operation :
         aSession.Journal().Operations() )
    {
        operations.push_back(
                { { "operation_id", operation.m_Id },
                  { "step_id", operation.m_StepId },
                  { "kind", toUtf8String( operation.OperationId() ) },
                  { "arguments", jsonFromText( operation.m_ArgumentsJson ) },
                  { "resolved_handles",
                    sessionHandleArrayJson( operation.m_ResolvedHandles ) },
                  { "created_handles",
                    sessionHandleArrayJson( operation.m_CreatedHandles ) },
                  { "warnings", warningArrayJson( operation.m_Warnings ) },
                  { "result", jsonFromText( operation.m_ResultJson ) },
                  { "before_epoch", operation.m_BeforeEpoch },
                  { "after_epoch", operation.m_AfterEpoch },
                  { "is_mutation", operation.IsMutation() } } );
    }

    nlohmann::json journal = {
        { "session_id", aSession.SessionId() },
        { "base_hash", toUtf8String( aSession.BaseHash() ) },
        { "checkpoint_count", aSession.Checkpoints().size() },
        { "step_observation", jsonFromText( aObservation.AsJsonText() ) },
        { "shadow_items", shadowItemsJson( aSession ) },
        { "operations", std::move( operations ) }
    };
    if( !aSession.AttachedItemUuid().empty() )
        journal["attached_item_uuid"] = toUtf8String( aSession.AttachedItemUuid() );
    return journal;
}


const std::array<AI_SESSION_OPERATION_KIND, 31> OPERATION_KINDS = {
    AI_SESSION_OPERATION_KIND::Checkpoint,
    AI_SESSION_OPERATION_KIND::RollbackTo,
    AI_SESSION_OPERATION_KIND::QueryBoardSummary,
    AI_SESSION_OPERATION_KIND::QueryItems,
    AI_SESSION_OPERATION_KIND::QueryItem,
    AI_SESSION_OPERATION_KIND::QueryUnplacedFootprints,
    AI_SESSION_OPERATION_KIND::QuerySelection,
    AI_SESSION_OPERATION_KIND::QueryNets,
    AI_SESSION_OPERATION_KIND::QueryLayers,
    AI_SESSION_OPERATION_KIND::QueryDesignRules,
    AI_SESSION_OPERATION_KIND::QueryViewport,
    AI_SESSION_OPERATION_KIND::QueryActivityTimeline,
    AI_SESSION_OPERATION_KIND::RenderPreview,
    AI_SESSION_OPERATION_KIND::ObserveStep,
    AI_SESSION_OPERATION_KIND::CreateVia,
    AI_SESSION_OPERATION_KIND::CreateTrackSegment,
    AI_SESSION_OPERATION_KIND::CreateTrackPolyline,
    AI_SESSION_OPERATION_KIND::CreateZone,
    AI_SESSION_OPERATION_KIND::CreateShape,
    AI_SESSION_OPERATION_KIND::MoveItems,
    AI_SESSION_OPERATION_KIND::DeleteItems,
    AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
    AI_SESSION_OPERATION_KIND::SetItemNet,
    AI_SESSION_OPERATION_KIND::SetItemLayer,
    AI_SESSION_OPERATION_KIND::SetItemProperties,
    AI_SESSION_OPERATION_KIND::SetMetadata,
    AI_SESSION_OPERATION_KIND::RefillZones,
    AI_SESSION_OPERATION_KIND::RebuildConnectivity,
    AI_SESSION_OPERATION_KIND::RunValidation,
    AI_SESSION_OPERATION_KIND::ApplySurfacePatch,
    AI_SESSION_OPERATION_KIND::Unknown
};
} // namespace


AI_SESSION_OPERATION_KIND AI_SCRIPT_OPERATION_RUNTIME::OperationKindFromId(
        const std::string& aKind )
{
    for( AI_SESSION_OPERATION_KIND kind : OPERATION_KINDS )
    {
        if( kind == AI_SESSION_OPERATION_KIND::Unknown )
            continue;

        if( toUtf8String( AiSessionOperationKindId( kind ) ) == aKind )
            return kind;
    }

    return AI_SESSION_OPERATION_KIND::Unknown;
}


AI_SCRIPT_OPERATION_BATCH_RESULT AI_SCRIPT_OPERATION_RUNTIME::ExecuteOperationBatch(
        AI_EXECUTION_SESSION& aSession,
        const nlohmann::json& aOperations,
        const AI_SCRIPT_OPERATION_BATCH_OPTIONS& aOptions )
{
    AI_SCRIPT_OPERATION_BATCH_RESULT result;
    result.m_OperationCountBefore = aSession.Journal().Operations().size();
    result.m_CheckpointId = aSession.Checkpoint( aOptions.m_CheckpointName );
    result.m_StepId = aSession.BeginStep( aOptions.m_StepLabel );

    bool     failed = false;
    wxString failureCode;
    wxString failureMessage;
    size_t   index = 0;

    if( !aOperations.is_array() )
    {
        failed = true;
        failureCode = wxS( "malformed_script_plan" );
        failureMessage = wxS( "Script operation batch requires operations array." );
    }

    if( !failed )
    {
        for( const nlohmann::json& operation : aOperations )
        {
            nlohmann::json loweredOperation =
                    { { "index", index },
                      { "status", "pending" },
                      { "publish_allowed", false } };

            if( !operation.is_object() || !operation.contains( "kind" )
                || !operation["kind"].is_string() )
            {
                failed = true;
                failureCode = wxS( "malformed_script_operation" );
                failureMessage =
                        wxS( "Each script operation batch entry requires kind." );
                loweredOperation["status"] = "malformed_script_operation";
                result.m_LoweredOperations.push_back(
                        std::move( loweredOperation ) );
                break;
            }

            const std::string kindName = operation["kind"].get<std::string>();
            const AI_SESSION_OPERATION_KIND operationKind =
                    OperationKindFromId( kindName );
            nlohmann::json operationArgs =
                    operation.contains( "arguments" )
                    && operation["arguments"].is_object()
                            ? operation["arguments"]
                            : nlohmann::json::object();

            if( aOptions.m_DefaultSurfaceWritePolicyFillEmpty
                && kindName == "surface.apply_patch"
                && !operationArgs.contains( "write_policy" )
                && !( operationArgs.contains( "patch" )
                      && operationArgs["patch"].is_object()
                      && operationArgs["patch"].contains( "write_policy" ) ) )
            {
                operationArgs["write_policy"] = "fill_empty_only";
            }

            loweredOperation["kind"] = kindName;
            loweredOperation["arguments"] = operationArgs;

            if( operationKind == AI_SESSION_OPERATION_KIND::Unknown )
            {
                failed = true;
                failureCode = wxS( "unsupported_script_operation" );
                failureMessage =
                        wxS( "Script operation batch contains an unsupported operation." );
                loweredOperation["status"] = "unsupported_script_operation";
                result.m_LoweredOperations.push_back(
                        std::move( loweredOperation ) );
                break;
            }

            const wxString operationArgsJson =
                    fromUtf8String( operationArgs.dump() );
            AI_ATOMIC_EXECUTION_RESULT execution =
                    AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                            aSession, operationKind, operationArgsJson );
            nlohmann::json executionResult =
                    objectFromJsonText( execution.m_ResultJson );

            if( !execution.m_Ok )
            {
                AI_SESSION_OPERATION_RECORD record;
                record.m_Kind = operationKind;
                record.m_ArgumentsJson = operationArgsJson;
                record.m_ResultJson =
                        fromUtf8String( atomicFailureResultJson(
                                execution, aOptions.m_FailureStatus ).dump() );
                record.m_Warnings = execution.m_Warnings;
                aSession.AppendOperation( std::move( record ) );

                failed = true;
                failureCode = execution.m_ErrorCode.IsEmpty()
                                      ? wxString( wxS( "script_operation_failed" ) )
                                      : execution.m_ErrorCode;
                failureMessage = execution.m_Message.IsEmpty()
                                         ? wxString( wxS( "Script operation batch entry failed." ) )
                                         : execution.m_Message;
                loweredOperation["status"] = "script_operation_failed";
            }
            else
            {
                loweredOperation["status"] = "operation_executed";
            }

            loweredOperation["ok"] = execution.m_Ok;
            loweredOperation["result"] = std::move( executionResult );
            loweredOperation["warnings"] =
                    warningArrayJson( execution.m_Warnings );
            result.m_LoweredOperations.push_back( std::move( loweredOperation ) );

            if( failed )
                break;

            ++index;
        }
    }

    AI_SESSION_OBSERVATION observation = aSession.EndStep( result.m_StepId );

    if( failed && aOptions.m_RollbackOnFailure )
    {
        result.m_RolledBackFailedPlan =
                aSession.RollbackTo( result.m_CheckpointId );
        observation.m_Epoch = aSession.Epoch();
        observation.m_OperationCount = aSession.Journal().Operations().size();
        observation.m_Summary =
                result.m_RolledBackFailedPlan
                        ? wxS( "script_operation_batch.rollback_on_failure" )
                        : wxS( "script_operation_batch.rollback_failed" );
    }

    result.m_OperationCountAfter = aSession.Journal().Operations().size();
    result.m_MergedOperationCount =
            result.m_OperationCountAfter >= result.m_OperationCountBefore
                    ? result.m_OperationCountAfter - result.m_OperationCountBefore
                    : 0;
    result.m_SessionJournal = sessionJournalJson( aSession, observation );

    result.m_Ok = !failed;
    result.m_ErrorCode = failed ? failureCode : wxString();
    result.m_Message =
            failed ? failureMessage : wxString( wxS( "Script operation batch executed." ) );

    return result;
}
