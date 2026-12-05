#include <boost/test/unit_test.hpp>

#include "next_action_candidate_test_provider.h"

#include <kisurf/ai/ai_artifact_store.h>
#include <kisurf/ai/ai_edit_session.h>
#include <kisurf/ai/ai_next_action_candidate_library.h>
#include <kisurf/ai/ai_next_action_session_store.h>
#include <kisurf/ai/ai_next_action_runtime.h>
#include <kisurf/ai/ai_prompt_trace_store.h>
#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf/ai/ai_provider_input_compiler.h>
#include <kisurf/ai/ai_script_tool_contract.h>
#include <kisurf/ai/ai_semantic_tool_call_handler.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_shadow_board.h>
#include <kisurf/ai/ai_suggestion_operations.h>
#include <kisurf/ai/ai_tool_result_materializer.h>
#include <kisurf/ai/ai_visual_snapshot.h>

#include "ai_test_provider_context.h"

#include <json_common.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <wx/base64.h>
#include <wx/filefn.h>
#include <wx/ffile.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/utils.h>

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <thread>
#include <type_traits>

namespace
{
wxString publishReview();


template <typename T, typename = void>
struct HAS_PUBLIC_NEXT_ACTION_TOOL_CATALOG_JSON : std::false_type
{
};


template <typename T>
struct HAS_PUBLIC_NEXT_ACTION_TOOL_CATALOG_JSON<
        T, std::void_t<decltype( &T::ToolCatalogJson )>> : std::true_type
{
};


template <typename T, typename = void>
struct HAS_PUBLIC_NEXT_ACTION_CALLABLE_TOOL_CATALOG_JSON : std::false_type
{
};


template <typename T>
struct HAS_PUBLIC_NEXT_ACTION_CALLABLE_TOOL_CATALOG_JSON<
        T, std::void_t<decltype( &T::CallableToolCatalogJson )>> : std::true_type
{
};


wxString projectedNextActionToolCatalogJson()
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY             registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );
    return AiTestProjectToolCatalogJson( registry, AI_AGENT_PROFILE_KIND::NextAction );
}


std::string readNextActionRuntimeSource()
{
    wxFileName sourceFile( wxString::FromUTF8( __FILE__ ) );
    sourceFile.RemoveLastDir(); // common
    sourceFile.RemoveLastDir(); // tests
    sourceFile.RemoveLastDir(); // qa
    sourceFile.AppendDir( wxS( "common" ) );
    sourceFile.AppendDir( wxS( "kisurf" ) );
    sourceFile.AppendDir( wxS( "ai" ) );
    sourceFile.SetFullName( wxS( "ai_next_action_runtime.cpp" ) );

    wxFFile file( sourceFile.GetFullPath(), wxS( "rb" ) );
    BOOST_REQUIRE( file.IsOpened() );

    wxString contents;
    BOOST_REQUIRE( file.ReadAll( &contents ) );
    return contents.ToStdString();
}


std::string nextActionSourceFunctionBody( const std::string& aSource,
                                          const std::string& aStart,
                                          const std::string& aNextStart )
{
    const size_t start = aSource.find( aStart );
    BOOST_REQUIRE_MESSAGE( start != std::string::npos,
                           "Unable to find function: " << aStart );

    const size_t next = aSource.find( aNextStart, start + aStart.size() );
    BOOST_REQUIRE_MESSAGE( next != std::string::npos,
                           "Unable to find next function: " << aNextStart );

    return aSource.substr( start, next - start );
}


nlohmann::json toolResultPayloadJson( const AI_TOOL_CALL_RECORD& aRecord )
{
    nlohmann::json result = nlohmann::json::parse(
            aRecord.m_ResultJson.ToStdString(), nullptr, false );

    if( result.is_discarded() || !result.is_object() )
        return nlohmann::json::object();

    if( result.contains( "payload" ) && result["payload"].is_object()
        && !result["payload"].empty() )
    {
        return result["payload"];
    }

    return result;
}


nlohmann::json toolResultEnvelopeJson( const AI_TOOL_CALL_RECORD& aRecord )
{
    nlohmann::json result = nlohmann::json::parse(
            aRecord.m_ResultJson.ToStdString(), nullptr, false );

    if( result.is_discarded() || !result.is_object() )
        return nlohmann::json::object();

    return result;
}


wxString atomicOperationArguments( const char* aKind,
                                   const wxString& aArgumentsJson )
{
    nlohmann::json arguments =
            nlohmann::json::parse( aArgumentsJson.ToStdString() );
    return wxString::FromUTF8(
            nlohmann::json{ { "kind", aKind },
                            { "arguments", std::move( arguments ) } }
                    .dump() );
}


std::vector<nlohmann::json> nextActionRuntimeFeedbackFacts(
        const AI_PROVIDER_REQUEST& aRequest )
{
    std::vector<nlohmann::json> facts;

    for( const AI_PROVIDER_INPUT_BLOCK& block : aRequest.m_ProviderInputBlocks )
    {
        if( block.m_Kind != wxS( "next_action_runtime_feedback" )
            || block.m_Source != wxS( "next_action_runtime" ) )
        {
            continue;
        }

        nlohmann::json fact = nlohmann::json::parse(
                block.m_Text.ToStdString(), nullptr, false );

        if( !fact.is_discarded() && fact.is_object() )
            facts.push_back( std::move( fact ) );
    }

    return facts;
}


std::optional<nlohmann::json> latestNextActionRuntimeFeedbackFact(
        const AI_PROVIDER_REQUEST& aRequest, const std::string& aFeedbackType )
{
    const std::vector<nlohmann::json> facts =
            nextActionRuntimeFeedbackFacts( aRequest );

    for( auto it = facts.rbegin(); it != facts.rend(); ++it )
    {
        if( it->value( "feedback_type", std::string() ) == aFeedbackType )
            return *it;
    }

    return std::nullopt;
}


bool requestHasPreviewGateFeedbackReason( const AI_PROVIDER_REQUEST& aRequest,
                                          const std::string& aReason )
{
    const std::optional<nlohmann::json> feedback =
            latestNextActionRuntimeFeedbackFact( aRequest, "preview_gate" );

    if( !feedback || !feedback->contains( "preview_gate_result" )
        || !( *feedback )["preview_gate_result"].is_object() )
    {
        return false;
    }

    const nlohmann::json& gate = ( *feedback )["preview_gate_result"];

    if( !gate.contains( "reasons" ) || !gate["reasons"].is_array() )
        return false;

    return std::any_of(
            gate["reasons"].begin(), gate["reasons"].end(),
            [&]( const nlohmann::json& aItem )
            {
                return aItem.is_string()
                       && aItem.get<std::string>() == aReason;
            } );
}


bool providerMessagesContainToolName( const AI_PROVIDER_REQUEST& aRequest,
                                      const std::string& aToolName )
{
    const wxString messagesJson = AiTestOpenAiMessagesJson(
            aRequest, wxS( "Default system prompt." ) );
    const nlohmann::json messages = nlohmann::json::parse(
            messagesJson.ToStdString(), nullptr, false );

    return !messages.is_discarded()
           && messages.dump().find( aToolName ) != std::string::npos;
}


bool requestToolResultsAreRegisteredNextActionTools(
        const AI_PROVIDER_REQUEST& aRequest )
{
    AI_NEXT_ACTION_TOOL_REGISTRY tools;
    AI_TOOL_REGISTRY             registry;
    RegisterNextActionRuntimeTools( registry, tools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    return std::all_of(
            aRequest.m_ToolResults.begin(), aRequest.m_ToolResults.end(),
            [&]( const AI_TOOL_CALL_RECORD& aResult )
            {
                return registry.Find( aResult.m_ToolName ) != nullptr;
            } );
}


class NEXT_ACTION_SCRIPTED_PYTHON_WORKER : public AI_PYTHON_WORKER
{
public:
    using RESULT_FACTORY = std::function<AI_PYTHON_SCRIPT_RESULT(
            const AI_EXECUTION_SESSION&, const AI_PYTHON_SCRIPT_REQUEST& )>;

    explicit NEXT_ACTION_SCRIPTED_PYTHON_WORKER( AI_PYTHON_SCRIPT_RESULT aResult ) :
            m_Result( std::move( aResult ) )
    {
    }

    explicit NEXT_ACTION_SCRIPTED_PYTHON_WORKER( RESULT_FACTORY aFactory ) :
            m_ResultFactory( std::move( aFactory ) )
    {
    }

    bool IsConnected() const override { return true; }

    AI_PYTHON_SCRIPT_RESULT RunScript( const AI_EXECUTION_SESSION& aSession,
                                   const AI_PYTHON_SCRIPT_REQUEST& aRequest ) override
    {
        ++m_RunCount;
        m_LastSessionId = aSession.SessionId();
        m_LastRequest = aRequest;

        AI_PYTHON_SCRIPT_RESULT result = m_ResultFactory
                ? m_ResultFactory( aSession, aRequest )
                : m_Result;

        if( !result.m_HasSessionContext )
        {
            result.m_HasSessionContext = true;
            result.m_SessionId = aRequest.m_SessionId;
            result.m_BoardId = aRequest.m_BoardId;
            result.m_BaseHash = aRequest.m_BaseHash;
            result.m_Epoch = aRequest.m_Epoch;
        }

        return result;
    }

    AI_PYTHON_SCRIPT_RESULT m_Result;
    RESULT_FACTORY        m_ResultFactory;
    int                   m_RunCount = 0;
    uint64_t              m_LastSessionId = 0;
    AI_PYTHON_SCRIPT_REQUEST m_LastRequest;
};


wxString runScriptArguments( const wxString& aScriptId,
                             size_t aMaxOperationCount = 32 )
{
    nlohmann::json args =
            { { "script", "# " + aScriptId.ToStdString() },
              { "language", "python" },
              { "metadata", { { "script_id", aScriptId.ToStdString() } } },
              { "max_operation_count", aMaxOperationCount } };

    return wxString::FromUTF8( args.dump().c_str() );
}


AI_PYTHON_OPERATION_REQUEST pythonOperation(
        AI_SESSION_OPERATION_KIND aKind, nlohmann::json aArguments )
{
    AI_PYTHON_OPERATION_REQUEST operation;
    operation.m_Kind = aKind;
    operation.m_ArgumentsJson =
            wxString::FromUTF8( aArguments.dump().c_str() );
    return operation;
}


nlohmann::json viaOperationArguments( const std::string& aAlias,
                                      int aX = 1600000,
                                      int aY = 2400000 )
{
    return { { "position", { { "x", aX }, { "y", aY } } },
             { "net", "GND" },
             { "diameter", 600000 },
             { "drill", 300000 },
             { "layer_pair", { { "start", "F.Cu" }, { "end", "B.Cu" } } },
             { "alias", aAlias } };
}


AI_PYTHON_SCRIPT_RESULT nextActionPythonResultWithOperations(
        std::vector<AI_PYTHON_OPERATION_REQUEST> aOperations,
        const wxString& aStepLabel = wxS( "next action scripted operation" ) )
{
    AI_PYTHON_SCRIPT_RESULT result;
    result.m_Ok = true;
    result.m_StepLabel = aStepLabel;
    result.m_SdkName = wxS( "kisurf-ai" );
    result.m_SdkVersion = wxS( "test" );
    result.m_SdkProtocol = wxS( "kisurf.ai.session.v1" );
    result.m_Operations = std::move( aOperations );
    return result;
}


AI_PYTHON_SCRIPT_RESULT nextActionPythonViaResult(
        const std::string& aAlias = "script_via_1" )
{
    return nextActionPythonResultWithOperations(
            { pythonOperation( AI_SESSION_OPERATION_KIND::CreateVia,
                               viaOperationArguments( aAlias ) ) } );
}


AI_PYTHON_SCRIPT_RESULT largeScriptWorkerResult();


nlohmann::json surfacePatchArguments( const std::string& aAlias,
                                      const std::string& aColumn = "class",
                                      const std::string& aValue = "Power" )
{
    nlohmann::json operations = nlohmann::json::array(
            { { { "op", "set_cell" },
                { "row_id", "row.power" },
                { "column_id", aColumn },
                { "value", aValue } } } );

    if( aAlias == "surface_patch_fill_class" )
    {
        operations.push_back(
                { { "op", "set_cell" },
                  { "row_id", "row.gpio" },
                  { "column_id", aColumn },
                  { "value", "GPIO" } } );
    }
    else if( aAlias == "surface_patch_fill_ops" )
    {
        operations = nlohmann::json::array(
                { { { "op", "fill_row" },
                    { "row_id", "row.power" },
                    { "values", { { "class", "Power" }, { "priority", 1 } } } },
                  { { "op", "fill_column" },
                    { "column_id", "class" },
                    { "values",
                      { { "row.gpio", "GPIO" }, { "row.signal", "Signal" } } } },
                  { { "op", "fill_range" },
                    { "cells",
                      nlohmann::json::array(
                              { { { "row_id", "row.power" },
                                  { "column_id", "clearance" },
                                  { "value", "0.15mm" } } } ) } },
                  { { "op", "set_property" },
                    { "property_id", "default_clearance" },
                    { "value", "0.20mm" } } } );
    }

    return { { "surface_id", "board_setup.clearance" },
             { "table_id", "clearance.rules" },
             { "expected_surface_revision", 17 },
             { "expected_schema_version", "net-class-v1" },
             { "expected_selection_fingerprint", "cell:row.power:class" },
             { "expected_overlap_set",
               nlohmann::json::array( { "row.power", "row.gpio" } ) },
             { "target_scope",
               { { "kind", "column" },
                 { "panel_id", "board_setup.clearance" },
                 { "surface_id", "board_setup.clearance" },
                 { "table_id", "clearance.rules" },
                 { "column", aColumn } } },
             { "patch",
               { { "kind", "SurfacePatch" },
                 { "operations", std::move( operations ) } } },
             { "alias", aAlias } };
}


AI_PYTHON_SCRIPT_RESULT defaultNextActionScriptWorkerResult(
        const AI_EXECUTION_SESSION&, const AI_PYTHON_SCRIPT_REQUEST& aRequest )
{
    const std::string scriptId = aRequest.m_ScriptId.ToStdString();

    if( scriptId == "large-script-output-plan" )
        return largeScriptWorkerResult();

    if( scriptId.rfind( "budget_via_", 0 ) == 0 )
    {
        const size_t sep = scriptId.find( ':' );
        const std::string alias = sep == std::string::npos
                                          ? scriptId
                                          : scriptId.substr( 0, sep );
        int x = 1600000;

        if( sep != std::string::npos )
        {
            try
            {
                x = std::stoi( scriptId.substr( sep + 1 ) );
            }
            catch( ... )
            {
            }
        }

        return nextActionPythonResultWithOperations(
                { pythonOperation( AI_SESSION_OPERATION_KIND::CreateVia,
                                   viaOperationArguments( alias, x ) ) } );
    }

    if( scriptId == "rollback_probe_via" )
    {
        return nextActionPythonResultWithOperations(
                { pythonOperation( AI_SESSION_OPERATION_KIND::CreateVia,
                                   viaOperationArguments( "rollback_probe_via" ) ),
                  pythonOperation( AI_SESSION_OPERATION_KIND::Unknown,
                                   nlohmann::json::object() ) } );
    }

    if( scriptId == "route_subject" )
    {
        return nextActionPythonResultWithOperations(
                { pythonOperation(
                        AI_SESSION_OPERATION_KIND::CreateTrackPolyline,
                        { { "points",
                            nlohmann::json::array(
                                    { { { "x", 1000000 }, { "y", 1000000 } },
                                      { { "x", 1800000 }, { "y", 1000000 } } } ) },
                          { "layer", "F.Cu" },
                          { "net", "GND" },
                          { "width", 150000 },
                          { "alias", "route_subject" } } ) } );
    }

    if( scriptId.rfind( "replacement_path", 0 ) == 0 )
    {
        return nextActionPythonResultWithOperations(
                { pythonOperation( AI_SESSION_OPERATION_KIND::DeleteItems,
                                   { { "filter",
                                       { { "alias",
                                           "route_subject:segment:0" } } } } ),
                  pythonOperation(
                          AI_SESSION_OPERATION_KIND::CreateTrackPolyline,
                          { { "points",
                              nlohmann::json::array(
                                      { { { "x", 1000000 }, { "y", 1000000 } },
                                        { { "x", 1400000 }, { "y", 1200000 } },
                                        { { "x", 1800000 }, { "y", 1400000 } } } ) },
                            { "layer", "F.Cu" },
                            { "net", "GND" },
                            { "width", 150000 },
                            { "alias", "replace_path_polyline" },
                            { "validation_hint",
                              "run_validate_hidden_attempt_before_publish" } } ) } );
    }

    if( scriptId.rfind( "surface_patch", 0 ) == 0 )
    {
        const std::string column =
                scriptId.find( "wrong_column" ) != std::string::npos
                        ? "clearance"
                        : "class";
        const std::string value =
                scriptId.find( "revised" ) != std::string::npos
                        ? "HighPower"
                        : scriptId.find( "wrong_column" ) != std::string::npos
                                  ? "0.20mm"
                                  : "Power";

        return nextActionPythonResultWithOperations(
                { pythonOperation( AI_SESSION_OPERATION_KIND::ApplySurfacePatch,
                                   surfacePatchArguments( scriptId, column,
                                                          value ) ) } );
    }

    if( scriptId == "script_before_failure" )
        return nextActionPythonViaResult( "script_before_failure" );

    if( scriptId == "invalid_rollback_via" )
        return nextActionPythonViaResult( "invalid_rollback_via" );

    if( scriptId == "edit_via_1" )
        return nextActionPythonViaResult( "edit_via_1" );

    return nextActionPythonViaResult( scriptId.empty() ? "script_via_1"
                                                       : scriptId );
}


NEXT_ACTION_SCRIPTED_PYTHON_WORKER& defaultNextActionScriptWorker()
{
    static NEXT_ACTION_SCRIPTED_PYTHON_WORKER worker{
            NEXT_ACTION_SCRIPTED_PYTHON_WORKER::RESULT_FACTORY(
                    defaultNextActionScriptWorkerResult ) };
    return worker;
}


void attachDefaultNextActionScriptWorker( AI_NEXT_ACTION_RUNTIME& aRuntime )
{
    aRuntime.SetPythonWorker( &defaultNextActionScriptWorker() );
}


wxString uniqueNextActionPromptTracePath( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "kst" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetFullName( wxString::Format(
            wxS( "kisurf_next_action_prompt_trace_%s_%lu.jsonl" ),
            aSuffix,
            static_cast<unsigned long>( wxGetProcessId() ) ) );

    if( wxFileExists( path.GetFullPath() ) )
        wxRemoveFile( path.GetFullPath() );

    return path.GetFullPath();
}


wxString uniqueNextActionArtifactManifestPath( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "ksa" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetFullName( wxString::Format(
            wxS( "kisurf_next_action_artifacts_%s_%lu.jsonl" ),
            aSuffix,
            static_cast<unsigned long>( wxGetProcessId() ) ) );

    if( wxFileExists( path.GetFullPath() ) )
        wxRemoveFile( path.GetFullPath() );

    return path.GetFullPath();
}


wxString uniqueNextActionSessionDirectory( const wxString& aSuffix )
{
    wxString base = wxFileName::CreateTempFileName( wxS( "ksn" ) );

    if( wxFileExists( base ) )
        wxRemoveFile( base );

    wxFileName path( base );
    path.SetFullName( wxString::Format(
            wxS( "kisurf_next_action_sessions_%s_%lu" ),
            aSuffix,
            static_cast<unsigned long>( wxGetProcessId() ) ) );

    if( wxDirExists( path.GetFullPath() ) )
        wxFileName::Rmdir( path.GetFullPath(), wxPATH_RMDIR_RECURSIVE );

    return path.GetFullPath();
}


AI_VISUAL_SNAPSHOT makeValidationIssueSourceVisualSnapshot()
{
    wxImage image( 96, 64 );
    image.SetRGB( wxRect( 0, 0, 96, 64 ), 245, 245, 245 );
    image.SetRGB( wxRect( 30, 20, 16, 12 ), 220, 48, 48 );

    AI_VISUAL_SNAPSHOT snapshot = MakeAiVisualSnapshotFromImage(
            image, wxS( "pcbnew.canvas.annotated_roi" ) );
    snapshot.m_FrameId = wxS( "frame-validation-source" );
    snapshot.m_FrameKind = wxS( "annotated_roi" );
    snapshot.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-validation-source\","
                 "\"frame_kind\":\"annotated_roi\","
                 "\"pixel_world_transform\":{"
                 "\"world_origin\":{\"x\":1000,\"y\":2000},"
                 "\"world_x_per_pixel_x\":10,"
                 "\"world_x_per_pixel_y\":0,"
                 "\"world_y_per_pixel_x\":0,"
                 "\"world_y_per_pixel_y\":10},"
                 "\"anchors\":[{\"anchor_id\":\"near-pad-A\","
                 "\"object_id\":\"pad-A\","
                 "\"handle\":\"handle-pad-A\","
                 "\"pixel_bounds\":{\"left\":28,\"top\":18,"
                 "\"right\":48,\"bottom\":36},"
                 "\"world_bounds\":{\"left\":1280,\"top\":2180,"
                 "\"right\":1480,\"bottom\":2360}}]}" );
    return snapshot;
}


class SCRIPTED_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    explicit SCRIPTED_NEXT_ACTION_PROVIDER(
            std::deque<wxString> aBodies,
            bool aAttachDefaultCandidateToolResult = true ) :
            m_Bodies( std::move( aBodies ) ),
            m_AttachDefaultCandidateToolResult( aAttachDefaultCandidateToolResult )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "scripted next action" );

        if( m_Bodies.empty() )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
            return response;
        }

        response.m_Body = m_Bodies.front();
        m_Bodies.pop_front();

        if( m_AttachDefaultCandidateToolResult )
            requestCandidates( aRequest, response );

        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    std::deque<wxString>             m_Bodies;
    bool                             m_AttachDefaultCandidateToolResult = true;
};


class RUNTIME_PREVIEW_RECORDING_ADAPTER : public AI_PREVIEW_ADAPTER
{
public:
    void BeginPreview( uint64_t aPreviewId ) override
    {
        m_BeginIds.push_back( aPreviewId );
    }

    void ShowObject( uint64_t aPreviewId, const AI_OBJECT_REF& aObject ) override
    {
        m_ObjectPreviewIds.push_back( aPreviewId );
        m_Objects.push_back( aObject );
    }

    void ShowOperation( uint64_t aPreviewId,
                        const AI_SUGGESTION_OPERATION& aOperation ) override
    {
        wxUnusedVar( aOperation );
        m_OperationPreviewIds.push_back( aPreviewId );
    }

    void ShowOverlay( uint64_t aPreviewId,
                      const AI_PREVIEW_ITEM_OVERLAY& aOverlay ) override
    {
        m_OverlayPreviewIds.push_back( aPreviewId );
        m_Overlays.push_back( aOverlay );
    }

    void ClearPreview( uint64_t aPreviewId ) override
    {
        m_ClearIds.push_back( aPreviewId );
    }

    std::vector<uint64_t>                m_BeginIds;
    std::vector<uint64_t>                m_ObjectPreviewIds;
    std::vector<uint64_t>                m_OperationPreviewIds;
    std::vector<uint64_t>                m_OverlayPreviewIds;
    std::vector<uint64_t>                m_ClearIds;
    std::vector<AI_OBJECT_REF>           m_Objects;
    std::vector<AI_PREVIEW_ITEM_OVERLAY> m_Overlays;
};


class TOOL_CALLING_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    explicit TOOL_CALLING_NEXT_ACTION_PROVIDER(
            wxString aValidationArgumentsJson = wxS( "{\"level\":\"drc_lite\"}" ) ) :
            m_ValidationArgumentsJson( std::move( aValidationArgumentsJson ) )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "tool calling next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need observation facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_observation" );
                call.m_ToolName = wxS( "observation_read" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"reason_code\":\"tool_result_supported\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need validation facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = m_ValidationArgumentsJson;
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = wxS( "{\"decision_kind\":\"publish\","
                                  "\"reason_code\":\"tool_review_passed\","
                                  "\"review_basis\":{\"render_valid\":true,"
                                  "\"validation_passed\":true,"
                                  "\"budget_within_limits\":true,"
                                  "\"self_review_passed\":true}}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    wxString                         m_ValidationArgumentsJson;
};


class OBSERVATION_READING_WAIT_PROVIDER : public AI_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "observation reading next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision
            && aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Need the work-state observation." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_observation" );
            call.m_ToolName = wxS( "observation_read" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"wait\","
                              "\"reason_code\":\"packet_probe\"}" );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class LONG_DECISION_TOOL_LOOP_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "long decision tool loop next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            if( aRequest.m_ToolResults.size() >= 13 )
            {
                response.m_Body = wxS( "{\"decision_kind\":\"wait\","
                                      "\"reason_code\":\"observation_complete\"}" );
                return response;
            }

            const size_t nextCallIndex = aRequest.m_ToolResults.size() + 1;

            response.m_Body = wxS( "Need another observation tool call." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxString::Format(
                    wxS( "call_observation_%llu" ),
                    static_cast<unsigned long long>( nextCallIndex ) );
            call.m_ToolName = wxS( "observation_read" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class LONG_REVIEW_TOOL_LOOP_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "long review tool loop" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.size() >= 10 )
            {
                response.m_Body = publishReview();
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();

            const size_t nextCallIndex = aRequest.m_ToolResults.size() + 1;

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxString::Format(
                    wxS( "call_review_observation_%llu" ),
                    static_cast<unsigned long long>( nextCallIndex ) );
            call.m_ToolName = wxS( "observation_read" );
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class RENDER_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    explicit RENDER_TOOL_NEXT_ACTION_PROVIDER( wxString aRenderArgumentsJson ) :
            m_RenderArgumentsJson( std::move( aRenderArgumentsJson ) )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "render tool next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need requested render facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_requested" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = m_RenderArgumentsJson;
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    wxString                         m_RenderArgumentsJson;
};


class LARGE_UNKNOWN_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "large unknown tool next action" );

        if( aRequest.m_RequestKind != AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Need oversized unknown tool failure." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_large_unknown" );

            wxString toolName = wxS( "unknown_tool_" );

            for( int i = 0; i < 70000; ++i )
                toolName << wxS( "x" );

            call.m_ToolName = toolName;
            call.m_ArgumentsJson = wxS( "{}" );
            response.m_ToolCalls.push_back( call );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\","
                              "\"reason_code\":\"large_tool_result_archived\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


AI_PYTHON_SCRIPT_RESULT largeScriptWorkerResult()
{
    std::vector<AI_PYTHON_OPERATION_REQUEST> operations;

    for( int i = 0; i < 7; ++i )
    {
        std::string alias = "script_output_via_" + std::to_string( i ) + "_";
        alias.append( 10000, 's' );

        operations.push_back(
                pythonOperation(
                        AI_SESSION_OPERATION_KIND::CreateVia,
                        { { "position",
                            { { "x", 1000 + i * 100 }, { "y", 2000 } } },
                          { "net", "GND" },
                          { "diameter", 600 },
                          { "drill", 300 },
                          { "layer_pair",
                            { { "top", "F.Cu" }, { "bottom", "B.Cu" } } },
                          { "alias", alias } } ) );
    }

    return nextActionPythonResultWithOperations(
            std::move( operations ), wxS( "large-script-output-plan" ) );
}


wxString replacementPathScriptPlanArguments( const std::string& aHandleJson,
                                            bool aRequiresValidationBeforePublish )
{
    nlohmann::json handle = nlohmann::json::parse( aHandleJson, nullptr, false );

    if( handle.is_discarded() || !handle.is_object() )
        handle = nlohmann::json::object( { { "handle", "track-old-1" } } );

    nlohmann::json polylineMetadata = {
        { "source_tool", "script.replacement_path_plan" }
    };

    if( aRequiresValidationBeforePublish )
    {
        polylineMetadata["validation_hint"] =
                "run_validate_hidden_attempt_before_publish";
        polylineMetadata["source_tool"] =
                "script.constraint_aware_reroute_plan";
    }

    nlohmann::json operations = nlohmann::json::array(
            { { { "kind", "pcb.delete_items" },
                { "arguments",
                  { { "handles", nlohmann::json::array( { handle } ) },
                    { "metadata",
                      { { "source_tool", "script.replacement_path_plan" } } } } } },
              { { "kind", "pcb.create_track_polyline" },
                { "arguments",
                  { { "points",
                      nlohmann::json::array(
                              { { { "x", 1000000 }, { "y", 1000000 } },
                                { { "x", 1400000 }, { "y", 1250000 } },
                                { { "x", 1800000 }, { "y", 1000000 } } } ) },
                    { "layer", "F.Cu" },
                    { "net", "GND" },
                    { "width", 150000 },
                    { "alias", "replace_path_polyline" },
                    { "metadata", std::move( polylineMetadata ) } } } } } );

    nlohmann::json args = {
        { "plan", { { "operations", std::move( operations ) } } },
        { "max_steps", 4 },
        { "plan_id", aRequiresValidationBeforePublish
                             ? "constraint-aware-reroute-script-plan"
                             : "replacement-path-script-plan" }
    };

    return wxString::FromUTF8( args.dump().c_str() );
}


class LARGE_SCRIPT_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "large script tool next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"large_script_output_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview
            && aRequest.m_ToolResults.empty() )
        {
            response.m_Body = wxS( "Need oversized script output." );

            AI_TOOL_CALL_RECORD call;
            call.m_RequestId = aRequest.m_RequestId;
            call.m_ToolCallId = wxS( "call_large_script" );
            call.m_ToolName = wxS( "kisurf_run_script" );
            call.m_ArgumentsJson =
                    runScriptArguments( wxS( "large-script-output-plan" ), 7 );
            response.m_ToolCalls.push_back( call );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\","
                              "\"reason_code\":\"large_script_output_archived\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER( wxString aToolName,
                                                       wxString aArgumentsJson ) :
            m_ToolName( std::move( aToolName ) ),
            m_ArgumentsJson( std::move( aArgumentsJson ) )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "invalid review tool argument next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need runtime tool facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_invalid_review_tool" );
                call.m_ToolName = m_ToolName;
                call.m_ArgumentsJson = m_ArgumentsJson;
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = wxS( "{\"decision_kind\":\"abandon\","
                                  "\"reason_code\":\"invalid_tool_result_seen\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    wxString                         m_ToolName;
    wxString                         m_ArgumentsJson;
};




class APPLY_CANDIDATE_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "apply candidate tool next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"apply_candidate_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need explicit hidden mutation facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_apply_candidate" );
                call.m_ToolName = wxS( "shadow_apply_candidate" );
                call.m_ArgumentsJson = wxS( "{\"candidate_index\":0}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class BOUNDED_SCRIPT_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "bounded script tool next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"bounded_script_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class REVIEW_TOOL_ERROR_AFTER_EXECUTED_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Title = wxS( "decision before review failure" );
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"review_failure_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Title = wxS( "review requests hidden mutation" );
                response.m_Body = wxS( "Need hidden mutation facts before failure." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_before_failure" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_before_failure" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Outcome = AI_PROVIDER_OUTCOME::Failed;
            response.m_Title = wxS( "AI Provider Error" );
            response.m_Body = wxS( "AI provider request failed after hidden mutation." );
            response.m_ProviderTraceJson =
                    wxS( "{\"retry_history\":[{\"reason\":\"transient_gateway\","
                         "\"action\":\"failed_after_retry\"}]}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Title = wxS( "unexpected" );
        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class FAILING_BOUNDED_SCRIPT_TOOL_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "failing bounded script tool next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"failing_bounded_script_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need failed bounded script facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_failing_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "rollback_probe_via" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class MUTATION_BUDGET_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "mutation budget next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"mutation_budget_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.size() < 8 )
            {
                const unsigned long long index =
                        static_cast<unsigned long long>(
                                aRequest.m_ToolResults.size() + 1 );
                const unsigned long long x = 1600000 + index * 100000;

                response.m_Body = wxS( "Need another bounded script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId =
                        wxString::Format( wxS( "call_script_plan_%llu" ),
                                          index );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments(
                                wxString::Format( wxS( "budget_via_%llu:%llu" ),
                                                  index, x ),
                                1 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class FACT_TOOL_BUDGET_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    FACT_TOOL_BUDGET_NEXT_ACTION_PROVIDER( wxString aToolName,
                                           wxString aToolCallPrefix,
                                           wxString aArgumentsJson ) :
            m_ToolName( std::move( aToolName ) ),
            m_ToolCallPrefix( std::move( aToolCallPrefix ) ),
            m_ArgumentsJson( std::move( aArgumentsJson ) )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "fact tool budget next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"fact_tool_budget_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.size() < 4 )
            {
                const unsigned long long index =
                        static_cast<unsigned long long>(
                                aRequest.m_ToolResults.size() + 1 );

                response.m_Body = wxS( "Need another hidden fact tool call." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId =
                        m_ToolCallPrefix
                        + wxString::Format( wxS( "_%llu" ), index );
                call.m_ToolName = m_ToolName;
                call.m_ArgumentsJson = m_ArgumentsJson;
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    wxString                         m_ToolName;
    wxString                         m_ToolCallPrefix;
    wxString                         m_ArgumentsJson;
};


class SURFACE_PATCH_SCRIPT_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "surface patch script next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body =
                    wxS( "{\"decision_kind\":\"attempt\","
                         "\"opportunity_type\":\"structured_surface\","
                         "\"selected_candidate_index\":0,"
                         "\"target_scope\":{\"kind\":\"column\","
                         "\"panel_id\":\"board_setup.clearance\","
                         "\"surface_id\":\"board_setup.clearance\","
                         "\"table_id\":\"clearance.rules\","
                         "\"column\":\"class\"},"
                         "\"reason_code\":\"surface_patch_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need SurfacePatch lowering facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_surface_patch" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "surface_patch_fill_class" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_RETRY_REVIEW_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script retry review next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"reason_code\":\"script_retry_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_UserText.Contains( wxS( "\"previous_attempts\"" ) ) )
            {
                response.m_Body = publishReview();
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need script attempt facts before retry." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = wxS( "{\"decision_kind\":\"rollback_retry\","
                                  "\"reason_code\":\"inspect_script_result_on_retry\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    bool m_StartWithWorkerError = false;
    bool m_BatchChecks = false;
    bool m_ReviewGridDiffOnly = false;

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "surface patch then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body =
                    wxS( "{\"decision_kind\":\"attempt\","
                         "\"opportunity_type\":\"structured_surface\","
                         "\"selected_candidate_index\":0,"
                         "\"target_scope\":{\"kind\":\"column\","
                         "\"panel_id\":\"board_setup.clearance\","
                         "\"surface_id\":\"board_setup.clearance\","
                         "\"table_id\":\"clearance.rules\","
                         "\"column\":\"class\"},"
                         "\"reason_code\":\"surface_patch_render_probe\"}" );
            if( m_ReviewGridDiffOnly )
            {
                auto decision = nlohmann::json::parse( AiTestUtf8( response.m_Body ) );
                decision.erase( "selected_candidate_index" );
                response.m_Body = wxString::FromUTF8( decision.dump() );
                return response;
            }
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need SurfacePatch lowering facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = m_StartWithWorkerError ? wxS( "bad_script" ) : wxS( "call_surface_patch" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( m_StartWithWorkerError ? wxS( "bad_script" ) : wxS( "surface_patch_fill_class" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            const auto count = aRequest.m_ToolResults.size() - ( m_StartWithWorkerError ? 1 : 0 );
            if( count == 0 )
            {
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "corrected_script" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson = runScriptArguments( wxS( "surface_patch_fill_class" ), 4 );
                response.m_ToolCalls.push_back( call );
                return response;
            }
            if( count == 1 && !m_ReviewGridDiffOnly )
            {
                response.m_Body = wxS( "Need structured surface render facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_surface_patch" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                if( !m_BatchChecks )
                {
                    requestCandidates( aRequest, response );
                    return response;
                }
            }

            if( ( count == 2 && !m_ReviewGridDiffOnly )
                || ( count == 1 && ( m_BatchChecks || m_ReviewGridDiffOnly ) ) )
            {
                response.m_Body = wxS( "Need validation facts after structured surface render." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_surface_patch" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SURFACE_PATCH_FILL_OPS_THEN_RENDER_NEXT_ACTION_PROVIDER :
        public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "surface patch fill ops then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body =
                    wxS( "{\"decision_kind\":\"attempt\","
                         "\"opportunity_type\":\"structured_surface\","
                         "\"selected_candidate_index\":0,"
                         "\"target_scope\":{\"kind\":\"surface\","
                         "\"panel_id\":\"board_setup.clearance\","
                         "\"surface_id\":\"board_setup.clearance\"},"
                         "\"reason_code\":\"surface_patch_fill_ops_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need batch SurfacePatch lowering facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_surface_patch_fill_ops" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "surface_patch_fill_ops" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need rendered batch SurfacePatch facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_surface_patch_fill_ops" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Need validation facts after batch render." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_surface_patch_fill_ops" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SURFACE_PATCH_WRONG_COLUMN_THEN_RENDER_NEXT_ACTION_PROVIDER :
        public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "surface patch wrong column next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body =
                    wxS( "{\"decision_kind\":\"attempt\","
                         "\"opportunity_type\":\"structured_surface\","
                         "\"selected_candidate_index\":0,"
                         "\"target_scope\":{\"kind\":\"column\","
                         "\"panel_id\":\"board_setup.clearance\","
                         "\"surface_id\":\"board_setup.clearance\","
                         "\"table_id\":\"clearance.rules\","
                         "\"column\":\"class\"},"
                         "\"reason_code\":\"surface_patch_wrong_column_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need mismatched SurfacePatch facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_wrong_surface_patch" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "surface_patch_wrong_column" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need rendered mismatched SurfacePatch facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_wrong_surface_patch" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SURFACE_PATCH_REVISE_THEN_RENDER_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "surface patch revise then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body =
                    wxS( "{\"decision_kind\":\"attempt\","
                         "\"opportunity_type\":\"structured_surface\","
                         "\"selected_candidate_index\":0,"
                         "\"target_scope\":{\"kind\":\"column\","
                         "\"panel_id\":\"board_setup.clearance\","
                         "\"surface_id\":\"board_setup.clearance\","
                         "\"table_id\":\"clearance.rules\","
                         "\"column\":\"class\"},"
                         "\"reason_code\":\"surface_patch_revise_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need initial SurfacePatch facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_surface_patch_initial" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "surface_patch_initial" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need revised SurfacePatch facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_surface_patch_revised" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "surface_patch_revised" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Need value-aware surface diff render facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_surface_patch_revision" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class ROUTING_CREATE_BUS_SEGMENTS_THEN_RENDER_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "routing create bus segments then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"routing\","
                                  "\"selected_candidate_index\":0,"
                                  "\"declared_layer\":\"F.Cu\","
                                  "\"reason_code\":\"routing_bus_edit_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need routing bus edit facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_routing_bus_edit" );
                call.m_ToolName = wxS( "routing_create_bus_segments" );
                call.m_ArgumentsJson =
                        wxS( "{\"segments\":["
                             "{\"start\":{\"x\":1000000,\"y\":1000000},"
                             "\"end\":{\"x\":2200000,\"y\":1000000},"
                             "\"net\":\"D0\"},"
                             "{\"start\":{\"x\":1000000,\"y\":1250000},"
                             "\"end\":{\"x\":2200000,\"y\":1250000},"
                             "\"net\":\"D1\"}],"
                             "\"layer\":\"F.Cu\","
                             "\"width\":150000,"
                             "\"alias\":\"routing_bus_edit\"}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need rendered routing bus facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_routing_bus_edit" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class ROUTING_CANDIDATE_PLAN_THEN_SCRIPT_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    explicit ROUTING_CANDIDATE_PLAN_THEN_SCRIPT_NEXT_ACTION_PROVIDER(
            bool aUseConstraintAwareCandidate = false,
            bool aValidateBeforePublish = false ) :
            m_UseConstraintAwareCandidate( aUseConstraintAwareCandidate ),
            m_ValidateBeforePublish( aValidateBeforePublish )
    {
    }

    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "routing candidate plan then script next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"routing\","
                                  "\"selected_candidate_index\":0,"
                                  "\"declared_net\":\"GND\","
                                  "\"declared_layer\":\"F.Cu\","
                                  "\"reason_code\":\"routing_candidate_plan_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Create a route item before asking for a replacement plan." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_create_route_subject" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "route_subject" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Run the replacement path bounded script plan." );

                nlohmann::json subjectResult =
                        toolResultPayloadJson( aRequest.m_ToolResults.front() );
                nlohmann::json handle =
                        subjectResult["session_journal"]["operations"].back()
                                     ["created_handles"].front();

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_execute_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments(
                                m_UseConstraintAwareCandidate
                                        ? wxS( "replacement_path_constraint" )
                                        : wxS( "replacement_path" ),
                                4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Render the replacement path result." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 3 && m_ValidateBeforePublish )
            {
                response.m_Body = wxS( "Validate the hinted constraint-aware replacement path." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_candidate_plan" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson =
                        wxS( "{\"level\":\"drc_lite\",\"scope\":\"affected_area\"}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
    bool                             m_UseConstraintAwareCandidate = false;
    bool                             m_ValidateBeforePublish = false;
};


class CONSTRAINT_REROUTE_VALIDATE_BEFORE_EXECUTE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title =
                wxS( "constraint reroute validate before execute next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"routing\","
                                  "\"selected_candidate_index\":0,"
                                  "\"declared_net\":\"GND\","
                                  "\"declared_layer\":\"F.Cu\","
                                  "\"reason_code\":\"stale_validation_order_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Create a route item before constraint reroute." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_create_route_subject" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "route_subject" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Validate too early, before executing the candidate plan." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_before_candidate_plan" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson =
                        wxS( "{\"level\":\"drc_lite\",\"scope\":\"affected_area\"}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body =
                        wxS( "Execute the candidate plan after the validation." );

                nlohmann::json subjectResult =
                        toolResultPayloadJson( aRequest.m_ToolResults.front() );
                nlohmann::json handle =
                        subjectResult["session_journal"]["operations"].back()
                                     ["created_handles"].front();

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_execute_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "replacement_path_constraint" ),
                                            4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 3 )
            {
                response.m_Body = wxS( "Render the post-validation mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_stale_validation" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class CONSTRAINT_REROUTE_EXECUTE_THEN_ROLLBACK_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "constraint reroute execute then rollback next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"routing\","
                                  "\"selected_candidate_index\":0,"
                                  "\"declared_net\":\"GND\","
                                  "\"declared_layer\":\"F.Cu\","
                                  "\"reason_code\":\"hinted_mutation_rollback_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Create a route subject before rollback probe." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_create_route_subject" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "route_subject" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Execute the hinted candidate plan." );

                nlohmann::json subjectResult =
                        toolResultPayloadJson( aRequest.m_ToolResults.front() );
                nlohmann::json handle =
                        subjectResult["session_journal"]["operations"].back()
                                     ["created_handles"].front();

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_execute_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "replacement_path_constraint" ),
                                            4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Rollback the hinted candidate plan." );

                nlohmann::json scriptResult =
                        toolResultPayloadJson( aRequest.m_ToolResults.at( 1 ) );
                const uint64_t checkpointId =
                        scriptResult.value( "checkpoint_id", 0ULL );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_rollback_candidate_plan" );
                call.m_ToolName = wxS( "rollback_attempt" );
                call.m_ArgumentsJson = wxString::Format(
                        wxS( "{\"checkpoint_id\":%llu,"
                             "\"tool_call_id\":\"call_execute_candidate_plan\"}" ),
                        static_cast<unsigned long long>( checkpointId ) );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 3 )
            {
                response.m_Body = wxS( "Render after rolling back the hinted plan." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_candidate_rollback" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class CONSTRAINT_REROUTE_RENDER_BEFORE_EXECUTE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title =
                wxS( "constraint reroute render before execute next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"routing\","
                                  "\"selected_candidate_index\":0,"
                                  "\"declared_net\":\"GND\","
                                  "\"declared_layer\":\"F.Cu\","
                                  "\"reason_code\":\"stale_render_order_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Create a route subject before render-order probe." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_create_route_subject" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "route_subject" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Render too early, before executing the candidate plan." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_before_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body =
                        wxS( "Execute the candidate plan after the render." );

                nlohmann::json subjectResult =
                        toolResultPayloadJson( aRequest.m_ToolResults.front() );
                nlohmann::json handle =
                        subjectResult["session_journal"]["operations"].back()
                                     ["created_handles"].front();

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_execute_candidate_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "replacement_path_constraint" ),
                                            4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 3 )
            {
                response.m_Body = wxS( "Validate the post-render mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_stale_render" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson =
                        wxS( "{\"level\":\"drc_lite\",\"scope\":\"affected_area\"}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_THEN_RENDER_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"script_then_render_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need render facts after the script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_script" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_RENDER_PUBLISH_GATE_VALIDATE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script render publish gate validate next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"reason_code\":\"gate_feedback_probe\"}" );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            const bool hasGateFeedback = requestHasPreviewGateFeedbackReason(
                    aRequest, "validation_freshness_failed" );
            bool hasValidation = false;

            for( const AI_TOOL_CALL_RECORD& result : aRequest.m_ToolResults )
            {
                if( result.m_ToolName == wxS( "validate_hidden_attempt" ) )
                    hasValidation = true;
            }

            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need render facts after the script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_script" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( hasGateFeedback && !hasValidation )
            {
                response.m_Body =
                        wxS( "Gate feedback requires validation after the script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_gate_feedback" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class VALIDATION_GATE_RECOVERY_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "validation gate recovery next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"reason_code\":\"validation_gate_recovery_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            const bool hasGateFeedback = requestHasPreviewGateFeedbackReason(
                    aRequest, "validation_gate_failed" );
            bool hasValidation = false;

            for( const AI_TOOL_CALL_RECORD& result : aRequest.m_ToolResults )
            {
                if( result.m_ToolName == wxS( "validate_hidden_attempt" ) )
                    hasValidation = true;
            }

            if( hasGateFeedback && !hasValidation )
            {
                response.m_Body =
                        wxS( "Gate feedback requires validation recovery evidence." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_validation_gate" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( hasValidation )
            {
                response.m_Body = publishReview();
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body =
                    wxS( "{\"decision_kind\":\"publish\","
                         "\"reason_code\":\"validation_gate_is_recoverable\","
                         "\"recoverable_gate_failures\":[\"validation_gate_failed\"],"
                         "\"review_basis\":{\"render_valid\":true,"
                         "\"validation_passed\":true,"
                         "\"budget_within_limits\":true,"
                         "\"self_review_passed\":true}}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class RENDER_GATE_RECOVERY_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "render gate recovery next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"reason_code\":\"render_gate_recovery_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            const bool hasGateFeedback = requestHasPreviewGateFeedbackReason(
                    aRequest, "render_gate_failed" );
            bool hasRender = false;

            for( const AI_TOOL_CALL_RECORD& result : aRequest.m_ToolResults )
            {
                if( result.m_ToolName == wxS( "kisurf_get_board_view" ) )
                    hasRender = true;
            }

            if( hasGateFeedback && !hasRender )
            {
                response.m_Body =
                        wxS( "Gate feedback requires render recovery evidence." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_render_gate" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( hasRender )
            {
                response.m_Body = publishReview();
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body =
                    wxS( "{\"decision_kind\":\"publish\","
                         "\"reason_code\":\"render_gate_is_recoverable\","
                         "\"recoverable_gate_failures\":[\"render_gate_failed\"],"
                         "\"review_basis\":{\"render_valid\":true,"
                         "\"validation_passed\":true,"
                         "\"budget_within_limits\":true,"
                         "\"self_review_passed\":true}}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_PUBLISH_GATE_RENDER_VALIDATE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script publish gate render validate next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"sequential_gate_feedback_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            bool hasRender = false;
            bool hasValidation = false;

            for( const AI_TOOL_CALL_RECORD& result : aRequest.m_ToolResults )
            {
                if( result.m_ToolName == wxS( "kisurf_get_board_view" ) )
                    hasRender = true;

                if( result.m_ToolName == wxS( "validate_hidden_attempt" ) )
                    hasValidation = true;
            }

            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            const bool latestFeedbackNeedsRender =
                    requestHasPreviewGateFeedbackReason(
                            aRequest, "render_freshness_failed" );
            const bool latestFeedbackNeedsValidation =
                    requestHasPreviewGateFeedbackReason(
                            aRequest, "validation_freshness_failed" );

            if( latestFeedbackNeedsRender && !hasRender )
            {
                response.m_Body = wxS( "Gate feedback requires render after mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_gate_feedback" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( latestFeedbackNeedsValidation && !latestFeedbackNeedsRender
                && hasRender && !hasValidation )
            {
                response.m_Body =
                        wxS( "Gate feedback requires validation after render." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_gate_feedback" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class EDIT_THEN_RENDER_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "edit then render next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"edit_then_render_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need edit execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_edit_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "edit_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need render facts after the edit mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_edit" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_THEN_VALIDATE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script then validate next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"script_then_validate_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Need validation facts after the script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_script" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Need render facts after the script mutation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_render_after_script" );
                call.m_ToolName = wxS( "kisurf_get_board_view" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class SCRIPT_ROLLBACK_VALIDATE_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );

        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "script rollback validate next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0,"
                                  "\"reason_code\":\"script_rollback_validate_probe\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Rollback the script batch before validation." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_rollback_script" );
                call.m_ToolName = wxS( "rollback_attempt" );
                call.m_ArgumentsJson =
                        wxS( "{\"checkpoint_id\":1,"
                             "\"tool_call_id\":\"call_script_plan\"}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 2 )
            {
                response.m_Body = wxS( "Need validation facts after rollback." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_validate_after_rollback" );
                call.m_ToolName = wxS( "validate_hidden_attempt" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = publishReview();
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class INVALID_ROLLBACK_AFTER_SCRIPT_NEXT_ACTION_PROVIDER : public KI_TEST::CANDIDATE_QUERY_PROVIDER
{
public:
    AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
    {
        ++m_CallCount;
        m_Requests.push_back( aRequest );
        AI_PROVIDER_RESPONSE response;
        response.m_RequestId = aRequest.m_RequestId;
        response.m_Title = wxS( "invalid rollback after script next action" );

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
        {
            response.m_Body = wxS( "{\"decision_kind\":\"attempt\","
                                  "\"opportunity_type\":\"placement\","
                                  "\"selected_candidate_index\":0}" );
            requestCandidates( aRequest, response );
            return response;
        }

        if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
        {
            if( aRequest.m_ToolResults.empty() )
            {
                response.m_Body = wxS( "Need bounded script plan execution facts." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_script_plan" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson =
                        runScriptArguments( wxS( "invalid_rollback_via" ), 4 );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            if( aRequest.m_ToolResults.size() == 1 )
            {
                response.m_Body = wxS( "Try rollback with invalid JSON." );

                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "call_invalid_rollback" );
                call.m_ToolName = wxS( "rollback_attempt" );
                call.m_ArgumentsJson = wxS( "{" );
                response.m_ToolCalls.push_back( call );
                requestCandidates( aRequest, response );
                return response;
            }

            response.m_Body = wxS( "{\"decision_kind\":\"abandon\","
                                  "\"reason_code\":\"invalid_rollback_result_seen\"}" );
            requestCandidates( aRequest, response );
            return response;
        }

        response.m_Body = wxS( "{\"decision_kind\":\"abandon\"}" );
        requestCandidates( aRequest, response );
        return response;
    }

    int                              m_CallCount = 0;
    std::vector<AI_PROVIDER_REQUEST> m_Requests;
};


class RECORDING_EDIT_ADAPTER : public AI_EDIT_ADAPTER
{
public:
    bool ApplyObject( const AI_OBJECT_REF& aObject ) override
    {
        m_AppliedObjects.push_back( aObject );
        return true;
    }

    std::vector<AI_OBJECT_REF> m_AppliedObjects;
};


class ACCEPT_BLOCKING_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"issue_count\":0,"
                     "\"accept_validation_sufficient\":false,"
                     "\"accept_validation_reason\":\"accept-grade DRC required\"}}" );
        return result;
    }

    int m_RunCount = 0;
};


class INEXACT_ACCEPT_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"level\":\"full_drc\","
                     "\"preview_state_exact\":false,"
                     "\"accept_validation_sufficient\":true,"
                     "\"accept_validation_reason\":\"native result was not exact\"}}" );
        return result;
    }

    int m_RunCount = 0;
};


class SLOW_PREVIEW_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;
        std::this_thread::sleep_for( std::chrono::milliseconds( m_SleepMs ) );

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"issue_count\":0}}" );
        return result;
    }

    int      m_RunCount = 0;
    uint64_t m_SleepMs = 300;
};


class PASSING_SESSION_PREVIEW_SERVICE : public AI_SESSION_PREVIEW_SERVICE, public AI_BOARD_VIEW_SERVICE
{
public:
    AI_SESSION_PREVIEW_RESULT RenderPreview(
            const AI_EXECUTION_SESSION& aSession,
            const wxString& aRenderArgs ) override
    {
        ++m_RenderCount;
        m_RenderArgs.push_back( aRenderArgs.ToStdString() );

        AI_SESSION_PREVIEW_RESULT result;
        result.m_Ok = true;
        result.m_PreviewId = 900 + m_RenderCount;
        result.m_RenderedItemCount = aSession.ShadowBoard().LiveItemCount();
        result.m_ResultJson =
                wxS( "{\"status\":\"preview_rendered\","
                     "\"render_valid\":true,"
                     "\"native_preview\":true}" );
        return result;
    }

    void ClearPreview( uint64_t ) override {}

    AI_BOARD_VIEW_RESULT CaptureBoardView(
            const AI_PROVIDER_REQUEST&,
            const AI_EXECUTION_SESSION* aHiddenSession ) override
    {
        AI_BOARD_VIEW_RESULT result;

        if( !aHiddenSession )
        {
            result.m_ErrorCode = wxS( "missing_hidden_session" );
            result.m_Message = wxS( "A hidden attempt is required." );
            result.m_ResultJson = wxS( "{\"status\":\"missing_hidden_session\"}" );
            return result;
        }

        AI_SESSION_PREVIEW_RESULT preview = RenderPreview( *aHiddenSession, wxS( "{}" ) );
        result.m_Ok = preview.m_Ok;
        result.m_ErrorCode = preview.m_ErrorCode;
        result.m_Message = preview.m_Message;
        result.m_ResultJson =
                preview.m_Ok ? wxString( wxS( "{\"status\":\"board_view_captured\",\"target\":\"hidden_attempt\"}" ) )
                             : preview.m_ResultJson;

        if( preview.m_Ok )
        {
            result.m_Visual.m_Source = wxS( "test.next_action.board_view" );
            result.m_Visual.m_MimeType = wxS( "image/png" );
            result.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
            result.m_Visual.m_WidthPx = 16;
            result.m_Visual.m_HeightPx = 8;
            result.m_Visual.m_ByteSize = 64;
        }

        return result;
    }

    int                      m_RenderCount = 0;
    std::vector<std::string> m_RenderArgs;
};


class FIRST_FAILING_THEN_PASSING_SESSION_PREVIEW_SERVICE : public AI_SESSION_PREVIEW_SERVICE,
                                                           public AI_BOARD_VIEW_SERVICE
{
public:
    AI_SESSION_PREVIEW_RESULT RenderPreview(
            const AI_EXECUTION_SESSION& aSession,
            const wxString& aRenderArgs ) override
    {
        wxUnusedVar( aSession );
        wxUnusedVar( aRenderArgs );
        ++m_RenderCount;

        AI_SESSION_PREVIEW_RESULT result;
        result.m_Ok = m_RenderCount > 1;
        result.m_PreviewId = 1200 + m_RenderCount;
        result.m_RenderedItemCount = result.m_Ok ? 1 : 0;
        result.m_ResultJson =
                result.m_Ok
                        ? wxS( "{\"status\":\"preview_rendered\","
                               "\"render_valid\":true,"
                               "\"native_preview\":true}" )
                        : wxS( "{\"status\":\"render_failed\","
                               "\"render_valid\":false,"
                               "\"native_preview\":true,"
                               "\"message\":\"temporary render failure\"}" );
        return result;
    }

    void ClearPreview( uint64_t ) override {}

    AI_BOARD_VIEW_RESULT CaptureBoardView(
            const AI_PROVIDER_REQUEST&,
            const AI_EXECUTION_SESSION* aHiddenSession ) override
    {
        AI_BOARD_VIEW_RESULT result;

        if( !aHiddenSession )
        {
            result.m_ErrorCode = wxS( "missing_hidden_session" );
            result.m_ResultJson = wxS( "{\"status\":\"missing_hidden_session\"}" );
            return result;
        }

        AI_SESSION_PREVIEW_RESULT preview = RenderPreview( *aHiddenSession, wxS( "{}" ) );
        result.m_Ok = preview.m_Ok;
        result.m_ResultJson =
                preview.m_Ok ? wxString( wxS( "{\"status\":\"board_view_captured\"}" ) ) : preview.m_ResultJson;

        if( preview.m_Ok )
        {
            result.m_Visual.m_Source = wxS( "test.next_action.board_view" );
            result.m_Visual.m_MimeType = wxS( "image/png" );
            result.m_Visual.m_DataUri = wxS( "data:image/png;base64,dW5pdA==" );
            result.m_Visual.m_WidthPx = 16;
            result.m_Visual.m_HeightPx = 8;
            result.m_Visual.m_ByteSize = 64;
        }

        return result;
    }

    int m_RenderCount = 0;
};


class PASSING_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"issue_count\":0}}" );
        return result;
    }

    int m_RunCount = 0;
};


class BLOCKING_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"kind\":\"geometry_overlap\","
                     "\"severity\":\"warning\","
                     "\"blocking\":true,"
                     "\"message\":\"candidate overlaps existing footprint\"}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class FIRST_BLOCKING_THEN_PASSING_SESSION_VALIDATION_SERVICE :
        public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;

        if( m_RunCount == 1 )
        {
            result.m_ResultJson =
                    wxS( "{\"validation\":{\"status\":\"validated\","
                         "\"issue_count\":1,"
                         "\"issues\":[{\"kind\":\"geometry_overlap\","
                         "\"severity\":\"warning\","
                         "\"blocking\":true,"
                         "\"message\":\"candidate overlaps existing footprint\"}]}}" );
        }
        else
        {
            result.m_ResultJson =
                    wxS( "{\"validation\":{\"status\":\"validated\","
                         "\"issue_count\":0}}" );
        }

        return result;
    }

    int m_RunCount = 0;
};


class RULE_LOAD_BLOCKING_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":0,"
                     "\"rule_load\":{\"status\":\"warning\","
                     "\"blocks_publish\":true,"
                     "\"message\":\"project rule file was not fully loaded\"},"
                     "\"connectivity\":{\"status\":\"current\"},"
                     "\"refill\":{\"status\":\"not_required\"}}}" );
        return result;
    }

    int m_RunCount = 0;
};


class STALE_DERIVED_STATE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":0,"
                     "\"rule_load\":{\"status\":\"loaded\"},"
                     "\"connectivity\":{\"status\":\"stale\","
                     "\"message\":\"connectivity graph needs rebuild\"},"
                     "\"refill\":{\"status\":\"required\","
                     "\"message\":\"zone refill is required before preview\"}}}" );
        return result;
    }

    int m_RunCount = 0;
};


class GEOMETRY_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"kind\":\"clearance\","
                     "\"severity\":\"warning\","
                     "\"message\":\"candidate is close to an existing track\","
                     "\"geometry\":{\"bbox\":{\"x\":10,\"y\":20,\"w\":30,\"h\":40},"
                     "\"layer\":\"F.Cu\","
                     "\"net\":\"GND\"}}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class PIXEL_BOUNDS_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"kind\":\"clearance\","
                     "\"key\":\"clearance\","
                     "\"title\":\"Clearance violation\","
                     "\"severity\":\"warning\","
                     "\"message\":\"candidate is too close to pad A\","
                     "\"pixel_bounds\":{\"left\":30,\"top\":20,"
                     "\"right\":46,\"bottom\":32},"
                     "\"world_bounds\":{\"left\":1300,\"top\":2200,"
                     "\"right\":1460,\"bottom\":2320},"
                     "\"layer_name\":\"F.Cu\"}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class WORLD_BOUNDS_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"kind\":\"clearance\","
                     "\"key\":\"clearance\","
                     "\"title\":\"Clearance violation\","
                     "\"severity\":\"warning\","
                     "\"message\":\"candidate is too close to pad A\","
                     "\"world_bounds\":{\"left\":1300,\"top\":2200,"
                     "\"right\":1460,\"bottom\":2320},"
                     "\"layer_name\":\"F.Cu\"}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class ITEM_BBOX_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"kind\":\"clearance\","
                     "\"severity\":\"warning\","
                     "\"message\":\"candidate overlaps another net\","
                     "\"main_item_uuid\":\"main-uuid\","
                     "\"main_item_bbox\":{\"x\":10,\"y\":20,"
                     "\"width\":30,\"height\":40},"
                     "\"aux_item_uuid\":\"aux-uuid\","
                     "\"aux_item_bbox\":{\"x\":50,\"y\":60,"
                     "\"width\":70,\"height\":80},"
                     "\"layer_name\":\"F.Cu\"}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class POSITION_ISSUE_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"native_checked\","
                     "\"backend\":\"native_drc\","
                     "\"grade\":\"preview\","
                     "\"issue_count\":1,"
                     "\"issues\":[{\"source\":\"pcbnew.drc_engine\","
                     "\"code\":17,"
                     "\"key\":\"clearance\","
                     "\"title\":\"Clearance violation\","
                     "\"message\":\"track is too close to pad\","
                     "\"severity\":\"warning\","
                     "\"position\":{\"x\":123,\"y\":456},"
                     "\"layer\":0,"
                     "\"layer_name\":\"F.Cu\"}]}}" );
        return result;
    }

    int m_RunCount = 0;
};


class SUMMARY_FACTS_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&, const wxString&,
            const wxString& ) override
    {
        ++m_RunCount;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"validated\","
                     "\"backend\":\"native_drc\","
                     "\"scope\":\"affected_area\","
                     "\"grade\":\"preview\","
                     "\"exactness\":\"preview_state\","
                     "\"issue_count\":0,"
                     "\"rule_load\":{\"status\":\"loaded\"},"
                     "\"connectivity\":{\"status\":\"current\"},"
                     "\"refill\":{\"status\":\"not_required\"}}}" );
        return result;
    }

    int m_RunCount = 0;
};


class TRACKING_SESSION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION& aSession, const wxString& aValidationArgs,
            const wxString& ) override
    {
        ++m_RunCount;
        m_LiveItemCounts.push_back( aSession.ShadowBoard().LiveItemCount() );
        m_BoardIds.push_back( aSession.BoardId().ToStdString() );
        m_CheckpointCounts.push_back( aSession.Checkpoints().size() );
        m_ValidationArgs.push_back( aValidationArgs.ToStdString() );

        AI_SESSION_VALIDATION_RESULT result;
        result.m_Ok = true;
        result.m_ResultJson =
                wxString::Format(
                        wxS( "{\"validation\":{\"status\":\"validated\","
                             "\"issue_count\":0,"
                             "\"shadow_live_item_count\":%zu}}" ),
                        aSession.ShadowBoard().LiveItemCount() );
        return result;
    }

    int                 m_RunCount = 0;
    std::vector<size_t> m_LiveItemCounts;
    std::vector<std::string> m_BoardIds;
    std::vector<size_t> m_CheckpointCounts;
    std::vector<std::string> m_ValidationArgs;
};


struct PUBLISH_READY_NEXT_ACTION_SERVICES
{
    PASSING_SESSION_VALIDATION_SERVICE m_Validation;
    PASSING_SESSION_PREVIEW_SERVICE    m_Preview;
};


wxString viaDetails( int aX, int aY, const wxString& aNetName,
                     int aDiameter = 600000 )
{
    wxString details;
    details << wxS( "{\"kind\":\"via\",\"position\":{\"x\":" ) << aX
            << wxS( ",\"y\":" ) << aY << wxS( "},\"diameter\":" )
            << aDiameter << wxS( ",\"net_name\":\"" ) << aNetName << wxS( "\"}" );
    return details;
}


AI_OBJECT_REF viaRef( int aX, int aY, const wxString& aNetName = wxS( "GND" ) )
{
    return AI_OBJECT_REF( KIID(), PCB_VIA_T,
                          wxString::Format( wxS( "via:%d,%d" ), aX, aY ),
                          viaDetails( aX, aY, aNetName ) );
}


AI_OBJECT_REF trackRef( int aStartX, int aStartY, int aEndX, int aEndY,
                        const wxString& aNetName = wxS( "GND" ) )
{
    wxString details;
    details << wxS( "{\"kind\":\"track\",\"start\":{\"x\":" ) << aStartX
            << wxS( ",\"y\":" ) << aStartY << wxS( "},\"end\":{\"x\":" )
            << aEndX << wxS( ",\"y\":" ) << aEndY
            << wxS( "},\"layer\":\"F.Cu\",\"width\":150000,\"net_name\":\"" )
            << aNetName << wxS( "\"}" );

    return AI_OBJECT_REF( KIID(), PCB_TRACE_T,
                          wxString::Format( wxS( "track:%d,%d->%d,%d" ),
                                            aStartX, aStartY, aEndX, aEndY ),
                          details );
}


AI_OBJECT_REF footprintRef()
{
    return AI_OBJECT_REF(
            KIID(), PCB_FOOTPRINT_T, wxS( "footprint:U1" ),
            wxS( "{\"kind\":\"footprint\",\"reference\":\"U1\","
                 "\"value\":\"LDO-3V3\","
                 "\"bbox\":{\"x\":150,\"y\":40,\"width\":100,\"height\":80},"
                 "\"courtyard_bbox\":{\"x\":140,\"y\":30,\"width\":120,\"height\":100},"
                 "\"layer\":\"F.Cu\"}" ) );
}


AI_OBJECT_REF padRef()
{
    return AI_OBJECT_REF(
            KIID(), PCB_PAD_T, wxS( "pad:U4.1" ),
            wxS( "{\"kind\":\"pad\",\"footprint_reference\":\"U4\","
                 "\"footprint_value\":\"SensorAFE\",\"number\":\"1\","
                 "\"position\":{\"x\":240,\"y\":210},"
                 "\"bbox\":{\"x\":220,\"y\":190,\"width\":40,\"height\":40},"
                 "\"layer\":\"F.Cu\",\"net_name\":\"GND\"}" ) );
}


AI_OBJECT_REF keepoutRef()
{
    return AI_OBJECT_REF(
            KIID(), PCB_ZONE_T, wxS( "keepout:J1" ),
            wxS( "{\"kind\":\"zone\",\"zone_kind\":\"keepout\",\"name\":\"J1\","
                 "\"bbox\":{\"x\":210,\"y\":20,\"width\":90,\"height\":70},"
                 "\"layers\":{\"names\":[\"F.Cu\",\"B.Cu\"]},"
                 "\"has_keepout\":true,"
                 "\"keepout\":{\"tracks\":true,\"vias\":true,"
                 "\"pads\":true,\"footprints\":true,\"zone_fills\":false}}" ) );
}


AI_CONTEXT_ANCHOR contextAnchor( const wxString& aId,
                                 AI_CONTEXT_ANCHOR_KIND aKind,
                                 const wxString& aLabel,
                                 int aX,
                                 int aY,
                                 const wxString& aDetailsJson = wxString() )
{
    AI_CONTEXT_ANCHOR anchor;
    anchor.m_Id = aId;
    anchor.m_Kind = aKind;
    anchor.m_EditorKind = AI_EDITOR_KIND::Pcb;
    anchor.m_Label = aLabel;
    anchor.m_Position = VECTOR2I( aX, aY );
    anchor.m_HasPosition = true;
    anchor.m_DetailsJson = aDetailsJson;
    anchor.m_Confidence = 0.75;
    return anchor;
}


AI_SUGGESTION_TRIGGER makeViaTrigger()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 12;
    trigger.m_ContextVersion.m_ViewRevision = 5;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_VisibleObjects.push_back( viaRef( 100, 50 ) );
    trigger.m_ContextSnapshot.m_VisibleObjects.push_back( viaRef( 200, 50 ) );
    trigger.m_ContextSnapshot.m_VisibleObjects.push_back( viaRef( 300, 50 ) );
    trigger.m_Activity.m_Sequence = 44;
    trigger.m_Activity.m_ActionName = wxS( "pcbnew.Interactive.placeVia" );
    trigger.m_Reason = wxS( "cursor paused" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeActiveViaPlacementTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_VisibleObjects.clear();
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"placing_via\",\"net\":\"GND\","
                 "\"diameter\":700000,\"drill\":330000,"
                 "\"cursor\":{\"x\":710,\"y\":820}}" );
    trigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "board.pattern.next_via" ),
                           AI_CONTEXT_ANCHOR_KIND::PatternContinuation,
                           wxS( "pattern:next_via" ), 1600, 820,
                           wxS( "{\"source\":\"board_context\",\"net_name\":\"GND\"}" ) ) );
    return trigger;
}


AI_SUGGESTION_TRIGGER makeMouseMoveTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_Activity.m_Sequence = 45;
    trigger.m_Activity.m_ActionName = wxS( "mouse.move" );
    return trigger;
}


wxString routingModeContext()
{
    return wxS( "{\"net\":\"GND\",\"layer\":\"F.Cu\",\"width\":150000,"
                "\"start\":{\"x\":100,\"y\":200},"
                "\"cursor\":{\"x\":260,\"y\":200}}" );
}


AI_SUGGESTION_TRIGGER makeRoutingTrigger()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 21;
    trigger.m_ContextVersion.m_ViewRevision = 8;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson = routingModeContext();
    trigger.m_ContextSnapshot.m_ToolState.m_HasCursorBoardPosition = true;
    trigger.m_ContextSnapshot.m_ToolState.m_CursorBoardPosition = VECTOR2I( 240, 220 );
    trigger.m_ContextSnapshot.m_VisibleObjects.push_back(
            viaRef( 500, 200, wxS( "/GND" ) ) );
    trigger.m_Activity.m_Sequence = 52;
    trigger.m_Activity.m_ActionName = wxS( "pcbnew.InteractiveRouter.route" );
    trigger.m_Reason = wxS( "routing active" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeDrawingZoneTrigger()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 24;
    trigger.m_ContextVersion.m_ViewRevision = 9;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::DrawingZone;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"drawing_zone\",\"layer\":\"Dwgs.User\","
                 "\"cursor\":{\"x\":1000,\"y\":2000}}" );
    trigger.m_ContextSnapshot.m_ToolState.m_HasCursorBoardPosition = true;
    trigger.m_ContextSnapshot.m_ToolState.m_CursorBoardPosition =
            VECTOR2I( 1000, 2000 );
    trigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "board.shape.corner" ),
                           AI_CONTEXT_ANCHOR_KIND::ShapeCorner,
                           wxS( "shape:corner" ), 1000, 2000,
                           wxS( "{\"source\":\"board_context\"}" ) ) );
    trigger.m_Activity.m_Sequence = 53;
    trigger.m_Activity.m_ActionName = wxS( "pcbnew.InteractiveDrawing.zone" );
    trigger.m_Reason = wxS( "drawing zone active" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeCopperZoneDrawingTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeDrawingZoneTrigger();
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"mode\":\"drawing_zone\",\"layer\":\"F.Cu\","
                 "\"net\":\"GND\","
                 "\"cursor\":{\"x\":1000,\"y\":2000}}" );
    trigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "board.zone.vertex" ),
                           AI_CONTEXT_ANCHOR_KIND::ZoneVertex,
                           wxS( "zone:vertex" ), 1000, 2000,
                           wxS( "{\"source\":\"board_context\",\"net_name\":\"GND\"}" ) ) );
    return trigger;
}


AI_SUGGESTION_TRIGGER makeAutofillTrigger()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 31;
    trigger.m_ContextVersion.m_ViewRevision = 2;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;

    AI_PANEL_STATE_RECORD panel;
    panel.m_Id = wxS( "properties" );
    panel.m_Title = wxS( "Properties" );
    panel.m_FocusedControlId = wxS( "net_class" );
    panel.m_FocusedControlLabel = wxS( "Net class" );
    panel.m_Summary = wxS( "Net properties table" );
    panel.m_StateJson = wxS( "{\"schema_version\":\"net-class-v1\","
                             "\"surface_revision\":42,"
                             "\"selection_fingerprint\":\"cell:1:class\","
                             "\"overlap_set\":[\"row.default\",\"row.power\"],"
                             "\"columns\":[\"net\",\"class\"],"
                             "\"row_count\":4,"
                             "\"target_scope\":{\"kind\":\"cell\","
                             "\"row\":1,\"column\":\"class\"},"
                             "\"neighbor_values\":["
                             "{\"row\":0,\"column\":\"class\","
                             "\"value\":\"Default\"}],"
                             "\"value_provenance\":{\"class\":\"project_default\"},"
                             "\"validation_state\":{\"status\":\"needs_value\"}}" );
    trigger.m_ContextSnapshot.m_PanelStates.push_back( panel );

    trigger.m_Activity.m_Sequence = 62;
    trigger.m_Activity.m_ActionName = wxS( "panel.properties.focusCell" );
    trigger.m_Reason = wxS( "panel focus" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeAgentPanelSelfSurfaceTrigger()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 32;
    trigger.m_ContextVersion.m_ViewRevision = 3;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Idle;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;

    AI_PANEL_STATE_RECORD panel;
    panel.m_Id = wxS( "agent.panel" );
    panel.m_Title = wxS( "Agent" );
    panel.m_FocusedControlId = wxS( "agent.input" );
    panel.m_FocusedControlLabel = wxS( "Agent input" );
    panel.m_Summary = wxS( "KiSurf agent chat input" );
    panel.m_StateJson = wxS( "{\"schema_version\":\"agent-panel-v1\","
                             "\"focused_control\":\"agent.input\"}" );
    trigger.m_ContextSnapshot.m_PanelStates.push_back( panel );

    trigger.m_Activity.m_Sequence = 63;
    trigger.m_Activity.m_ActionName = wxS( "agent.panel.focusInput" );
    trigger.m_Reason = wxS( "agent panel self focus" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeIdleMouseMoveTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeAutofillTrigger();
    trigger.m_Activity.m_Sequence = 46;
    trigger.m_Activity.m_ActionName = wxS( "mouse.move" );
    trigger.m_Reason = wxS( "raw cursor move" );
    return trigger;
}


AI_SUGGESTION_TRIGGER makePanelFillTriggerWithTargetScope()
{
    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextVersion.m_DocumentRevision = 33;
    trigger.m_ContextVersion.m_ViewRevision = 4;
    trigger.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::Unknown;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;

    AI_PANEL_STATE_RECORD panel;
    panel.m_Id = wxS( "board_setup.clearance" );
    panel.m_Title = wxS( "Board Setup" );
    panel.m_FocusedControlId = wxS( "clearance.rules.row.default.class" );
    panel.m_FocusedControlLabel = wxS( "Net class" );
    panel.m_StateJson = wxS( "{\"schema_version\":\"net-class-v1\","
                             "\"target_scope\":{\"kind\":\"column\","
                             "\"panel_id\":\"board_setup.clearance\","
                             "\"table_id\":\"clearance.rules\","
                             "\"column\":\"class\"},"
                             "\"focused_cell\":{\"table_id\":\"clearance.rules\","
                             "\"row_id\":\"row.default\","
                             "\"column_id\":\"class\"},"
                             "\"tables\":[{\"id\":\"clearance.rules\","
                             "\"title\":\"Clearance rules\","
                             "\"columns\":[{\"id\":\"class\","
                             "\"label\":\"Class\"}],"
                             "\"rows\":["
                             "{\"id\":\"row.default\",\"label\":\"Default\","
                             "\"cells\":{\"class\":\"Signal\"}},"
                             "{\"id\":\"row.power\",\"label\":\"Power\","
                             "\"cells\":{\"class\":\"\"}},"
                             "{\"id\":\"row.gpio\",\"label\":\"GPIO\","
                             "\"cells\":{\"class\":\"\"}}]}]}" );
    trigger.m_ContextSnapshot.m_PanelStates.push_back( panel );

    trigger.m_Activity.m_Sequence = 64;
    trigger.m_Activity.m_ActionName = wxS( "panel.properties.focusColumn" );
    trigger.m_Reason = wxS( "panel fill focus" );
    trigger.m_PreviewOnly = true;
    return trigger;
}


AI_SUGGESTION_TRIGGER makeChangedViaTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextVersion.m_ViewRevision = 6;
    trigger.m_ContextSnapshot.m_Version = trigger.m_ContextVersion;
    trigger.m_ContextSnapshot.m_ToolState.m_ContextVersion = trigger.m_ContextVersion;
    trigger.m_Activity.m_Sequence = 45;
    trigger.m_Reason = wxS( "context advanced" );
    return trigger;
}


AI_SUGGESTION_TRIGGER makeViewportBoundViaTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ToolState.m_HasCursorBoardPosition = true;
    trigger.m_ContextSnapshot.m_ToolState.m_CursorBoardPosition = VECTOR2I( 1200, 2200 );
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"viewport\":{\"center\":{\"x\":1000,\"y\":2000},"
                 "\"zoom\":3.5,\"width\":640,\"height\":480},"
                 "\"cursor_region\":{\"x\":1000,\"y\":2000,"
                 "\"width\":500,\"height\":500}}" );
    return trigger;
}


AI_SUGGESTION_TRIGGER makeViewportDriftedViaTrigger()
{
    AI_SUGGESTION_TRIGGER trigger = makeViewportBoundViaTrigger();
    trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"viewport\":{\"center\":{\"x\":9000,\"y\":2000},"
                 "\"zoom\":3.5,\"width\":640,\"height\":480},"
                 "\"cursor_region\":{\"x\":1000,\"y\":2000,"
                 "\"width\":500,\"height\":500}}" );
    return trigger;
}


AI_NEXT_ACTION_CONTEXT_VERSION makeDependencyContext(
        const AI_SUGGESTION_TRIGGER& aTrigger )
{
    auto context = AiNextActionContextVersionFromSnapshot( aTrigger.m_ContextSnapshot,
                                                          aTrigger.m_Activity.m_Sequence );
    context.m_ContextVersion = aTrigger.m_ContextVersion;
    return context;
}


wxString publishReview()
{
    return wxS( "{\"decision_kind\":\"publish\","
                "\"reason_code\":\"acceptable\","
                "\"review_basis\":{\"render_valid\":true,"
                "\"validation_passed\":true,"
                "\"budget_within_limits\":true,"
                "\"self_review_passed\":true}}" );
}




wxString repositoryGoldenDatasetPath( const wxString& aFileName )
{
    wxFileName datasetPath( KI_TEST::GetTestDataRootDir() );
    datasetPath.AppendDir( wxS( "ai" ) );
    datasetPath.AppendDir( wxS( "next_action" ) );
    datasetPath.AppendDir( wxS( "golden" ) );
    datasetPath.SetFullName( aFileName );
    return datasetPath.GetFullPath();
}


nlohmann::json providerRequestJson( const AI_PROVIDER_REQUEST& aRequest )
{
    return nlohmann::json::parse( aRequest.m_UserText.ToStdString() );
}


std::vector<AI_TOOL_CALL_RECORD> toolResultsWithoutPreviewGateFeedback(
        const AI_PROVIDER_REQUEST& aRequest )
{
    std::vector<AI_TOOL_CALL_RECORD> results;

    for( const AI_TOOL_CALL_RECORD& result : aRequest.m_ToolResults )
    {
        if( result.m_ToolName == wxS( "preview_gate_feedback" ) )
            continue;

        results.push_back( result );
    }

    return results;
}
} // namespace

BOOST_AUTO_TEST_SUITE( AiNextActionRuntime )


BOOST_AUTO_TEST_CASE( SchedulerSuppressesRawMouseMoveOutsideActiveToolState )
{
    AI_NEXT_ACTION_SCHEDULER scheduler;

    BOOST_CHECK( !scheduler.BuildSemanticEvent(
                           makeIdleMouseMoveTrigger() )
                          .has_value() );
    BOOST_CHECK( scheduler.BuildSemanticEvent( makeViaTrigger() ).has_value() );
}


BOOST_AUTO_TEST_CASE( SchedulerIgnoresAgentPanelSelfSurface )
{
    AI_NEXT_ACTION_SCHEDULER scheduler;

    BOOST_CHECK( !scheduler.BuildSemanticEvent(
                           makeAgentPanelSelfSurfaceTrigger() )
                          .has_value() );
    BOOST_CHECK( scheduler.BuildSemanticEvent( makeAutofillTrigger() ).has_value() );
}


BOOST_AUTO_TEST_CASE( SchedulerSuppressesRawPointerMotionDuringActiveWork )
{
    AI_NEXT_ACTION_SCHEDULER scheduler;

    BOOST_CHECK( !scheduler.BuildSemanticEvent( makeMouseMoveTrigger() ).has_value() );

    AI_NEXT_ACTION_SCHEDULER routingScheduler;
    AI_SUGGESTION_TRIGGER routing = makeRoutingTrigger();
    routing.m_Activity.m_ActionName = wxS( "cursor.move" );
    routing.m_Reason = wxS( "active routing cursor move" );
    BOOST_CHECK( !routingScheduler.BuildSemanticEvent( routing ).has_value() );
}


BOOST_AUTO_TEST_CASE( SchedulerTreatsSelectedFootprintAsPlacementBoundary )
{
    AI_NEXT_ACTION_SCHEDULER scheduler;
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ToolState.m_Kind =
            AI_TOOL_STATE_KIND::Selecting;
    trigger.m_ContextSnapshot.m_SelectedObjects.clear();
    AI_OBJECT_REF footprint;
    footprint.m_Type = PCB_FOOTPRINT_T;
    trigger.m_ContextSnapshot.m_SelectedObjects.push_back( footprint );
    trigger.m_Activity.m_ActionName =
            wxS( "common.Interactive.selected" );

    std::optional<AI_SEMANTIC_EVENT> event =
            scheduler.BuildSemanticEvent( trigger );

    BOOST_REQUIRE( event.has_value() );
    BOOST_CHECK_EQUAL( event->m_Kind, wxString( wxS( "placement" ) ) );
}


BOOST_AUTO_TEST_CASE( SchedulerIssuesDistinctFixedPointsImmediatelyButNotRedeliveries )
{
    AI_NEXT_ACTION_SCHEDULER scheduler;
    auto first = makeRoutingTrigger();
    first.m_Activity.m_Sequence = 50;
    auto next = first;
    ++next.m_Activity.m_Sequence;
    BOOST_REQUIRE( scheduler.BuildSemanticEvent( first ) );
    BOOST_REQUIRE( scheduler.BuildSemanticEvent( next ) );
    BOOST_CHECK( !scheduler.BuildSemanticEvent( next ) );
    BOOST_CHECK( !scheduler.BuildSemanticEvent( first ) );

    next.m_ContextSnapshot.m_DocumentId = wxS( "another-board" );
    next.m_Activity.m_Sequence = 1;
    BOOST_CHECK( scheduler.BuildSemanticEvent( next ) );
}


BOOST_AUTO_TEST_CASE( RuntimeStopsBeforeProviderWhenSemanticWorkIsCancelled )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\"}" ) } );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger(), []() { return true; } );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 0 );
}


BOOST_AUTO_TEST_CASE( FixedRoutePointDiscardsLateReviewBeforeExecutingItsScript )
{
    class LATE_REVIEW : public AI_PROVIDER
    {
    public:
        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = aRequest.m_RequestId;

            if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
            {
                response.m_Body = ++m_Decisions == 1 ? wxS( R"({"decision_kind":"attempt"})" )
                                                     : wxS( R"({"decision_kind":"wait"})" );
            }
            else
            {
                BOOST_REQUIRE( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview );
                ++m_Reviews;
                m_Obsolete = true; // The next route point was fixed while the provider was busy.
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "late_review_script" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson = runScriptArguments( wxS( "script_via_1" ), 4 );
                response.m_ToolCalls.push_back( call );
            }

            return response;
        }

        int  m_Decisions = 0;
        int  m_Reviews = 0;
        bool m_Obsolete = false;
    };

    NEXT_ACTION_SCRIPTED_PYTHON_WORKER worker{ AI_PYTHON_SCRIPT_RESULT{} };
    auto* provider = new LATE_REVIEW;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetPythonWorker( &worker );
    AI_SUGGESTION_TRIGGER trigger = makeRoutingTrigger();
    BOOST_CHECK( !runtime.Update( trigger, [&]() { return provider->m_Obsolete; } ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().back().m_Status == AI_NEXT_ACTION_STEP_STATUS::Cancelled );
    BOOST_CHECK_EQUAL( provider->m_Reviews, 1 );
    BOOST_CHECK_EQUAL( worker.m_RunCount, 0 );

    ++trigger.m_Activity.m_Sequence;
    wxString& mode = trigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson;
    auto state = nlohmann::json::parse( mode.ToStdString() );
    state["start"] = { { "x", 260 }, { "y", 200 } };
    mode = wxString::FromUTF8( state.dump() );
    BOOST_CHECK( !runtime.Update( trigger ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 2 );
    BOOST_CHECK_EQUAL( provider->m_Decisions, 2 );
    BOOST_CHECK( runtime.Steps().back().m_Status == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( NextActionToolRegistryDoesNotExposeModelFacingCatalogs )
{
    BOOST_CHECK( !HAS_PUBLIC_NEXT_ACTION_TOOL_CATALOG_JSON<
            AI_NEXT_ACTION_TOOL_REGISTRY>::value );
    BOOST_CHECK( !HAS_PUBLIC_NEXT_ACTION_CALLABLE_TOOL_CATALOG_JSON<
            AI_NEXT_ACTION_TOOL_REGISTRY>::value );
}


BOOST_AUTO_TEST_CASE( ProjectedNextActionCatalogUsesProviderFunctionToolSchema )
{
    const wxString catalogText = projectedNextActionToolCatalogJson();
    const nlohmann::json catalog =
            nlohmann::json::parse( catalogText.ToStdString() );

    BOOST_REQUIRE( catalog.is_array() );
    BOOST_CHECK( !catalog.empty() );
    BOOST_CHECK( !catalogText.Lower().Contains( wxS( "retry" ) ) );
    BOOST_CHECK( !catalogText.Contains( wxS( "accept_preview" ) ) );
    BOOST_CHECK( !catalogText.Contains( wxS( "kisurf_accept_session" ) ) );

    std::set<std::string> names;
    const nlohmann::json* runScript = nullptr;

    for( const nlohmann::json& tool : catalog )
    {
        BOOST_REQUIRE( tool.is_object() );
        BOOST_REQUIRE( tool.contains( "function" ) );
        BOOST_REQUIRE( tool["function"].is_object() );

        const nlohmann::json& function = tool["function"];
        BOOST_REQUIRE( function.contains( "name" ) );
        BOOST_REQUIRE( function["name"].is_string() );
        BOOST_REQUIRE( function.contains( "description" ) );
        BOOST_REQUIRE( function["description"].is_string() );
        BOOST_REQUIRE( function.contains( "parameters" ) );
        BOOST_REQUIRE( function["parameters"].is_object() );

        const std::string name = function["name"].get<std::string>();
        names.insert( name );

        if( name == "kisurf_run_script" )
            runScript = &function;
    }

    BOOST_REQUIRE( runScript );
    const std::string parameters = ( *runScript )["parameters"].dump();
    BOOST_CHECK( parameters.find( "script_runtime_contract" ) != std::string::npos );
    BOOST_CHECK( parameters.find( "python_sdk_contract" ) != std::string::npos );
    BOOST_CHECK( parameters.find( "atomic_operation_entries" ) != std::string::npos );
    BOOST_CHECK( parameters.find( "pcb.create_via" ) != std::string::npos );
    BOOST_CHECK( parameters.find( "surface.apply_patch" ) != std::string::npos );

    BOOST_CHECK( names.find( "kisurf_run_atomic_operation" ) == names.end() );
    BOOST_CHECK( names.find( "placement_create_via" ) == names.end() );
    BOOST_CHECK( names.find( "routing_create_segment" ) == names.end() );
    BOOST_CHECK( names.find( "surface_apply_patch" ) == names.end() );
    BOOST_CHECK( names.find( "publish_preview" ) == names.end() );
}


BOOST_AUTO_TEST_CASE( NextActionRegistryProjectionUsesCapabilityKindMetadata )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY             registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    std::vector<AI_MODEL_TOOL_PROJECTION> projections =
            registry.ProjectTools( AI_AGENT_PROFILE_KIND::NextAction );

    auto projectionFor =
            [&]( const wxString& aName ) -> const AI_MODEL_TOOL_PROJECTION*
            {
                for( const AI_MODEL_TOOL_PROJECTION& projection : projections )
                {
                    if( projection.m_Name == aName )
                        return &projection;
                }

                return nullptr;
            };

    auto capabilityFlagsFor =
            [&]( const wxString& aName )
            {
                const AI_MODEL_TOOL_PROJECTION* projection =
                        projectionFor( aName );
                BOOST_REQUIRE( projection );
                BOOST_REQUIRE( !projection->m_CapabilityFlagsJson.IsEmpty() );

                nlohmann::json flags = nlohmann::json::parse(
                        projection->m_CapabilityFlagsJson.ToStdString(),
                        nullptr, false );
                BOOST_REQUIRE( flags.is_object() );
                BOOST_CHECK( !flags.contains( "layer" ) );
                return flags;
            };

    nlohmann::json observationFlags =
            capabilityFlagsFor( wxS( "observation_read" ) );
    BOOST_CHECK_EQUAL( observationFlags.value( "capability_kind",
                                               std::string() ),
                       "atomic" );
    BOOST_CHECK_EQUAL( observationFlags.value( "namespace", std::string() ),
                       "observation" );

    BOOST_CHECK( !projectionFor( wxS( "kisurf_run_atomic_operation" ) ) );

    nlohmann::json scriptFlags =
            capabilityFlagsFor( wxS( "kisurf_run_script" ) );
    BOOST_CHECK_EQUAL( scriptFlags.value( "capability_kind",
                                          std::string() ),
                       "wrapper" );
    BOOST_CHECK_EQUAL( scriptFlags.value( "wrapper_subtype",
                                          std::string() ),
                       "script" );
    BOOST_CHECK_EQUAL( scriptFlags.value( "namespace", std::string() ),
                       "script" );

    nlohmann::json busFlags =
            capabilityFlagsFor( wxS( "routing_create_bus_segments" ) );
    BOOST_CHECK_EQUAL( busFlags.value( "capability_kind",
                                      std::string() ),
                       "wrapper" );
    BOOST_CHECK_EQUAL( busFlags.value( "wrapper_subtype",
                                      std::string() ),
                       "edit" );
    BOOST_CHECK_EQUAL( busFlags.value( "namespace", std::string() ),
                       "routing" );
}


BOOST_AUTO_TEST_CASE( NextActionRunScriptUsesSharedSdkWithoutDuplicatingAtomicContracts )
{
    nlohmann::json callable =
            nlohmann::json::parse(
                    projectedNextActionToolCatalogJson().ToStdString() );

    bool sawScriptTool = false;

    for( const nlohmann::json& tool : callable )
    {
        BOOST_REQUIRE( tool.is_object() );
        BOOST_REQUIRE( tool.contains( "function" ) );
        BOOST_REQUIRE( tool["function"].is_object() );

        const nlohmann::json& function = tool["function"];

        const std::string functionName = function.value( "name", std::string() );

        if( functionName == "script_run_bounded_plan" )
            BOOST_FAIL( "Next Action must not expose legacy script_run_bounded_plan." );

        if( functionName == "ops_apply_bounded_plan"
            || functionName == "ops.apply_bounded_plan" )
        {
            BOOST_FAIL( "Next Action must not expose legacy bounded-plan tool names." );
        }

        if( functionName != "kisurf_run_script" )
            continue;

        sawScriptTool = true;
        BOOST_REQUIRE( function.contains( "parameters" ) );
        BOOST_REQUIRE( function["parameters"].contains( "$defs" ) );
        BOOST_CHECK( !function["parameters"]["$defs"].contains(
                "operation_contracts" ) );
        BOOST_REQUIRE( function["parameters"]["$defs"].contains(
                "script_runtime_contract" ) );
        BOOST_REQUIRE( function["parameters"]["$defs"].contains(
                "python_sdk_contract" ) );

        BOOST_CHECK_EQUAL(
                function["parameters"]["$defs"]["script_runtime_contract"]
                        ["atomic_operation_entries"].dump(),
                KISURF_AI_SCRIPT_TOOL_CONTRACT::AtomicOperationEntriesJson().dump() );

        const nlohmann::json& sdkContract =
                function["parameters"]["$defs"]["python_sdk_contract"];
        BOOST_CHECK_EQUAL( sdkContract.value( "entry_object", std::string() ),
                           "session" );
        BOOST_CHECK_EQUAL( sdkContract.value( "execution_target", std::string() ),
                           "hidden_attempt" );
        BOOST_REQUIRE( sdkContract.contains( "method_details" ) );
        BOOST_REQUIRE( sdkContract["method_details"].contains( "delete_items" ) );
        BOOST_CHECK( sdkContract["method_details"]["delete_items"].value(
                "supports_filter", false ) );
        BOOST_CHECK( sdkContract["method_details"]["delete_items"]
                             .value( "example", std::string() )
                             .find( "filter={'type':'routing'}" )
                     != std::string::npos );
    }

    BOOST_CHECK( sawScriptTool );
}


BOOST_AUTO_TEST_CASE( NextActionRunScriptProjectionUsesCanonicalScriptArguments )
{
    const nlohmann::json callable =
            nlohmann::json::parse(
                    projectedNextActionToolCatalogJson().ToStdString() );

    const nlohmann::json* runScript = nullptr;

    for( const nlohmann::json& tool : callable )
    {
        BOOST_REQUIRE( tool.is_object() );
        BOOST_REQUIRE( tool.contains( "function" ) );
        BOOST_REQUIRE( tool["function"].is_object() );

        if( tool["function"].value( "name", std::string() )
            == "kisurf_run_script" )
        {
            runScript = &tool["function"];
            break;
        }
    }

    BOOST_REQUIRE( runScript );
    BOOST_REQUIRE( runScript->contains( "parameters" ) );

    const nlohmann::json& parameters = ( *runScript )["parameters"];
    BOOST_REQUIRE( parameters.contains( "properties" ) );
    BOOST_REQUIRE( parameters["properties"].is_object() );
    BOOST_REQUIRE( parameters.contains( "required" ) );
    BOOST_REQUIRE( parameters["required"].is_array() );

    const nlohmann::json& properties = parameters["properties"];
    BOOST_REQUIRE( properties.contains( "script" ) );
    BOOST_CHECK_EQUAL( properties["script"].value( "type", std::string() ),
                       "string" );
    BOOST_CHECK( properties["script"].value( "description", std::string() )
                         .find( "Python" )
                 != std::string::npos );
    BOOST_CHECK( properties.contains( "language" ) );
    BOOST_CHECK( !properties.contains( "plan" ) );
    BOOST_CHECK( !properties.contains( "queries" ) );

    BOOST_REQUIRE( parameters.contains( "$defs" ) );
    BOOST_REQUIRE( parameters["$defs"].contains( "python_sdk_contract" ) );
    BOOST_REQUIRE( parameters["$defs"].contains( "script_runtime_contract" ) );

    const nlohmann::json& sdkQueryContract =
            parameters["$defs"]["python_sdk_contract"]["query_result_contract"];
    const nlohmann::json& runtimeQueryContract =
            parameters["$defs"]["script_runtime_contract"]["query_result_contract"];

    BOOST_CHECK( !sdkQueryContract.value( "same_tool_query_prefetch", true ) );
    BOOST_CHECK( !sdkQueryContract.contains( "run_script_queries_argument" ) );
    BOOST_CHECK( !sdkQueryContract.value( "synchronous_prefetched_facts", true ) );
    BOOST_CHECK( !runtimeQueryContract.value( "synchronous_prefetched_facts", true ) );
    const auto& sdk = parameters.at( "$defs" ).at( "python_sdk_contract" );
    BOOST_CHECK( !sdk.contains( "query_result_shapes" ) );
    BOOST_CHECK( sdk.at( "method_details" ).dump().find( "returns_prefetched_fact" ) == std::string::npos );
    BOOST_CHECK( sdk.at( "execution_model" ).at( "query_snapshot" )
                 == "query_operations_reported_after_execution" );
    BOOST_REQUIRE( !parameters.at( "examples" ).empty() );
    for( const auto& example : parameters.at( "examples" ) )
    {
        BOOST_TEST_CONTEXT( example.at( "metadata" ).at( "script_id" ).dump() )
        {
            BOOST_CHECK( example.contains( "script" ) );
            for( const auto& field : example.items() )
                BOOST_CHECK( parameters.at( "properties" ).contains( field.key() ) );
        }
    }
    BOOST_CHECK_EQUAL( parameters.dump().find( "kisurf_run_script.queries[]" ),
                       std::string::npos );

    const nlohmann::json& required = parameters["required"];
    BOOST_CHECK( std::find( required.begin(), required.end(), "script" )
                 != required.end() );
    BOOST_CHECK( std::find( required.begin(), required.end(), "plan" )
                 == required.end() );

    const nlohmann::json expected =
            KISURF_AI_SCRIPT_TOOL_CONTRACT::RunScriptParametersJson(
                    "hidden_attempt", false, 32 );

    BOOST_CHECK_EQUAL( parameters.dump(), expected.dump() );
    const auto description = parameters.at( "properties" ).at( "script" )
            .at( "description" ).get<std::string>();
    BOOST_CHECK( description.find( "session.create_via(position={'x_mm':" ) != std::string::npos );
    BOOST_CHECK( description.find( "attempt item's handle" ) != std::string::npos );
    BOOST_CHECK( description.find( "item['uuid']" ) == std::string::npos );
}


BOOST_AUTO_TEST_CASE( CallableToolCatalogNamesHaveRuntimeHandlerBranches )
{
    const nlohmann::json callable =
            nlohmann::json::parse(
                    projectedNextActionToolCatalogJson().ToStdString() );

    std::set<std::string> callableNames;

    for( const nlohmann::json& tool : callable )
    {
        BOOST_REQUIRE( tool.is_object() );
        BOOST_REQUIRE( tool.contains( "function" ) );
        BOOST_REQUIRE( tool["function"].is_object() );
        BOOST_REQUIRE( tool["function"].contains( "name" ) );
        BOOST_REQUIRE( tool["function"]["name"].is_string() );
        callableNames.insert( tool["function"]["name"].get<std::string>() );
    }

    const std::set<std::string> handlerNames = { "kisurf_query_candidates", "observation_read",      "shadow_apply_candidate",
                                                 "kisurf_get_board_view", "validate_hidden_attempt",
                                                 "rollback_attempt",      "routing_create_bus_segments",
                                                 "kisurf_run_script" };

    std::vector<std::string> missingHandlers;

    for( const std::string& name : callableNames )
        if( handlerNames.find( name ) == handlerNames.end() )
            missingHandlers.push_back( name );

    BOOST_CHECK_MESSAGE(
            missingHandlers.empty(),
            "Provider-callable Next Action tools must have runtime handler "
            "branches, missing: "
                    << nlohmann::json( missingHandlers ).dump() );

    const std::string runtimeSource = readNextActionRuntimeSource();
    BOOST_CHECK_EQUAL( runtimeSource.find( "unsupported_tool_in_runtime_loop" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( runtimeSource.find( "not yet executable" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsLegacyCandidateGenerationToolsAtCallBoundary )
{
    AI_NEXT_ACTION_TOOL_REGISTRY registry;
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 530;
    AI_OBSERVATION_PACKET observation;

    const std::vector<wxString> legacyToolNames = {
        wxS( "placement_generate_via_pattern_candidates" ),
        wxS( "placement_generate_footprint_transform_candidates" ),
        wxS( "placement_generate_footprint_orientation_candidates" ),
        wxS( "routing_generate_segment_candidates" ),
        wxS( "routing_generate_parallel_segment_candidates" ),
        wxS( "routing_generate_bus_segment_candidates" ),
        wxS( "routing_generate_replace_path_candidates" ),
        wxS( "routing_generate_constraint_aware_reroute_candidates" ),
        wxS( "surface_generate_fill_candidates" )
    };

    for( const wxString& toolName : legacyToolNames )
    {
        AI_TOOL_CALL_RECORD call;
        call.m_ToolCallId = wxS( "call_legacy_candidate" );
        call.m_ToolName = toolName;
        call.m_ArgumentsJson = wxS( "{}" );

        AI_TOOL_INVOCATION_RESULT result =
                registry.HandleToolCall( request, call, observation );

        BOOST_CHECK_MESSAGE( !result.m_Allowed,
                             "legacy tool should be rejected: "
                                     << toolName.ToStdString() );
        BOOST_CHECK_MESSAGE( !result.m_Executed,
                             "legacy tool should not execute: "
                                     << toolName.ToStdString() );
        BOOST_CHECK_EQUAL( result.m_ErrorCode,
                           wxString( wxS( "unknown_tool" ) ) );
    }
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInternalDottedToolNamesAtCallBoundary )
{
    AI_NEXT_ACTION_TOOL_REGISTRY registry;
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 531;
    AI_OBSERVATION_PACKET observation;

    const std::vector<wxString> internalToolNames = { wxS( "observation.read" ),
                                                      wxS( "shadow.apply_candidate" ),
                                                      wxS( "runtime.render_attempt" ),
                                                      wxS( "validate.hidden_attempt" ),
                                                      wxS( "rollback.attempt" ),
                                                      wxS( "placement.create_via" ),
                                                      wxS( "placement.move_items" ),
                                                      wxS( "placement.set_footprint_orientation" ),
                                                      wxS( "routing.create_segment" ),
                                                      wxS( "routing.create_polyline" ),
                                                      wxS( "routing.create_bus_segments" ),
                                                      wxS( "surface.apply_patch" ) };

    for( const wxString& toolName : internalToolNames )
    {
        AI_TOOL_CALL_RECORD call;
        call.m_ToolCallId = wxS( "call_internal_dotted_tool" );
        call.m_ToolName = toolName;
        call.m_ArgumentsJson = wxS( "{}" );

        AI_TOOL_INVOCATION_RESULT result =
                registry.HandleToolCall( request, call, observation );

        BOOST_CHECK_MESSAGE( !result.m_Allowed,
                             "internal dotted tool should be rejected: "
                                     << toolName.ToStdString() );
        BOOST_CHECK_MESSAGE( !result.m_Executed,
                             "internal dotted tool should not execute: "
                                     << toolName.ToStdString() );
        BOOST_CHECK_EQUAL( result.m_ErrorCode,
                           wxString( wxS( "unknown_tool" ) ) );
    }
}


BOOST_AUTO_TEST_CASE( RuntimeRecognizesRunScriptAsPythonScriptContract )
{
    AI_NEXT_ACTION_TOOL_REGISTRY registry;
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 532;

    AI_OBSERVATION_PACKET observation;

    AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
    attempt.m_Id = 91;
    attempt.m_HiddenSessionId = 901;
    attempt.m_JournalJson = wxS( "{\"operations\":[],\"shadow_items\":[]}" );

    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = attempt.m_HiddenSessionId;
    options.m_BoardId = wxS( "next-action-hidden-script-test" );
    options.m_BaseHash = wxS( "base-next-action-script-test" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_python_script" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson =
            wxS( "{\"script\":\"session.create_via(position={'x':1,'y':2}, "
                 "net='GND', diameter=600000, drill=300000)\","
                 "\"language\":\"python\"}" );

    AI_TOOL_INVOCATION_RESULT result =
            registry.HandleToolCall( request, call, observation, &attempt,
                                     &session );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "python_worker_unavailable" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"python_worker_unavailable\"" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Contains( wxS( "plan.operations" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeExecutesRunScriptThroughPythonWorkerHiddenAttempt )
{
    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_Stdout = wxS( "created next-action via" );
    workerResult.m_SdkName = wxS( "kisurf-ai" );
    workerResult.m_SdkVersion = wxS( "test" );
    workerResult.m_SdkProtocol = wxS( "session-cell-v1" );
    workerResult.m_StepLabel = wxS( "python via" );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::CreateVia,
              wxS( "{\"position\":{\"x\":1600000,\"y\":2400000},"
                   "\"net\":\"GND\",\"diameter\":600000,\"drill\":300000,"
                   "\"layer_pair\":{\"start\":\"F.Cu\",\"end\":\"B.Cu\"},"
                   "\"alias\":\"python_script_via\"}" ) } );

    NEXT_ACTION_SCRIPTED_PYTHON_WORKER worker( workerResult );

    AI_NEXT_ACTION_TOOL_REGISTRY registry;
    registry.SetPythonWorker( &worker );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 534;

    AI_OBSERVATION_PACKET observation;

    AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
    attempt.m_Id = 93;
    attempt.m_HiddenSessionId = 903;
    attempt.m_JournalJson = wxS( "{\"operations\":[],\"shadow_items\":[]}" );

    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = attempt.m_HiddenSessionId;
    options.m_BoardId = wxS( "next-action-hidden-python-script-test" );
    options.m_BaseHash = wxS( "base-next-action-python-script-test" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_python_script_execute" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson =
            wxS( "{\"script\":\"session.create_via(position={'x':1,'y':2}, "
                 "net='GND', diameter=600000, drill=300000)\","
                 "\"language\":\"python\","
                 "\"metadata\":{\"script_id\":\"next_action_python_cell\"},"
                 "\"max_operation_count\":4}" );

    AI_TOOL_INVOCATION_RESULT result =
            registry.HandleToolCall( request, call, observation, &attempt,
                                     &session );

    BOOST_CHECK_EQUAL( worker.m_RunCount, 1 );
    BOOST_CHECK_EQUAL( worker.m_LastSessionId, attempt.m_HiddenSessionId );
    BOOST_CHECK_EQUAL( worker.m_LastRequest.m_ScriptId,
                       wxString( wxS( "next_action_python_cell" ) ) );
    BOOST_CHECK( worker.m_LastRequest.m_ScriptText.Contains(
            wxS( "session.create_via" ) ) );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"script_executed\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"execution_target\":\"hidden_attempt\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"mutation_applied\":true" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"raw_board_access\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"direct_publish\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"python_script_via\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"lowered_operations\"" ) ) );

    BOOST_REQUIRE_EQUAL( session.Journal().Operations().size(), 1 );
    BOOST_CHECK( session.Journal().Operations().front().m_ArgumentsJson.Contains(
            wxS( "python_script_via" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsRunScriptPlanArgumentsBeforeHiddenMutation )
{
    AI_NEXT_ACTION_TOOL_REGISTRY registry;
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 533;

    AI_OBSERVATION_PACKET observation;

    AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
    attempt.m_Id = 92;
    attempt.m_HiddenSessionId = 902;
    attempt.m_JournalJson = wxS( "{\"operations\":[],\"shadow_items\":[]}" );

    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = attempt.m_HiddenSessionId;
    options.m_BoardId = wxS( "next-action-hidden-script-plan-rejection-test" );
    options.m_BaseHash = wxS( "base-next-action-script-plan-rejection-test" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_legacy_script_plan" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson =
            wxS( "{\"plan\":{\"operations\":[{\"kind\":\"pcb.create_via\","
                 "\"arguments\":{\"position\":{\"x\":1,\"y\":2},\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000}}]}}" );

    AI_TOOL_INVOCATION_RESULT result =
            registry.HandleToolCall( request, call, observation, &attempt,
                                     &session );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"malformed_arguments\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"expected_argument\":\"script\"" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Contains(
            wxS( "\"mutation_applied\":true" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Contains(
            wxS( "\"lowered_operations\"" ) ) );
    BOOST_CHECK( session.Journal().Operations().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeToolLoopUsesSharedAgentCore )
{
    const std::string runtimeSource = readNextActionRuntimeSource();
    const std::string loopBody = nextActionSourceFunctionBody(
            runtimeSource,
            "AI_PROVIDER_RESPONSE AI_NEXT_ACTION_RUNTIME::generateWithToolLoop(",
            "uint64_t AI_NEXT_ACTION_RUNTIME::conversationIdForEvent(" );

    BOOST_CHECK( loopBody.find( "AI_AGENT_CORE" ) != std::string::npos );
    BOOST_CHECK( loopBody.find( "core.Run(" ) != std::string::npos );
    BOOST_CHECK_EQUAL( loopBody.find( "m_Provider->Generate" ),
                       std::string::npos );
}


BOOST_AUTO_TEST_CASE( NextActionRuntimeToolsCanExecuteThroughUnifiedExecutor )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    BOOST_CHECK( registry.Find( wxS( "observation_read" ) ) != nullptr );
    BOOST_CHECK( registry.Find(
                         wxS( "routing_generate_segment_candidates" ) )
                 == nullptr );
    BOOST_CHECK( AiTestProjectToolCatalogJson( registry,
                         AI_AGENT_PROFILE_KIND::NextAction )
                         .Contains( wxS( "observation_read" ) ) );
    BOOST_CHECK( !AiTestProjectToolCatalogJson(registry,
                          AI_AGENT_PROFILE_KIND::NextAction )
                          .Contains( wxS( "routing_generate_segment_candidates" ) ) );

    const nlohmann::json catalog = nlohmann::json::parse(
            AiTestProjectToolCatalogJson(
            registry, AI_AGENT_PROFILE_KIND::NextAction ).ToStdString() );
    std::string observationDescription;

    for( const nlohmann::json& tool : catalog )
    {
        if( tool["function"].value( "name", std::string() ) == "observation_read" )
        {
            observationDescription =
                    tool["function"].value( "description", std::string() );
            break;
        }
    }

    BOOST_CHECK( observationDescription.find( "Result payload schema:" ) != std::string::npos );
    BOOST_CHECK( observationDescription.find( "\"execution_id\"" ) == std::string::npos );
    BOOST_CHECK( observationDescription.find( "\"diagnostics\"" ) == std::string::npos );

    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 531;
    AI_OBSERVATION_PACKET observation;
    observation.m_Id = 17;

    AI_NEXT_ACTION_TOOL_EXECUTION_BINDING binding;
    binding.m_Tools = &nextActionTools;
    binding.m_Observation = &observation;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_observe" );
    call.m_ToolName = wxS( "observation_read" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result =
            executor.HandleToolCall( request, call, &binding );

    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );

    const nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "observation_read" );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["tool"].get<std::string>(),
                       "observation.read" );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "observed" );
    BOOST_CHECK_EQUAL( envelope["payload"]["observation"]["observation_packet_id"]
                               .get<uint64_t>(),
                       17 );
}


BOOST_AUTO_TEST_CASE( NextActionProviderCatalogDescriptionsHideRuntimeMetadata )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    const nlohmann::json catalog = nlohmann::json::parse(
            AiTestProjectToolCatalogJson(
            registry, AI_AGENT_PROFILE_KIND::NextAction ).ToStdString() );

    BOOST_REQUIRE( catalog.is_array() );

    for( const nlohmann::json& tool : catalog )
    {
        BOOST_REQUIRE( tool.contains( "function" ) );
        BOOST_REQUIRE( tool["function"].is_object() );

        const std::string name =
                tool["function"].value( "name", std::string() );
        const std::string description =
                tool["function"].value( "description", std::string() );

        BOOST_TEST_CONTEXT( name )
        {
            BOOST_CHECK_EQUAL( description.find( "Layer=" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "role=" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "side_effect=" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "requires_journal" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "requires_checkpoint" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "publication_policy" ),
                               std::string::npos );
            BOOST_CHECK_EQUAL( description.find( "publish_is_callable_tool" ),
                               std::string::npos );
        }
    }
}


BOOST_AUTO_TEST_CASE( DecisionRegistryCannotDispatchToolsThatRequireAHiddenWorkspace )
{
    AI_NEXT_ACTION_TOOL_REGISTRY target;
    AI_TOOL_REGISTRY decision, hidden;
    RegisterNextActionRuntimeTools( decision, target, AI_NEXT_ACTION_TOOL_PHASE::Decision );
    RegisterNextActionRuntimeTools( hidden, target, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    for( const char* name : { "kisurf_query_candidates", "observation_read", "kisurf_get_board_view" } )
    {
        BOOST_CHECK_MESSAGE( decision.Find( name ), name );
        BOOST_CHECK_MESSAGE( hidden.Find( name ), name );
    }

    for( const char* name : { "kisurf_run_script", "shadow_apply_candidate", "validate_hidden_attempt",
                              "rollback_attempt", "routing_create_bus_segments" } )
    {
        BOOST_CHECK_MESSAGE( !decision.Find( name ), name );
        BOOST_CHECK_MESSAGE( hidden.Find( name ), name );
    }
}

BOOST_AUTO_TEST_CASE( NativeGridExecutorRejectsBoardRouteAndDrcArgumentsBeforeDispatch )
{
    AI_NEXT_ACTION_TOOL_REGISTRY target;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, target, AI_NEXT_ACTION_TOOL_PHASE::NativeGridAttempt );
    AI_ACTIVITY_LOG log( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction, log );
    AI_PROVIDER_REQUEST request;
    AI_TOOL_CALL_RECORD call;
    call.m_ToolName = wxS( "routing_create_bus_segments" );
    call.m_ArgumentsJson = wxS( "{}" );
    auto result = executor.HandleToolCall( request, call, nullptr );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( "unknown_tool" ) );

    call.m_ToolName = wxS( "validate_hidden_attempt" );
    call.m_ArgumentsJson = wxS( "{\"level\":\"full_drc\"}" );
    result = executor.HandleToolCall( request, call, nullptr );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( "invalid_arguments" ) );
}

BOOST_AUTO_TEST_CASE( RuntimeDecisionProjectsItsToolCatalogOnlyThroughProviderTools )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"catalog_probe\"}" ) } );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );

    const AI_PROVIDER_REQUEST& request = provider->m_Requests.front();
    BOOST_CHECK_EQUAL( static_cast<int>( request.m_RequestKind ),
                       static_cast<int>(
                               AI_PROVIDER_REQUEST_KIND::NextActionDecision ) );
    const wxString toolCatalog = AiTestOpenAiToolsJson( request.m_Context.m_Tools );
    BOOST_CHECK( toolCatalog.Contains(
            wxS( "observation_read" ) ) );
    BOOST_CHECK( !toolCatalog.Contains(
            wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( !toolCatalog.Contains(
            wxS( "script_run_bounded_plan" ) ) );
    BOOST_CHECK( !toolCatalog.Contains(
            wxS( "observation.read" ) ) );
    BOOST_CHECK( !toolCatalog.Contains(
            wxS( "script.run_bounded_plan" ) ) );

    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"internal_tool_catalog\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"observation.read\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"script_run_bounded_plan\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains( wxS( "\"callable_tool_names\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains( wxS( "\"tool_catalog_policy\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"observation_read\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"script.run_bounded_plan\"" ) ) );
}


BOOST_AUTO_TEST_CASE( FailedDecisionCannotStartAnAttemptEvenWhenTheBodyLooksLikeOne )
{
    struct FAILED_DECISION : AI_PROVIDER
    {
        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_Outcome = AI_PROVIDER_OUTCOME::Failed;
            response.m_Body = wxS( R"({"decision_kind":"attempt","opportunity_type":"placement"})" );
            return response;
        }
    };
    AI_NEXT_ACTION_RUNTIME runtime( std::make_unique<FAILED_DECISION>() );
    BOOST_CHECK( !runtime.Update( makeViaTrigger() ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    const auto& step = runtime.Steps().front();
    BOOST_CHECK( step.m_Status == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( step.m_AttemptIds.empty() );
    BOOST_CHECK( step.m_LlmDecisionJson.Contains( wxS( "provider_error" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionProviderReceivesCompiledInput )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"compiled_input_probe\"}" ) } );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );

    const AI_PROVIDER_REQUEST& request = provider->m_Requests.front();
    BOOST_CHECK( request.m_ContextCompiled );
    BOOST_CHECK_EQUAL( request.m_ContextOutputTokenLimit, 160000 );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( request ).Contains(
            wxS( "\"callable_tool_names\"" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( request ).Contains(
            wxS( "\"observation_read\"" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText( request ).Contains(
            wxS( "\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(request ).Contains(
            wxS( "\"internal_tool_catalog\"" ) ) );
    BOOST_CHECK( !AiTestCompiledCurrentUserText(request ).Contains(
            wxS( "\"observation.read\"" ) ) );
}


BOOST_AUTO_TEST_CASE( NextActionRuntimeToolsValidateSchemaThroughUnifiedExecutor )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    for( const AI_MODEL_TOOL_PROJECTION& tool :
         registry.ProjectTools( AI_AGENT_PROFILE_KIND::NextAction ) )
    {
        const AI_TOOL_BASE* runtimeTool = registry.Find( tool.m_Name );
        BOOST_REQUIRE( runtimeTool );
        BOOST_CHECK_MESSAGE( !runtimeTool->AcceptsRawArguments(),
                             "Next Action model-visible tool must use unified "
                             "executor schema validation: "
                                     << tool.m_Name.ToStdString() );
    }

    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 532;
    AI_OBSERVATION_PACKET observation;
    observation.m_Id = 18;

    AI_NEXT_ACTION_TOOL_EXECUTION_BINDING binding;
    binding.m_Tools = &nextActionTools;
    binding.m_Observation = &observation;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_bad_rollback" );
    call.m_ToolName = wxS( "rollback_attempt" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result =
            executor.HandleToolCall( request, call, &binding );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );

    const nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(), "rollback_attempt" );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "invalid_arguments" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "no_state_change" );

    AI_TOOL_CALL_RECORD placementCall;
    placementCall.m_RequestId = request.m_RequestId;
    placementCall.m_ToolCallId = wxS( "call_bad_placement" );
    placementCall.m_ToolName = wxS( "placement_create_via" );
    placementCall.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT placementResult =
            executor.HandleToolCall( request, placementCall );

    BOOST_CHECK( !placementResult.m_Allowed );
    BOOST_CHECK( !placementResult.m_Executed );
    BOOST_CHECK_EQUAL( placementResult.m_ErrorCode,
                       wxString( wxS( "unknown_tool" ) ) );
    BOOST_CHECK( !placementResult.m_Message.Contains(
            wxS( "bound observation context" ) ) );
}


BOOST_AUTO_TEST_CASE( NextActionStableRuntimeToolsValidateBeforeContextBinding )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );

    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 533;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_bad_script" );
    call.m_ToolName = wxS( "kisurf_run_script" );
    call.m_ArgumentsJson = wxS( "{}" );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall( request, call );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( !result.m_Message.Contains(
            wxS( "bound observation context" ) ) );

    const nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["tool"].get<std::string>(),
                       "kisurf_run_script" );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "invalid_arguments" );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "no_state_change" );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionReceivesOnlyTheActivationNotTheAuditPacket )
{
    for( auto trigger : { makeViaTrigger(), makeRoutingTrigger(), makeAutofillTrigger() } )
    {
        const bool panel = !trigger.m_ContextSnapshot.m_PanelStates.empty();
        if( panel )
        {
            trigger.m_Activity.m_ActionName = wxS( "agent.next_action.semantic_tick" );
            trigger.m_Reason = wxS( "grid_cell_left" );
            trigger.m_ContextSnapshot.m_PanelStates.front().m_FocusedGridNeighborsJson = wxS( "[]" );
            trigger.m_ContextSnapshot.m_PanelStates.insert( trigger.m_ContextSnapshot.m_PanelStates.begin(),
                    makeAgentPanelSelfSurfaceTrigger().m_ContextSnapshot.m_PanelStates.front() );
        }
        auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER( { wxS( "{\"decision_kind\":\"wait\"}" ) } );
        AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
        BOOST_CHECK( !runtime.Update( trigger ) );
        BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );
        const auto payload = nlohmann::json::parse( provider->m_Requests.front().m_UserText.ToStdString() );
        BOOST_REQUIRE_EQUAL( payload.size(), 1 );
        const auto& activation = payload.at( "activation" );
        BOOST_CHECK_EQUAL( activation.size(), panel ? 4U : 3U );
        BOOST_CHECK_EQUAL( activation.at( "event" ).get<std::string>(), trigger.m_Reason.ToStdString() );
        BOOST_CHECK_EQUAL( activation.at( "tool_state" ).get<std::string>(),
                           trigger.m_ContextSnapshot.m_ToolState.KindAsString().ToStdString() );
        const auto audit = nlohmann::json::parse( runtime.Steps().back().m_ObservationPacketJson.ToStdString() );
        BOOST_CHECK_EQUAL( activation.at( "work_state" ), audit.at( "kind" ) );
        BOOST_CHECK( audit.at( "structured_facts" ).contains( "attempt_policy" ) );
        if( panel )
        {
            const auto& focus = activation.at( "focus" );
            BOOST_CHECK_EQUAL( focus.at( "surface" ), "properties" );
            BOOST_CHECK_EQUAL( focus.at( "control" ), "net_class" );
            BOOST_CHECK( focus.at( "cell_empty" ).get<bool>() );
        }
    }
}


BOOST_AUTO_TEST_CASE( RuntimeEmptyReviewIdentifiesTheAttemptWithoutInjectingTheWorkspace )
{
    for( auto trigger : { makeViaTrigger(), makeRoutingTrigger(), makeAutofillTrigger() } )
    {
        trigger.m_Activity.m_Message = wxS( "AUDIT_ONLY_ACTIVITY" );
        auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
                { wxS( "{\"decision_kind\":\"attempt\"}" ), wxS( "{\"decision_kind\":\"abandon\"}" ) }, false );
        AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
        BOOST_CHECK( !runtime.Update( trigger ) );
        BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 2 );
        const auto& review = provider->m_Requests.back();
        BOOST_REQUIRE( review.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview );
        const auto body = nlohmann::json::parse( review.m_UserText.ToStdString() );
        const auto audit = nlohmann::json::parse( runtime.Steps().back().m_ObservationPacketJson.ToStdString() );
        BOOST_CHECK_EQUAL( body.at( "work_state" ), audit.at( "kind" ) );
        BOOST_CHECK_EQUAL( body.at( "observation_packet_id" ), audit.at( "observation_packet_id" ) );
        BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
        BOOST_CHECK_EQUAL( body.at( "attempt" ).at( "attempt_id" ), runtime.Attempts().front().m_Id );
        BOOST_CHECK_EQUAL( body.at( "attempt" ).size(), 1U );
        BOOST_CHECK( !body.contains( "observation" ) && !body.contains( "publish_contract" ) );
        BOOST_CHECK( audit.dump().find( "AUDIT_ONLY_ACTIVITY" ) != std::string::npos );
        BOOST_CHECK( !review.m_UserText.Contains( wxS( "AUDIT_ONLY_ACTIVITY" ) ) );
        BOOST_CHECK( AiTestOpenAiToolsJson( review.m_Context.m_Tools ).Contains( wxS( "observation_read" ) ) );
    }
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionKeepsLargeWorkspaceFactsBehindObservationTool )
{
    auto* provider = new OBSERVATION_READING_WAIT_PROVIDER;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    wxString sentinel = wxS( "HUGE_WORKSPACE_SENTINEL_" );
    sentinel.Pad( 1024 * 1024, wxS( 'x' ) );

    AI_OBJECT_REF largeObject = viaRef( 500, 500 );
    largeObject.m_DetailsJson =
            wxS( "{\"kind\":\"via\",\"sentinel\":\"" ) + sentinel
            + wxS( "\"}" );
    trigger.m_ContextSnapshot.m_VisibleObjects.push_back( largeObject );
    trigger.m_ContextSnapshot.m_Summary =
            wxS( "{\"kind\":\"pcb_board_summary\",\"sentinel\":\"" )
            + sentinel + wxS( "\"}" );
    wxString largeActivityMessage = wxS( "LARGE_ACTIVITY_MESSAGE_" );
    largeActivityMessage.Pad( 1024 * 1024, wxS( 'y' ) );
    trigger.m_Activity.m_Message = largeActivityMessage;

    BOOST_CHECK( !runtime.Update( trigger ).has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 2 );

    const AI_PROVIDER_REQUEST& request = provider->m_Requests.front();
    BOOST_CHECK_LT( request.m_UserText.length(), 16384 );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "HUGE_WORKSPACE_SENTINEL_" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains(
            wxS( "\"work_state_packet\"" ) ) );
    BOOST_CHECK( !request.m_UserText.Contains( wxS( "LARGE_ACTIVITY_MESSAGE_" ) ) );
    BOOST_CHECK( runtime.Steps().back().m_ObservationPacketJson.Contains(
            wxS( "\"message_truncated\":true" ) ) );

    const AI_PROVIDER_REQUEST& toolResultRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( toolResultRequest.m_ToolResults.size(), 1 );
    const wxString& toolResult =
            toolResultRequest.m_ToolResults.front().m_ResultJson;
    BOOST_CHECK_LT( toolResult.length(), 100 * 1024 );
    BOOST_CHECK( !toolResult.Contains( wxS( "HUGE_WORKSPACE_SENTINEL_" ) ) );
    BOOST_CHECK( toolResult.Contains( wxS( "[omitted oversized string]" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeAbandonsUnstructuredDecisionWithoutFallbackAttempt )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "I should try the next placement candidate." ) } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK_EQUAL( runtime.Attempts().size(), 0 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK_EQUAL(
            static_cast<int>( runtime.Steps().front().m_Status ),
            static_cast<int>( AI_NEXT_ACTION_STEP_STATUS::Abandoned ) );
    BOOST_CHECK( !runtime.Steps().front().m_LlmDecisionJson.Contains(
            wxS( "unstructured_decision_fallback" ) ) );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationAttemptPolicyUsesRejectHistory )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"reject_policy_probe\"}" ) } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> first =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( first.has_value() );
    BOOST_REQUIRE( runtime.Reject( first->m_Id ) );

    BOOST_CHECK( !runtime.Update( makeChangedViaTrigger() ).has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    const wxString& audit = runtime.Steps().back().m_ObservationPacketJson;
    BOOST_CHECK( audit.Contains(
            wxS( "\"attempt_policy\"" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"base_max_attempts\":3" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"max_attempts\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"reject_history_count\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"recent_reject_history\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectHistoryCapsRollbackRetryAttemptLoop )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"revise_after_reject\"}" ),
              publishReview() } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> first =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( first.has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_REQUIRE( runtime.Reject( first->m_Id ) );

    BOOST_CHECK( !runtime.Update( makeChangedViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( runtime.Attempts().size(), 2 );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );
    BOOST_CHECK_EQUAL( provider->m_Bodies.size(), 1 );
    BOOST_REQUIRE_GE( runtime.Steps().size(), 2 );
    BOOST_CHECK( runtime.Steps().back().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK_EQUAL( runtime.Steps().back().m_AttemptIds.size(), 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationAttemptPolicyUsesContextChurnHistory )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"churn_policy_probe\"}" ) } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE( runtime.Update( makeChangedViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Suggestions().size(), 2 );
    BOOST_CHECK( runtime.Suggestions().front().m_Status
                 == AI_SUGGESTION_STATUS::Superseded );

    AI_SUGGESTION_TRIGGER thirdTrigger = makeChangedViaTrigger();
    thirdTrigger.m_ContextVersion.m_ViewRevision = 7;
    thirdTrigger.m_ContextSnapshot.m_Version = thirdTrigger.m_ContextVersion;
    thirdTrigger.m_ContextSnapshot.m_ToolState.m_ContextVersion =
            thirdTrigger.m_ContextVersion;
    thirdTrigger.m_Activity.m_Sequence = 46;
    thirdTrigger.m_Reason = wxS( "context advanced again" );

    BOOST_CHECK( !runtime.Update( thirdTrigger ).has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const wxString& audit = runtime.Steps().back().m_ObservationPacketJson;
    BOOST_CHECK( audit.Contains(
            wxS( "\"attempt_policy\"" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"base_max_attempts\":3" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"max_attempts\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"context_churn_count\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"context_churn_history\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationAttemptPolicyUsesLatencyHistory )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"latency_policy_probe\"}" ) } );
    SLOW_PREVIEW_SESSION_VALIDATION_SERVICE validation;
    validation.m_SleepMs = 300;
    PASSING_SESSION_PREVIEW_SERVICE preview;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validation,
                                    &preview };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_GE( runtime.Attempts().front().m_BudgetCounters.m_WallTimeMs,
                    250 );

    BOOST_CHECK( !runtime.Update( makeChangedViaTrigger() ).has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    const wxString& audit = runtime.Steps().back().m_ObservationPacketJson;
    BOOST_CHECK( audit.Contains(
            wxS( "\"attempt_policy\"" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"base_max_attempts\":3" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"max_attempts\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"latency_over_budget_count\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"latency_over_budget_history\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationAttemptPolicyUsesCandidateQualityHistory )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"quality_policy_probe\"}" ) } );
    BLOCKING_ISSUE_SESSION_VALIDATION_SERVICE validation;
    PASSING_SESSION_PREVIEW_SERVICE           preview;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validation,
                                    &preview };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_gate_failed" ) ) );

    BOOST_CHECK( !runtime.Update( makeChangedViaTrigger() ).has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    const wxString& audit = runtime.Steps().back().m_ObservationPacketJson;
    BOOST_CHECK( audit.Contains(
            wxS( "\"attempt_policy\"" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"base_max_attempts\":3" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"max_attempts\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"candidate_quality_failure_count\":1" ) ) );
    BOOST_CHECK( audit.Contains(
            wxS( "\"candidate_quality_history\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationIncludesWorkStatePackets )
{
    auto* placementProvider = new OBSERVATION_READING_WAIT_PROVIDER;
    AI_NEXT_ACTION_RUNTIME placementRuntime{
            std::unique_ptr<AI_PROVIDER>( placementProvider ) };
    AI_SUGGESTION_TRIGGER placementTrigger = makeViaTrigger();
    placementTrigger.m_ContextSnapshot.m_Summary =
            wxS( "{\"kind\":\"pcb_board_summary\","
                 "\"board_edges_bbox\":{\"x\":0,\"y\":0,"
                 "\"width\":1000000,\"height\":500000},"
                 "\"layer_context\":{\"source\":\"board\","
                 "\"copper_layer_count\":2,\"enabled_layer_count\":4,"
                 "\"visible_layer_count\":3,"
                 "\"active_layer\":{\"name\":\"F.Cu\",\"copper\":true}},"
                 "\"constraint_facts\":{\"source\":\"board\","
                 "\"minimums\":{\"min_clearance\":125000,"
                 "\"min_track_width\":100000,\"min_via_size\":450000},"
                 "\"rule_area_count\":2,\"keepout_count\":1,"
                 "\"effective_constraints\":{"
                 "\"drc_engine_present\":true,\"rules_valid\":true,"
                 "\"geometry_dependent_rules_present\":true,"
                 "\"geometry_specific_rule_coverage\":[{"
                 "\"rule\":\"clearance\",\"geometry\":\"pad_to_track\","
                 "\"covered\":true,\"source\":\"DRC_ENGINE::EvalRules\"}],"
                 "\"worst_constraints\":[{\"type\":\"clearance\","
                 "\"value\":{\"min\":175000,\"has_min\":true}}],"
                 "\"pair_effective_constraints\":[{\"type\":\"clearance\","
                 "\"layer\":\"F.Cu\","
                 "\"value\":{\"min\":220000,\"has_min\":true},"
                 "\"evaluation_source\":\"DRC_ENGINE::EvalRules\"}]}},"
                 "\"placement_facts\":{\"source\":\"board\","
                 "\"footprint_count\":2,"
                 "\"footprints_with_courtyard_count\":2,"
                 "\"courtyard_pair_count\":1,"
                 "\"courtyard_overlap_count\":0,"
                 "\"minimum_courtyard_bbox_spacing\":150000,"
                 "\"minimum_non_overlapping_courtyard_bbox_spacing\":150000,"
                 "\"courtyard_pairs\":[{"
                 "\"kind\":\"footprint_courtyard_pair\","
                 "\"side\":\"front\","
                 "\"layer\":\"F.Courtyard\","
                 "\"bbox_spacing\":150000,"
                 "\"bbox_overlaps\":false,"
                 "\"source_footprint\":{\"label\":\"U1\","
                 "\"courtyard_bbox\":{\"x\":0,\"y\":0,"
                 "\"width\":100000,\"height\":100000}},"
                 "\"target_footprint\":{\"label\":\"U2\","
                 "\"courtyard_bbox\":{\"x\":250000,\"y\":0,"
                 "\"width\":100000,\"height\":100000}}}],"
                 "\"courtyard_pair_sample_truncated\":false}}" );
    placementTrigger.m_ContextSnapshot.m_ToolState.m_HasCursorBoardPosition = true;
    placementTrigger.m_ContextSnapshot.m_ToolState.m_CursorBoardPosition =
            VECTOR2I( 180, 80 );
    placementTrigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"cursor_region\":{\"x\":140,\"y\":80,"
                 "\"width\":100,\"height\":100},"
                 "\"net\":\"GND\",\"diameter\":600000,"
                 "\"drill\":300000,"
                 "\"layer_pair\":{\"start\":\"F.Cu\",\"end\":\"B.Cu\"},"
                 "\"viewport\":{\"center\":{\"x\":180,\"y\":80},"
                 "\"zoom\":3.0,\"width\":600,\"height\":400}}" );
    placementTrigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "place_candidate_1" ),
                           AI_CONTEXT_ANCHOR_KIND::PlacementCandidate,
                           wxS( "Place candidate 1" ), 220, 90 ) );
    placementTrigger.m_ContextSnapshot.m_VisibleObjects.push_back( footprintRef() );
    placementTrigger.m_ContextSnapshot.m_VisibleObjects.push_back( padRef() );
    placementTrigger.m_ContextSnapshot.m_VisibleObjects.push_back( keepoutRef() );

    BOOST_CHECK( !placementRuntime.Update( placementTrigger ).has_value() );
    BOOST_REQUIRE_EQUAL( placementProvider->m_Requests.size(), 2 );
    BOOST_CHECK( !placementProvider->m_Requests.front().m_UserText.Contains(
            wxS( "\"work_state_packet\"" ) ) );
    BOOST_CHECK( !placementProvider->m_Requests.front().m_UserText.Contains(
            wxS( "\"packet_kind\":\"placement\"" ) ) );
    BOOST_REQUIRE_EQUAL(
            placementProvider->m_Requests.back().m_ToolResults.size(), 1 );

    nlohmann::json placementResult = toolResultPayloadJson(
            placementProvider->m_Requests.back().m_ToolResults.front() );
    const nlohmann::json& placementPacket =
            placementResult["observation"]["structured_facts"]
                           ["work_state_packet"];
    BOOST_CHECK_EQUAL( placementPacket["packet_kind"].get<std::string>(),
                       "placement" );
    BOOST_CHECK_EQUAL( placementPacket["placeable_kind"].get<std::string>(),
                       "via" );
    BOOST_CHECK_EQUAL( placementPacket["visible_object_count"].get<int>(), 6 );
    BOOST_REQUIRE( placementPacket.contains( "planning_target" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["planning_target"]["kind"].get<std::string>(),
            "place_current_item" );
    BOOST_CHECK_EQUAL(
            placementPacket["planning_target"]["placeable_kind"].get<std::string>(),
            "via" );
    BOOST_CHECK( placementPacket["planning_target"]["click_required_to_materialize"]
                         .get<bool>() );
    BOOST_REQUIRE( placementPacket.contains( "board_context_summary" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["board_context_summary"]["source"].get<std::string>(),
            "context_summary.pcb_board_summary" );
    BOOST_CHECK_EQUAL(
            placementPacket["board_context_summary"]["board_edges_bbox"]["width"]
                    .get<int>(),
            1000000 );
    BOOST_CHECK_EQUAL(
            placementPacket["board_context_summary"]["layer_context"]
                    ["active_layer"]["name"].get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            placementPacket["board_context_summary"]["layer_context"]
                    ["visible_layer_count"].get<int>(),
            3 );
    BOOST_REQUIRE( placementPacket.contains( "constraint_summary" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["constraint_summary"]["source"].get<std::string>(),
            "context_summary.constraint_facts" );
    BOOST_CHECK_EQUAL(
            placementPacket["constraint_summary"]["minimums"]["min_clearance"].get<int>(),
            125000 );
    BOOST_CHECK_EQUAL(
            placementPacket["constraint_summary"]["rule_area_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            placementPacket["constraint_summary"]["keepout_count"].get<int>(),
            1 );
    BOOST_CHECK(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["drc_engine_present"].get<bool>() );
    BOOST_CHECK(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["geometry_dependent_rules_present"].get<bool>() );
    BOOST_REQUIRE_EQUAL(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["geometry_specific_rule_coverage"].size(),
            1 );
    BOOST_CHECK_EQUAL(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["geometry_specific_rule_coverage"].at( 0 )["geometry"]
                    .get<std::string>(),
            "pad_to_track" );
    BOOST_REQUIRE_EQUAL(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["worst_constraints"].size(),
            1 );
    BOOST_REQUIRE_EQUAL(
            placementPacket["constraint_summary"]["effective_constraints"]
                    ["pair_effective_constraints"].size(),
            1 );
    BOOST_REQUIRE( placementPacket.contains( "placement_anchors" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["placement_anchors"].size(), 1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_anchors"].at( 0 )["id"].get<std::string>(),
            "place_candidate_1" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_anchors"].at( 0 )["position"]["x"].get<int>(),
            220 );
    BOOST_REQUIRE(
            placementPacket["placement_anchors"].at( 0 ).contains( "provenance" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_anchors"].at( 0 )["provenance"]["source"]
                    .get<std::string>(),
            "context_anchor" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_anchors"].at( 0 )["provenance"]["source_id"]
                    .get<std::string>(),
            "place_candidate_1" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_anchors"].at( 0 )["provenance"]["editor_kind"]
                    .get<std::string>(),
            "pcb" );
    BOOST_CHECK(
            placementPacket["placement_anchors"].at( 0 )["provenance"]["has_position"]
                    .get<bool>() );
    BOOST_CHECK(
            !placementPacket["placement_anchors"].at( 0 )["provenance"]
                     ["details_present"].get<bool>() );
    BOOST_REQUIRE( placementPacket.contains( "placement_candidate_facts" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["placement_candidate_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["anchor_id"]
                    .get<std::string>(),
            "place_candidate_1" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["reference_position"]
                    ["x"].get<int>(),
            180 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["candidate_position"]
                    ["x"].get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["dx"].get<int>(),
            40 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["dy"].get<int>(),
            10 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["manhattan_distance"]
                    .get<int>(),
            50 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )["placeable_kind"]
                    .get<std::string>(),
            "via" );
    BOOST_REQUIRE(
            placementPacket["placement_candidate_facts"].at( 0 )
                    .contains( "interaction_semantics" ) );
    const nlohmann::json& placementInteraction =
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["interaction_semantics"];
    BOOST_CHECK_EQUAL( placementInteraction["mode"].get<std::string>(),
                       "active_interactive_placement" );
    BOOST_CHECK_EQUAL( placementInteraction["planning_target"].get<std::string>(),
                       "place_current_item" );
    BOOST_CHECK_EQUAL( placementInteraction["placement_anchor_source"].get<std::string>(),
                       "placement_anchor" );
    BOOST_CHECK( placementInteraction["cursor_attached_item"].get<bool>() );
    BOOST_CHECK( placementInteraction["manual_click_to_materialize"].get<bool>() );
    BOOST_CHECK( placementInteraction["manual_click_supersedes_attempt"].get<bool>() );
    BOOST_CHECK( placementInteraction["preview_must_be_rebased_after_click"].get<bool>() );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["method"].get<std::string>(),
            "session.create_via" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]
                    ["position"]["x"]
                    .get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]
                    ["net"].get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]
                    ["diameter"].get<int>(),
            600000 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]
                    ["drill"].get<int>(),
            300000 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]
                    ["layer_pair"]["start"]
                    .get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_render_region"]["source"].get<std::string>(),
            "placement_candidate_region" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_render_region"]["mode"].get<std::string>(),
            "placement_candidate_review" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_render_region"]["bbox"]["x"].get<int>(),
            170 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_render_region"]["bbox"]["y"].get<int>(),
            40 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_facts"].at( 0 )
                    ["suggested_render_region"]["bbox"]["width"].get<int>(),
            100 );
    BOOST_REQUIRE( placementPacket.contains( "placement_candidate_summary" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["source"].get<std::string>(),
            "placement_candidate_facts" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["candidate_count"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["nearest_manhattan_distance"]
                    .get<int>(),
            50 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["top_anchor_id"]
                    .get<std::string>(),
            "place_candidate_1" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["top_placeable_kind"]
                    .get<std::string>(),
            "via" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["top_candidate_position"]["x"]
                    .get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]
                    ["top_suggested_atomic_arguments"]["method"].get<std::string>(),
            "session.create_via" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]
                    ["top_suggested_atomic_arguments"]["arguments"]
                    ["position"]["x"].get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_candidate_summary"]["top_candidate_obstacle_count"]
                    .get<int>(),
            3 );
    BOOST_REQUIRE(
            placementPacket["placement_candidate_facts"].at( 0 )
                    .contains( "candidate_obstacle_facts" ) );

    std::set<std::string> placementCandidateObstacleLabels;

    for( const nlohmann::json& fact : placementPacket["placement_candidate_facts"]
                                              .at( 0 )["candidate_obstacle_facts"] )
    {
        placementCandidateObstacleLabels.insert( fact["label"].get<std::string>() );
    }

    BOOST_CHECK( placementCandidateObstacleLabels.find( "via:200,50" )
                 != placementCandidateObstacleLabels.end() );
    BOOST_CHECK( placementCandidateObstacleLabels.find( "footprint:U1" )
                 != placementCandidateObstacleLabels.end() );
    BOOST_CHECK( placementCandidateObstacleLabels.find( "keepout:J1" )
                 != placementCandidateObstacleLabels.end() );
    BOOST_CHECK( placementCandidateObstacleLabels.find( "via:100,50" )
                 == placementCandidateObstacleLabels.end() );
    BOOST_CHECK( placementCandidateObstacleLabels.find( "via:300,50" )
                 == placementCandidateObstacleLabels.end() );
    BOOST_REQUIRE( placementPacket.contains( "visible_object_summaries" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["visible_object_summaries"].size(), 6 );
    BOOST_CHECK_EQUAL(
            placementPacket["visible_object_summaries"].at( 0 )["label"].get<std::string>(),
            "via:100,50" );
    BOOST_CHECK_EQUAL(
            placementPacket["visible_object_summaries"].at( 0 )["details"]["position"]["x"]
                    .get<int>(),
            100 );
    BOOST_REQUIRE( placementPacket.contains( "placement_obstacle_facts" ) );
    BOOST_REQUIRE_GE( placementPacket["placement_obstacle_facts"].size(), 4 );

    bool sawViaObstacle = false;
    bool sawFootprintObstacle = false;
    bool sawPadObstacle = false;

    for( const nlohmann::json& fact : placementPacket["placement_obstacle_facts"] )
    {
        if( fact.value( "kind", "" ) == "via_obstacle"
            && fact["position"]["x"].get<int>() == 100
            && fact["diameter"].get<int>() == 600000 )
        {
            sawViaObstacle = true;
        }

        if( fact.value( "kind", "" ) == "footprint_obstacle"
            && fact.value( "reference", "" ) == "U1"
            && fact.value( "value", "" ) == "LDO-3V3"
            && fact["bbox"]["x"].get<int>() == 150 )
        {
            sawFootprintObstacle = true;
        }

        if( fact.value( "kind", "" ) == "pad_obstacle"
            && fact.value( "footprint_reference", "" ) == "U4"
            && fact.value( "footprint_value", "" ) == "SensorAFE"
            && fact.value( "pad_number", "" ) == "1"
            && fact["position"]["x"].get<int>() == 240 )
        {
            sawPadObstacle = true;
        }
    }

    BOOST_CHECK( sawViaObstacle );
    BOOST_CHECK( sawPadObstacle );
    BOOST_CHECK( sawFootprintObstacle );
    BOOST_REQUIRE( placementPacket.contains( "placement_keepout_facts" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["placement_keepout_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_keepout_facts"].at( 0 )["kind"].get<std::string>(),
            "keepout" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_keepout_facts"].at( 0 )["bbox"]["width"].get<int>(),
            90 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_keepout_facts"].at( 0 )["zone_kind"].get<std::string>(),
            "keepout" );
    BOOST_CHECK(
            placementPacket["placement_keepout_facts"].at( 0 )["keepout"]["tracks"]
                    .get<bool>() );
    BOOST_REQUIRE( placementPacket.contains( "placement_footprint_geometry_facts" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["placement_footprint_geometry_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_footprint_geometry_facts"].at( 0 )["reference"]
                    .get<std::string>(),
            "U1" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_footprint_geometry_facts"].at( 0 )["value"]
                    .get<std::string>(),
            "LDO-3V3" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_footprint_geometry_facts"].at( 0 )
                    ["courtyard_bbox"]["width"].get<int>(),
            120 );
    BOOST_REQUIRE( placementPacket.contains( "placement_context_facts" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]["footprint_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]
                    ["footprints_with_courtyard_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]["courtyard_pair_count"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]["courtyard_overlap_count"].get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]
                    ["minimum_courtyard_bbox_spacing"].get<int>(),
            150000 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_context_facts"]
                    ["minimum_non_overlapping_courtyard_bbox_spacing"].get<int>(),
            150000 );
    BOOST_REQUIRE( placementPacket.contains( "placement_courtyard_pair_facts" ) );
    BOOST_REQUIRE_EQUAL( placementPacket["placement_courtyard_pair_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_courtyard_pair_facts"].at( 0 )["kind"]
                    .get<std::string>(),
            "footprint_courtyard_pair" );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_courtyard_pair_facts"].at( 0 )
                    ["bbox_spacing"].get<int>(),
            150000 );
    BOOST_CHECK(
            !placementPacket["placement_courtyard_pair_facts"].at( 0 )
                     ["bbox_overlaps"].get<bool>() );
    BOOST_CHECK_EQUAL(
            placementPacket["placement_courtyard_pair_facts"].at( 0 )
                    ["source_footprint"]["label"].get<std::string>(),
            "U1" );
    BOOST_REQUIRE( placementPacket.contains( "locality_region" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["locality_region"]["source"].get<std::string>(),
            "cursor_region" );
    BOOST_CHECK_EQUAL(
            placementPacket["locality_region"]["bbox"]["x"].get<int>(),
            90 );
    BOOST_REQUIRE( placementPacket.contains( "local_obstacle_facts" ) );

    std::set<std::string> localObstacleLabels;

    for( const nlohmann::json& fact : placementPacket["local_obstacle_facts"] )
        localObstacleLabels.insert( fact["label"].get<std::string>() );

    BOOST_CHECK( localObstacleLabels.find( "via:100,50" )
                 != localObstacleLabels.end() );
    BOOST_CHECK( localObstacleLabels.find( "footprint:U1" )
                 != localObstacleLabels.end() );
    BOOST_CHECK( localObstacleLabels.find( "via:300,50" )
                 == localObstacleLabels.end() );
    BOOST_REQUIRE( placementPacket.contains( "local_obstacle_summary" ) );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["source"].get<std::string>(),
            "local_obstacle_facts" );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["locality_source"].get<std::string>(),
            "cursor_region" );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["obstacle_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["nearest_obstacle_distance"]
                    .get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["distance_metric"]
                    .get<std::string>(),
            "manhattan_bbox_gap" );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["kind_counts"]
                    ["via_obstacle"].dump(),
            "1" );
    BOOST_CHECK_EQUAL(
            placementPacket["local_obstacle_summary"]["kind_counts"]
                    ["footprint_obstacle"].dump(),
            "1" );

    auto* routingProvider = new OBSERVATION_READING_WAIT_PROVIDER;
    AI_NEXT_ACTION_RUNTIME routingRuntime{
            std::unique_ptr<AI_PROVIDER>( routingProvider ) };
    AI_SUGGESTION_TRIGGER routingTrigger = makeRoutingTrigger();
    routingTrigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "route_start" ),
                           AI_CONTEXT_ANCHOR_KIND::RouteStart,
                           wxS( "Route start" ), 100, 200 ) );
    routingTrigger.m_ContextSnapshot.m_Anchors.push_back(
            contextAnchor( wxS( "route_candidate_1" ),
                           AI_CONTEXT_ANCHOR_KIND::RouteCandidate,
                           wxS( "Route candidate 1" ), 320, 200 ) );
    routingTrigger.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( "{\"net\":\"GND\",\"layer\":\"F.Cu\",\"width\":30,"
                 "\"start\":{\"x\":100,\"y\":200},"
                 "\"cursor\":{\"x\":260,\"y\":200},"
                 "\"cursor_region\":{\"x\":250,\"y\":210,"
                 "\"width\":180,\"height\":120}}" );
    routingTrigger.m_ContextSnapshot.m_Summary =
            wxS( "{\"kind\":\"pcb_board_summary\","
                 "\"constraint_facts\":{\"source\":\"board\","
                 "\"minimums\":{\"min_clearance\":90000,"
                 "\"min_track_width\":75000},"
                 "\"rule_area_count\":0,\"keepout_count\":0,"
                 "\"effective_constraints\":{"
                 "\"drc_engine_present\":true,\"rules_valid\":true,"
                 "\"worst_constraints\":[{\"type\":\"track_width\","
                 "\"value\":{\"min\":75000,\"has_min\":true}}]}},"
                 "\"connectivity_summary\":{\"source\":\"board_connectivity\","
                 "\"present\":true,\"net_count\":2,\"node_count\":7,"
                 "\"pad_count\":3,\"ratsnest_unconnected_count\":3,"
                 "\"visible_ratsnest_unconnected_count\":1,"
                 "\"local_ratsnest_line_count\":1,"
                 "\"net_component_summaries\":[{\"net_code\":1,"
                 "\"net_name\":\"GND\",\"component_count\":2,"
                 "\"ratsnest_component_edge_count\":1}],"
                 "\"net_component_summary_sample_truncated\":false,"
                 "\"component_graph_nodes\":[{\"id\":\"U1.1\","
                 "\"net_code\":1,\"net_name\":\"GND\"},"
                 "{\"id\":\"U2.1\",\"net_code\":1,\"net_name\":\"GND\"},"
                 "{\"id\":\"U3.1\",\"net_code\":1,\"net_name\":\"GND\"}],"
                 "\"component_graph_edges\":[{\"from\":\"U1.1\","
                 "\"to\":\"U2.1\",\"net_code\":1,\"net_name\":\"GND\","
                 "\"kind\":\"ratsnest\",\"visible\":true,"
                 "\"estimated_manhattan_length\":420,"
                 "\"source\":{\"position\":{\"x\":100,\"y\":200},"
                 "\"item_uuid\":\"u1\",\"item_type\":1},"
                 "\"target\":{\"position\":{\"x\":320,\"y\":200},"
                 "\"item_uuid\":\"u2\",\"item_type\":1}},"
                 "{\"from\":\"U1.1\",\"to\":\"U3.1\","
                 "\"net_code\":1,\"net_name\":\"GND\","
                 "\"kind\":\"ratsnest\",\"visible\":false,"
                 "\"estimated_manhattan_length\":100,"
                 "\"source\":{\"position\":{\"x\":100,\"y\":200},"
                 "\"item_uuid\":\"u1\",\"item_type\":1},"
                 "\"target\":{\"position\":{\"x\":180,\"y\":220},"
                 "\"item_uuid\":\"u3\",\"item_type\":1}}],"
                 "\"unconnected_edges\":[{\"net_code\":1,"
                 "\"net_name\":\"GND\",\"visible\":true}],"
                 "\"unconnected_edge_sample_truncated\":false},"
                 "\"net_facts\":[{\"code\":1,\"name\":\"GND\","
                 "\"routed_track_length\":780,\"routed_track_segment_count\":3,"
                 "\"routed_via_count\":2,"
                 "\"routed_layer_lengths\":[{\"layer\":\"F.Cu\","
                 "\"routed_track_length\":780,"
                 "\"routed_track_segment_count\":3},"
                 "{\"layer\":\"B.Cu\",\"routed_track_length\":120,"
                 "\"routed_track_segment_count\":1}],"
                 "\"netclass\":{\"name\":\"Default\",\"clearance\":90000,"
                 "\"track_width\":150000,\"via_diameter\":450000,"
                 "\"via_drill\":250000},"
                 "\"topology\":{\"node_count\":7,\"component_count\":2,"
                 "\"visible_unconnected_edge_count\":1}}]}" );
    routingTrigger.m_ContextSnapshot.m_VisibleObjects.push_back(
            viaRef( 400, 220, wxS( "GND" ) ) );
    routingTrigger.m_ContextSnapshot.m_VisibleObjects.push_back( padRef() );
    routingTrigger.m_ContextSnapshot.m_VisibleObjects.push_back(
            trackRef( 180, 210, 300, 210, wxS( "GND" ) ) );
    routingTrigger.m_ContextSnapshot.m_VisibleObjects.push_back(
            trackRef( 1000, 1000, 1200, 1000, wxS( "GND" ) ) );

    BOOST_CHECK( !routingRuntime.Update( routingTrigger ).has_value() );
    BOOST_REQUIRE_EQUAL( routingProvider->m_Requests.size(), 2 );
    BOOST_CHECK( !routingProvider->m_Requests.front().m_UserText.Contains(
            wxS( "\"packet_kind\":\"routing\"" ) ) );
    BOOST_REQUIRE_EQUAL(
            routingProvider->m_Requests.back().m_ToolResults.size(), 1 );

    nlohmann::json routingResult = toolResultPayloadJson(
            routingProvider->m_Requests.back().m_ToolResults.front() );
    const nlohmann::json& routingPacket =
            routingResult["observation"]["structured_facts"]
                         ["work_state_packet"];
    BOOST_CHECK_EQUAL( routingPacket["packet_kind"].get<std::string>(),
                       "routing" );
    BOOST_CHECK( routingPacket["routing_active"].get<bool>() );
    BOOST_REQUIRE( routingPacket.contains( "planning_target" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["planning_target"]["kind"].get<std::string>(),
            "next_landing_from_current_route_head" );
    BOOST_CHECK_EQUAL(
            routingPacket["planning_target"]["net"].get<std::string>(),
            "GND" );
    BOOST_CHECK( routingPacket["planning_target"]["cursor_is_sorting_hint"]
                         .get<bool>() );
    BOOST_REQUIRE( routingPacket.contains( "constraint_summary" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["constraint_summary"]["source"].get<std::string>(),
            "context_summary.constraint_facts" );
    BOOST_CHECK_EQUAL(
            routingPacket["constraint_summary"]["minimums"]["min_track_width"].get<int>(),
            75000 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["constraint_summary"]["effective_constraints"]
                    ["worst_constraints"].size(),
            1 );
    BOOST_REQUIRE( routingPacket.contains( "connectivity_summary" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["connectivity_summary"]["source"].get<std::string>(),
            "context_summary.connectivity_summary" );
    BOOST_CHECK( routingPacket["connectivity_summary"]["present"].get<bool>() );
    BOOST_CHECK_EQUAL(
            routingPacket["connectivity_summary"]["ratsnest_unconnected_count"]
                    .get<int>(),
            3 );
    BOOST_CHECK_EQUAL(
            routingPacket["connectivity_summary"]["visible_ratsnest_unconnected_count"]
                    .get<int>(),
            1 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["connectivity_summary"]["net_component_summaries"].size(),
            1 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["connectivity_summary"]["component_graph_nodes"].size(),
            3 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["connectivity_summary"]["component_graph_edges"].size(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["connectivity_summary"]["component_graph_edges"]
                    .at( 0 )["from"].get<std::string>(),
            "U1.1" );
    BOOST_REQUIRE_EQUAL(
            routingPacket["connectivity_summary"]["unconnected_edges"].size(),
            1 );
    BOOST_REQUIRE( routingPacket.contains( "active_net_summary" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["source"].get<std::string>(),
            "context_summary.net_facts" );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["name"].get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["netclass"]["track_width"].get<int>(),
            150000 );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["topology"]
                    ["visible_unconnected_edge_count"].get<int>(),
            1 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["active_net_summary"]["component_graph_nodes"].size(),
            3 );
    BOOST_REQUIRE_EQUAL(
            routingPacket["active_net_summary"]["component_graph_edges"].size(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["component_graph_edges"]
                    .at( 0 )["kind"].get<std::string>(),
            "ratsnest" );
    BOOST_CHECK_EQUAL(
            routingPacket["active_net_summary"]["component_graph_edges"]
                    .at( 0 )["from"].get<std::string>(),
            "U1.1" );
    BOOST_REQUIRE( routingPacket.contains( "routing_progress_facts" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["source"].get<std::string>(),
            "active_net_summary.component_graph_edges" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["active_net"].get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["remaining_component_edge_count"]
                    .get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]
                    ["visible_remaining_component_edge_count"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]
                    ["remaining_estimated_manhattan_length"].get<int>(),
            520 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]
                    ["shortest_remaining_estimated_manhattan_length"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["routed_track_length"].get<int>(),
            780 );
    BOOST_REQUIRE( routingPacket["routing_progress_facts"].contains(
            "routed_track_segment_count" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["routed_track_segment_count"].get<int>(),
            3 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["routed_via_count"].get<int>(),
            2 );
    BOOST_REQUIRE( routingPacket["routing_progress_facts"].contains(
            "routed_layer_lengths" ) );
    BOOST_REQUIRE_EQUAL(
            routingPacket["routing_progress_facts"]["routed_layer_lengths"].size(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["routed_layer_lengths"].at( 0 )
                    ["layer"].get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["routed_layer_lengths"].at( 0 )
                    ["routed_track_length"].get<int>(),
            780 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["active_layer"].get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]
                    ["active_layer_routed_track_length"].get<int>(),
            780 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]
                    ["active_layer_routed_track_segment_count"].get<int>(),
            3 );
    BOOST_REQUIRE( routingPacket.contains(
            "routing_layer_reachability_facts" ) );
    BOOST_REQUIRE_EQUAL(
            routingPacket["routing_layer_reachability_facts"].size(), 1 );
    const nlohmann::json& activeLayerReachability =
            routingPacket["routing_layer_reachability_facts"].at( 0 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["source"].get<std::string>(),
            "active_net_summary.component_graph_edges+mode_context.layer" );
    BOOST_CHECK_EQUAL( activeLayerReachability["layer"].get<std::string>(),
                       "F.Cu" );
    BOOST_CHECK( activeLayerReachability["active_layer"].get<bool>() );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["candidate_edge_count"].get<int>(), 2 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["visible_candidate_edge_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["estimated_manhattan_length"].get<int>(), 520 );
    BOOST_CHECK(
            !activeLayerReachability["requires_layer_switch"].get<bool>() );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["via_transition_count_estimate"].get<int>(), 0 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["routed_track_length"].get<int>(), 780 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["routed_track_segment_count"].get<int>(), 3 );
    BOOST_CHECK_EQUAL(
            activeLayerReachability["cost_model"].get<std::string>(),
            "heuristic_manhattan_active_layer" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_progress_facts"]["estimated_total_work_length"]
                    .get<int>(),
            1300 );
    BOOST_REQUIRE( routingPacket.contains( "routing_reachability_facts" ) );
    BOOST_REQUIRE_EQUAL( routingPacket["routing_reachability_facts"].size(), 2 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["source"]
                    .get<std::string>(),
            "active_net_summary.component_graph_edges" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["active_net"]
                    .get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["from"]
                    .get<std::string>(),
            "U1.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["to"]
                    .get<std::string>(),
            "U2.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["edge_kind"]
                    .get<std::string>(),
            "ratsnest" );
    BOOST_CHECK(
            routingPacket["routing_reachability_facts"].at( 0 )["visible"]
                    .get<bool>() );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["estimated_manhattan_length"].get<int>(),
            420 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["from_endpoint"]["position"]["x"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["to_endpoint"]["position"]["x"].get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["route_head"]["x"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["route_head_to_from_endpoint_manhattan"].get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["route_head_to_to_endpoint_manhattan"].get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["nearest_endpoint_role"].get<std::string>(),
            "from" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_landing_endpoint_role"].get<std::string>(),
            "to" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_landing_endpoint"]["position"]["x"].get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["method"].get<std::string>(),
            "session.create_track_segment" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["start"]["x"]
                    .get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["end"]["x"]
                    .get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["net"]
                    .get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["layer"]
                    .get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["width"]
                    .get<int>(),
            30 );
    BOOST_REQUIRE(
            routingPacket["routing_reachability_facts"].at( 0 )
                    .contains( "layer_reachability" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["layer_reachability"]["source"].get<std::string>(),
            "mode_context.layer" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["layer_reachability"]["active_layer"].get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["layer_reachability"]["candidate_layer"].get<std::string>(),
            "F.Cu" );
    BOOST_CHECK(
            !routingPacket["routing_reachability_facts"].at( 0 )
                     ["layer_reachability"]["requires_layer_switch"].get<bool>() );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_render_region"]["source"].get<std::string>(),
            "routing_reachability_swept_bbox" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_render_region"]["mode"].get<std::string>(),
            "routing_reachability_review" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_render_region"]["bbox"]["x"].get<int>(),
            85 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["suggested_render_region"]["bbox"]["width"].get<int>(),
            250 );
    BOOST_REQUIRE(
            routingPacket["routing_reachability_facts"].at( 0 )
                    .contains( "reachability_obstacle_facts" ) );
    BOOST_REQUIRE(
            routingPacket["routing_reachability_facts"].at( 0 )
                    .contains( "router_cost_hint" ) );
    const nlohmann::json& routerCostHint =
            routingPacket["routing_reachability_facts"].at( 0 )
                    ["router_cost_hint"];
    BOOST_CHECK_EQUAL( routerCostHint["source"].get<std::string>(),
                       "routing_reachability_fact" );
    BOOST_CHECK_EQUAL( routerCostHint["cost_model"].get<std::string>(),
                       "heuristic_manhattan_obstacle_layer" );
    BOOST_CHECK_EQUAL(
            routerCostHint["route_head_to_nearest_endpoint_manhattan"].get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routerCostHint["remaining_endpoint_span_manhattan"].get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            routerCostHint["candidate_obstacle_count"].get<int>(), 2 );
    BOOST_CHECK(
            !routerCostHint["requires_layer_switch"].get<bool>() );
    BOOST_CHECK_EQUAL(
            routerCostHint["via_transition_count_estimate"].get<int>(), 0 );
    BOOST_CHECK( routerCostHint["review_required"].get<bool>() );

    std::set<std::string> reachabilityObstacleLabels;

    for( const nlohmann::json& fact :
         routingPacket["routing_reachability_facts"].at( 0 )
                 ["reachability_obstacle_facts"] )
    {
        reachabilityObstacleLabels.insert( fact["label"].get<std::string>() );
    }

    BOOST_CHECK( reachabilityObstacleLabels.find( "track:180,210->300,210" )
                 != reachabilityObstacleLabels.end() );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["from_node"]
                    ["id"].get<std::string>(),
            "U1.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["to_node"]
                    ["id"].get<std::string>(),
            "U2.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["priority_rank"]
                    .get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 0 )["priority_reason"]
                    .get<std::string>(),
            "visible_remaining_connection" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 1 )["to"]
                    .get<std::string>(),
            "U3.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 1 )["priority_rank"]
                    .get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_facts"].at( 1 )["priority_reason"]
                    .get<std::string>(),
            "shorter_estimated_connection" );
    BOOST_REQUIRE( routingPacket.contains( "routing_reachability_summary" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["source"].get<std::string>(),
            "routing_reachability_facts" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["active_net"].get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["candidate_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["visible_candidate_count"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]
                    ["shortest_estimated_manhattan_length"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]
                    ["visible_shortest_estimated_manhattan_length"].get<int>(),
            420 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["top_priority_rank"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["top_priority_reason"]
                    .get<std::string>(),
            "visible_remaining_connection" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["top_from"].get<std::string>(),
            "U1.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["top_to"].get<std::string>(),
            "U2.1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]
                    ["top_suggested_landing_endpoint"]["position"]["x"].get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_reachability_summary"]["top_router_cost_hint"]
                    ["candidate_obstacle_count"].get<int>(),
            2 );
    BOOST_REQUIRE( routingPacket.contains( "active_route_segment" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["active_route_segment"]["start"]["x"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["active_route_segment"]["end"]["x"].get<int>(),
            260 );
    BOOST_CHECK_EQUAL(
            routingPacket["active_route_segment"]["end_source"].get<std::string>(),
            "mode_context.cursor" );
    BOOST_REQUIRE( routingPacket.contains( "route_anchors" ) );
    BOOST_REQUIRE_EQUAL( routingPacket["route_anchors"].size(), 2 );
    BOOST_CHECK_EQUAL(
            routingPacket["route_anchors"].at( 1 )["id"].get<std::string>(),
            "route_candidate_1" );
    BOOST_CHECK_EQUAL(
            routingPacket["route_anchors"].at( 1 )["position"]["x"].get<int>(),
            320 );
    BOOST_REQUIRE(
            routingPacket["route_anchors"].at( 1 ).contains( "provenance" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["route_anchors"].at( 1 )["provenance"]["source"]
                    .get<std::string>(),
            "context_anchor" );
    BOOST_CHECK_EQUAL(
            routingPacket["route_anchors"].at( 1 )["provenance"]["source_id"]
                    .get<std::string>(),
            "route_candidate_1" );
    BOOST_CHECK_EQUAL(
            routingPacket["route_anchors"].at( 1 )["provenance"]["editor_kind"]
                    .get<std::string>(),
            "pcb" );
    BOOST_CHECK(
            routingPacket["route_anchors"].at( 1 )["provenance"]["has_position"]
                    .get<bool>() );
    BOOST_CHECK(
            !routingPacket["route_anchors"].at( 1 )["provenance"]["details_present"]
                     .get<bool>() );
    BOOST_REQUIRE( routingPacket.contains( "routing_corridor_facts" ) );
    BOOST_REQUIRE_EQUAL( routingPacket["routing_corridor_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["anchor_id"].get<std::string>(),
            "route_candidate_1" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["start"]["x"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["end"]["x"].get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["dx"].get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["dy"].get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["corridor_bbox"]["x"].get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["corridor_bbox"]["y"].get<int>(),
            200 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["corridor_bbox"]["width"]
                    .get<int>(),
            220 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["corridor_bbox"]["height"]
                    .get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["corridor_bbox"]["center"]
                    ["x"].get<int>(),
            210 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["width"].get<int>(),
            30 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["method"].get<std::string>(),
            "session.create_track_segment" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["start"]["x"]
                    .get<int>(),
            100 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["end"]["x"]
                    .get<int>(),
            320 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["net"]
                    .get<std::string>(),
            "GND" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["layer"]
                    .get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["suggested_atomic_arguments"]["arguments"]["width"]
                    .get<int>(),
            30 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["swept_bbox"]["x"].get<int>(),
            85 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["swept_bbox"]["y"].get<int>(),
            185 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["swept_bbox"]["width"]
                    .get<int>(),
            250 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["swept_bbox"]["height"]
                    .get<int>(),
            30 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["suggested_render_region"]
                    ["source"].get<std::string>(),
            "routing_corridor_swept_bbox" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["suggested_render_region"]
                    ["mode"].get<std::string>(),
            "routing_corridor_review" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["suggested_render_region"]
                    ["bbox"]["x"].get<int>(),
            85 );
    BOOST_REQUIRE(
            routingPacket["routing_corridor_facts"].at( 0 )
                    .contains( "corridor_obstacle_facts" ) );

    std::set<std::string> corridorObstacleLabels;

    for( const nlohmann::json& fact : routingPacket["routing_corridor_facts"]
                                              .at( 0 )["corridor_obstacle_facts"] )
    {
        corridorObstacleLabels.insert( fact["label"].get<std::string>() );
    }

    BOOST_CHECK( corridorObstacleLabels.find( "track:180,210->300,210" )
                 != corridorObstacleLabels.end() );
    BOOST_CHECK( corridorObstacleLabels.find( "pad:U4.1" )
                 != corridorObstacleLabels.end() );
    BOOST_CHECK( corridorObstacleLabels.find( "via:400,220" )
                 == corridorObstacleLabels.end() );
    BOOST_CHECK( corridorObstacleLabels.find( "track:1000,1000->1200,1000" )
                 == corridorObstacleLabels.end() );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["segment_style"]
                    .get<std::string>(),
            "horizontal" );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["manhattan_length"]
                    .get<int>(),
            220 );
    BOOST_CHECK(
            routingPacket["routing_corridor_facts"].at( 0 )["cursor_is_sorting_hint"]
                    .get<bool>() );
    BOOST_REQUIRE(
            routingPacket["routing_corridor_facts"].at( 0 )
                    .contains( "interaction_semantics" ) );
    const nlohmann::json& corridorInteraction =
            routingPacket["routing_corridor_facts"].at( 0 )
                    ["interaction_semantics"];
    BOOST_CHECK_EQUAL( corridorInteraction["mode"].get<std::string>(),
                       "active_interactive_routing" );
    BOOST_CHECK_EQUAL( corridorInteraction["planning_target"].get<std::string>(),
                       "next_landing_from_current_route_head" );
    BOOST_CHECK_EQUAL( corridorInteraction["route_head_source"].get<std::string>(),
                       "mode_context.start" );
    BOOST_CHECK_EQUAL( corridorInteraction["landing_anchor_source"].get<std::string>(),
                       "route_anchor" );
    BOOST_CHECK( corridorInteraction["cursor_is_sorting_hint"].get<bool>() );
    BOOST_CHECK( corridorInteraction["manual_click_to_materialize"].get<bool>() );
    BOOST_CHECK( corridorInteraction["manual_click_supersedes_attempt"].get<bool>() );
    BOOST_CHECK( corridorInteraction["preview_must_be_rebased_after_click"].get<bool>() );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["cursor"]["x"].get<int>(),
            260 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["cursor_dx"].get<int>(),
            60 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["cursor_dy"].get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["cursor_manhattan_distance"]
                    .get<int>(),
            60 );
    BOOST_CHECK_EQUAL(
            routingPacket["routing_corridor_facts"].at( 0 )["net"].get<std::string>(),
            "GND" );
    BOOST_REQUIRE( routingPacket.contains( "visible_object_summaries" ) );
    BOOST_REQUIRE_EQUAL( routingPacket["visible_object_summaries"].size(), 5 );

    bool sawGndVisibleObject = false;

    for( const nlohmann::json& object : routingPacket["visible_object_summaries"] )
    {
        if( object.contains( "details" ) && object["details"].contains( "net_name" )
            && object["details"]["net_name"].get<std::string>() == "GND" )
        {
            sawGndVisibleObject = true;
        }
    }

    BOOST_CHECK( sawGndVisibleObject );
    BOOST_REQUIRE( routingPacket.contains( "local_obstacle_facts" ) );

    std::set<std::string> routingLocalObstacleLabels;
    bool sawRoutingPadIdentity = false;

    for( const nlohmann::json& fact : routingPacket["local_obstacle_facts"] )
    {
        routingLocalObstacleLabels.insert( fact["label"].get<std::string>() );

        if( fact.value( "kind", "" ) == "pad_obstacle"
            && fact.value( "footprint_reference", "" ) == "U4"
            && fact.value( "footprint_value", "" ) == "SensorAFE"
            && fact.value( "pad_number", "" ) == "1" )
        {
            sawRoutingPadIdentity = true;
        }
    }

    BOOST_CHECK( routingLocalObstacleLabels.find( "track:180,210->300,210" )
                 != routingLocalObstacleLabels.end() );
    BOOST_CHECK( routingLocalObstacleLabels.find( "pad:U4.1" )
                 != routingLocalObstacleLabels.end() );
    BOOST_CHECK( sawRoutingPadIdentity );
    BOOST_CHECK( routingLocalObstacleLabels.find( "track:1000,1000->1200,1000" )
                 == routingLocalObstacleLabels.end() );
    BOOST_REQUIRE( routingPacket.contains( "local_obstacle_summary" ) );
    BOOST_CHECK_EQUAL(
            routingPacket["local_obstacle_summary"]["locality_source"].get<std::string>(),
            "cursor_region" );
    BOOST_CHECK_EQUAL(
            routingPacket["local_obstacle_summary"]["obstacle_count"].get<int>(),
            2 );
    BOOST_CHECK_EQUAL(
            routingPacket["local_obstacle_summary"]["nearest_obstacle_distance"]
                    .get<int>(),
            0 );
    BOOST_CHECK_EQUAL(
            routingPacket["local_obstacle_summary"]["kind_counts"]
                    ["routing_track_obstacle"].dump(),
            "1" );
    BOOST_CHECK_EQUAL(
            routingPacket["local_obstacle_summary"]["kind_counts"]
                    ["pad_obstacle"].dump(),
            "1" );

    auto* autofillProvider = new OBSERVATION_READING_WAIT_PROVIDER;
    AI_NEXT_ACTION_RUNTIME autofillRuntime{
            std::unique_ptr<AI_PROVIDER>( autofillProvider ) };

    BOOST_CHECK( !autofillRuntime.Update( makeAutofillTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( autofillProvider->m_Requests.size(), 2 );
    BOOST_CHECK( !autofillProvider->m_Requests.front().m_UserText.Contains(
            wxS( "\"packet_kind\":\"structured_surface\"" ) ) );
    BOOST_REQUIRE_EQUAL(
            autofillProvider->m_Requests.back().m_ToolResults.size(), 1 );

    nlohmann::json autofillResult = toolResultPayloadJson(
            autofillProvider->m_Requests.back().m_ToolResults.front() );
    const nlohmann::json& packet =
            autofillResult["observation"]["structured_facts"]
                          ["work_state_packet"];

    BOOST_CHECK_EQUAL( packet["packet_kind"].get<std::string>(),
                       "structured_surface" );
    BOOST_CHECK_EQUAL( packet["surface_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( packet["focused_control_id"].get<std::string>(),
                       "net_class" );

    BOOST_REQUIRE( packet.contains( "schema_version" ) );
    BOOST_REQUIRE( packet.contains( "target_scope" ) );
    BOOST_REQUIRE( packet.contains( "neighbor_values" ) );
    BOOST_REQUIRE( packet.contains( "value_provenance" ) );
    BOOST_REQUIRE( packet.contains( "validation_state" ) );
    BOOST_REQUIRE( packet.contains( "normalized_schema" ) );
    BOOST_REQUIRE( packet.contains( "field_origin_facts" ) );
    BOOST_REQUIRE( packet.contains( "surface_guard_facts" ) );
    BOOST_REQUIRE( packet.contains( "structured_surface_work_summary" ) );
    BOOST_REQUIRE( packet.contains( "interaction_semantics" ) );
    const nlohmann::json& surfaceInteraction =
            packet["interaction_semantics"];
    BOOST_CHECK_EQUAL( surfaceInteraction["mode"].get<std::string>(),
                       "focused_structured_surface" );
    BOOST_CHECK_EQUAL( surfaceInteraction["planning_target"].get<std::string>(),
                       "auto_fill_or_refill_visible_surface" );
    BOOST_CHECK_EQUAL( surfaceInteraction["preview_artifact"].get<std::string>(),
                       "structured_surface_patch_overlay" );
    BOOST_CHECK_EQUAL( surfaceInteraction["accept_unit"].get<std::string>(),
                       "guarded_surface_patch" );
    BOOST_CHECK( surfaceInteraction["model_decides_patch_scope"].get<bool>() );
    BOOST_CHECK( surfaceInteraction["guarded_accept_required"].get<bool>() );
    BOOST_CHECK( surfaceInteraction["surface_revision_required"].get<bool>() );
    BOOST_CHECK( surfaceInteraction["selection_fingerprint_required"].get<bool>() );
    BOOST_CHECK_EQUAL( packet["schema_version"].get<std::string>(),
                       "net-class-v1" );
    BOOST_CHECK_EQUAL( packet["target_scope"]["kind"].get<std::string>(),
                       "cell" );
    BOOST_CHECK_EQUAL( packet["target_scope"]["column"].get<std::string>(),
                       "class" );
    BOOST_CHECK_EQUAL( packet["neighbor_values"].at( 0 )["value"].get<std::string>(),
                       "Default" );
    BOOST_CHECK_EQUAL( packet["value_provenance"]["class"].get<std::string>(),
                       "project_default" );
    BOOST_CHECK_EQUAL( packet["validation_state"]["status"].get<std::string>(),
                       "needs_value" );
    BOOST_CHECK_EQUAL( packet["normalized_schema"]["surface_id"].get<std::string>(),
                       "properties" );
    BOOST_CHECK_EQUAL( packet["normalized_schema"]["schema_version"].get<std::string>(),
                       "net-class-v1" );
    BOOST_CHECK_EQUAL( packet["normalized_schema"]["row_count"].get<int>(), 4 );
    BOOST_REQUIRE_EQUAL( packet["normalized_schema"]["fields"].size(), 2 );
    BOOST_CHECK_EQUAL(
            packet["normalized_schema"]["fields"].at( 0 )["id"].get<std::string>(),
            "net" );
    BOOST_CHECK_EQUAL(
            packet["normalized_schema"]["fields"].at( 0 )["kind"].get<std::string>(),
            "column" );
    BOOST_CHECK_EQUAL(
            packet["normalized_schema"]["fields"].at( 1 )["id"].get<std::string>(),
            "class" );
    BOOST_REQUIRE_EQUAL( packet["field_origin_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            packet["field_origin_facts"].at( 0 )["field_id"].get<std::string>(),
            "class" );
    BOOST_CHECK_EQUAL(
            packet["field_origin_facts"].at( 0 )["origin"].get<std::string>(),
            "project_default" );
    BOOST_CHECK_EQUAL(
            packet["field_origin_facts"].at( 0 )["source"].get<std::string>(),
            "value_provenance" );
    const nlohmann::json& guardFacts = packet["surface_guard_facts"];
    BOOST_CHECK_EQUAL( guardFacts["surface_id"].get<std::string>(),
                       "properties" );
    BOOST_CHECK( guardFacts["has_complete_accept_guard"].get<bool>() );
    BOOST_CHECK_EQUAL(
            guardFacts["surface_revision"]["value"].get<int>(), 42 );
    BOOST_CHECK_EQUAL(
            guardFacts["surface_revision"]["source"].get<std::string>(),
            "panel_state.state.surface_revision" );
    BOOST_CHECK_EQUAL(
            guardFacts["surface_revision"]["expected_argument"].get<std::string>(),
            "expected_surface_revision" );
    BOOST_CHECK_EQUAL(
            guardFacts["schema_version"]["value"].get<std::string>(),
            "net-class-v1" );
    BOOST_CHECK_EQUAL(
            guardFacts["schema_version"]["source"].get<std::string>(),
            "panel_state.state.schema_version" );
    BOOST_CHECK_EQUAL(
            guardFacts["selection_fingerprint"]["value"].get<std::string>(),
            "cell:1:class" );
    BOOST_CHECK_EQUAL(
            guardFacts["selection_fingerprint"]["expected_argument"].get<std::string>(),
            "expected_selection_fingerprint" );
    BOOST_REQUIRE_EQUAL( guardFacts["overlap_set"]["value"].size(), 2 );
    BOOST_CHECK_EQUAL(
            guardFacts["overlap_set"]["expected_argument"].get<std::string>(),
            "expected_overlap_set" );
    const nlohmann::json& surfaceSummary =
            packet["structured_surface_work_summary"];
    BOOST_CHECK_EQUAL( surfaceSummary["source"].get<std::string>(),
                       "structured_surface_work_state" );
    BOOST_CHECK_EQUAL( surfaceSummary["surface_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( surfaceSummary["focused_surface_id"].get<std::string>(),
                       "properties" );
    BOOST_CHECK_EQUAL( surfaceSummary["focused_control_id"].get<std::string>(),
                       "net_class" );
    BOOST_CHECK_EQUAL( surfaceSummary["schema_version"].get<std::string>(),
                       "net-class-v1" );
    BOOST_CHECK( surfaceSummary["has_target_scope"].get<bool>() );
    BOOST_CHECK( surfaceSummary["has_complete_accept_guard"].get<bool>() );
    BOOST_CHECK_EQUAL( surfaceSummary["normalized_field_count"].get<int>(), 2 );
    BOOST_CHECK_EQUAL( surfaceSummary["field_origin_fact_count"].get<int>(), 1 );
    BOOST_CHECK( surfaceSummary["validation_state_present"].get<bool>() );
    BOOST_CHECK_EQUAL( surfaceSummary["validation_status"].get<std::string>(),
                       "needs_value" );
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionObservationIncludesViewportAndCursorRegionFingerprints )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"fingerprint_probe\"}" ) } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViewportBoundViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );
    BOOST_CHECK( runtime.Steps().back().m_ObservationPacketJson.Contains(
            wxS( "\"viewport_fingerprint\":\"fnv1a64:" ) ) );
    BOOST_CHECK( runtime.Steps().back().m_ObservationPacketJson.Contains(
            wxS( "\"cursor_region_fingerprint\":\"fnv1a64:" ) ) );
}


BOOST_AUTO_TEST_CASE( CursorMotionIsObservableButOnlySemanticChangesInvalidateTheLease )
{
    const auto trigger = makeViewportBoundViaTrigger();
    const auto initial = AiNextActionContextVersionFromSnapshot( trigger.m_ContextSnapshot, 42 );
    auto current = initial;
    current.m_CursorRegionFingerprint = wxS( "different_position" );
    BOOST_CHECK( current.AsJsonText() != initial.AsJsonText() );
    BOOST_CHECK( current.DependencyFingerprint() == initial.DependencyFingerprint() );
    current.m_ActivitySequence++;
    BOOST_CHECK( current.DependencyFingerprint() != initial.DependencyFingerprint() );
    current = initial;
    current.m_ContextVersion.m_SelectionRevision++;
    BOOST_CHECK( current.DependencyFingerprint() != initial.DependencyFingerprint() );
    current = initial;
    current.m_BoardBaseHash += wxS( "different_board" );
    BOOST_CHECK( current.DependencyFingerprint() != initial.DependencyFingerprint() );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesOnlyAfterDecisionAndReviewTurns )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 2 );
    BOOST_CHECK( provider->m_Requests.at( 0 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    for( const auto& request : provider->m_Requests )
    {
        const auto body = nlohmann::json::parse( AiTestOpenAiRequestBodyJson( request ).ToStdString() );
        BOOST_CHECK( body.at( "parallel_tool_calls" ).get<bool>() );
    }
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_Context.m_Tools.empty( ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( ".generate_" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "\"candidates\":" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 1 ).m_UserText.Contains( wxS( "\"callable_tool_names\"" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 1 ).m_UserText.Contains( wxS( "\"tool_catalog_policy\"" ) ) );
    BOOST_CHECK( AiTestOpenAiToolsJson( provider->m_Requests.at( 1 ).m_Context.m_Tools )
                         .Contains( wxS( "kisurf_run_script" ) ) );
    const wxString decisionText = AiTestCompiledCurrentUserText( provider->m_Requests.at( 0 ) );
    const wxString reviewText = AiTestCompiledCurrentUserText( provider->m_Requests.at( 1 ) );
    BOOST_CHECK( !decisionText.Contains( wxS( "Use current-board query tools" ) ) );
    BOOST_CHECK( !reviewText.Contains( wxS( "Use current-board query tools" ) ) );
    BOOST_CHECK( reviewText.Contains( wxS( "inspect the hidden attempt" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "atomic.run_operation" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains( wxS( "context_access" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains( wxS( "\"parameterized_observation\"" ) ) );
    BOOST_CHECK( AiTestOpenAiToolsJson( provider->m_Requests.at( 0 ).m_Context.m_Tools )
                         .Contains( wxS( "\"name\":\"observation_read\"" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "\"context_snapshot\"" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "\"visual\":{\"source\"" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "via:100,50" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains( wxS( "dependency_fingerprint" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains( wxS( "publication_policy" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 0 ).m_UserText.Contains(
            wxS( "\"name\":\"publish.preview\"" ) ) );
    BOOST_CHECK( !AiTestOpenAiToolsJson(provider->m_Requests.at( 0 ).m_Context.m_Tools )
                          .Contains( wxS( "publish.preview" ) ) );
    BOOST_CHECK( !AiTestOpenAiToolsJson( provider->m_Requests.at( 1 ).m_Context.m_Tools ).Contains(
            wxS( "publish.preview" ) ) );
    BOOST_CHECK( AiTestOpenAiToolsJson( provider->m_Requests.at( 1 ).m_Context.m_Tools ).Contains(
            wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK( !provider->m_Requests.at( 1 ).m_UserText.Contains(
            wxS( "validate.hidden_attempt" ) ) );
    const auto& reviewRequest = provider->m_Requests.at( 1 );
    BOOST_CHECK( reviewRequest.m_Context.m_SystemPrompt.Contains( wxS( "fresh render and validation" ) ) );
    const auto reviewBody = nlohmann::json::parse( reviewRequest.m_UserText.ToStdString() );
    BOOST_CHECK( !reviewBody.contains( "observation" ) && !reviewBody.contains( "publish_contract" ) );
    BOOST_CHECK( !reviewBody.at( "attempt" ).at( "render_outputs" ).empty() );
    BOOST_CHECK( !reviewBody.at( "attempt" ).at( "validation_facts" ).empty() );
    BOOST_CHECK( suggestion->m_Title.Contains( wxS( "next via" ) ) );
    BOOST_CHECK( !suggestion->m_PreviewOnly );
    BOOST_CHECK( !suggestion->m_EditObjects.empty() );
    BOOST_CHECK( runtime.CanAccept( suggestion->m_Id ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "attempt_id" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "preview_lease" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "preview_id" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "touched_object_set_fingerprint" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "fnv1a64:" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "tool_results" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "session_journal" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"preview_gate_result\"" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":true" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "pcb.create_via" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "placement.generate_via_pattern_candidates" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_NE( runtime.Attempts().front().m_HiddenSessionId, 0 );
    BOOST_CHECK_NE( runtime.Attempts().front().m_HiddenStepId, 0 );
    BOOST_CHECK_NE( runtime.Attempts().front().m_BaseCheckpointId, 0 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "pcb.create_via" ) ) );

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( suggestion->m_ArgumentsJson );

    BOOST_REQUIRE( operation.has_value() );
    BOOST_CHECK( operation->IsPlaceViaPreview() );
    BOOST_CHECK_EQUAL( operation->m_Position.x, 400 );
    BOOST_CHECK_EQUAL( operation->m_Position.y, 50 );
}


BOOST_AUTO_TEST_CASE( RuntimeWritesPromptTraceForDecisionAndReviewTurns )
{
    wxString path = uniqueNextActionPromptTracePath( wxS( "decision_review" ) );

    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    AI_PROMPT_TRACE_STORE traceStore( path );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetPromptTraceStore( &traceStore );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( entries.size(), 3 );
    BOOST_CHECK( entries.at( 0 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
    BOOST_CHECK( entries.at( 1 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
    BOOST_CHECK( entries.at( 2 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK_EQUAL( entries.at( 0 ).m_ProviderStatus,
                       wxString( wxS( "provider_response" ) ) );
    BOOST_CHECK( entries.at( 0 ).m_PromptTraceJson.Contains( wxS( "user.request" ) ) );
    BOOST_CHECK( entries.at( 1 ).m_PromptTraceJson.Contains( wxS( "user.request" ) ) );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeMarksNextActionProviderFailureAfterExecutedReviewTool )
{
    wxString path = uniqueNextActionPromptTracePath( wxS( "post_side_effect" ) );

    auto* provider = new REVIEW_TOOL_ERROR_AFTER_EXECUTED_NEXT_ACTION_PROVIDER();
    AI_PROMPT_TRACE_STORE traceStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetPromptTraceStore( &traceStore );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );

    wxString error;
    std::vector<AI_PROMPT_TRACE_ENTRY> entries = traceStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( entries.size(), 4 );
    BOOST_CHECK( entries.back().m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK_EQUAL( entries.back().m_ProviderStatus,
                       wxString( wxS( "provider_error" ) ) );
    BOOST_CHECK( entries.back().m_ProviderTraceJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );
    BOOST_CHECK( entries.back().m_ProviderTraceJson.Contains(
            wxS( "call_script_before_failure" ) ) );
    BOOST_CHECK( entries.back().m_ProviderTraceJson.Contains(
            wxS( "do_not_blindly_reexecute_tools" ) ) );

    nlohmann::json trace = nlohmann::json::parse(
            entries.back().m_ProviderTraceJson.ToStdString() );
    BOOST_REQUIRE( trace.contains( "runtime_guard" ) );
    const nlohmann::json& guard = trace["runtime_guard"];
    BOOST_REQUIRE( guard.contains( "recovery_basis" ) );
    const nlohmann::json& recovery = guard["recovery_basis"];
    BOOST_CHECK( recovery["requires_checkpoint_resume"].get<bool>() );
    BOOST_CHECK_EQUAL( recovery["executed_tool_result_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( recovery["board_state_version"]["document_revision"].get<int>(), 12 );
    BOOST_CHECK_EQUAL( recovery["board_state_version"]["view_revision"].get<int>(), 5 );
    BOOST_REQUIRE_EQUAL( recovery["tool_results"].size(), 1 );
    BOOST_CHECK_EQUAL( recovery["tool_results"].at( 0 )["tool_call_id"].get<std::string>(),
                       "call_script_before_failure" );
    BOOST_CHECK( recovery["tool_results"].at( 0 ).contains( "checkpoint_id" ) );
    BOOST_CHECK_GT( recovery["tool_results"].at( 0 )["journal_operation_count"].get<int>(),
                    0 );

    if( wxFileExists( path ) )
        wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesProviderRecoveryArtifactAfterExecutedReviewToolFailure )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "provider_recovery" ) );

    auto* provider = new REVIEW_TOOL_ERROR_AFTER_EXECUTED_NEXT_ACTION_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetArtifactStore( &artifactStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );

    wxString error;
    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "provider_recovery" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind,
                       wxString( wxS( "next_action" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains(
            wxS( "post_side_effect_ambiguity" ) ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "provider_recovery" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "recovery_basis" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "call_script_before_failure" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "checkpoint_id" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "session_journal" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeMaterializesLargeProviderToolResults )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "tool_result" ) );
    wxString tracePath = uniqueNextActionPromptTracePath( wxS( "tool_result" ) );

    auto* provider = new LARGE_UNKNOWN_TOOL_NEXT_ACTION_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( path );
    AI_PROMPT_TRACE_STORE traceStore( tracePath );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetArtifactStore( &artifactStore );
    runtime.SetPromptTraceStore( &traceStore );
    attachDefaultNextActionScriptWorker( runtime );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 2 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 1 ).m_ToolResults.size(), 1 );

    nlohmann::json fullResult = nlohmann::json::parse(
            provider->m_Requests.at( 1 ).m_ToolResults.front().m_ResultJson.ToStdString() );
    nlohmann::json resultPayload = toolResultPayloadJson(
            provider->m_Requests.at( 1 ).m_ToolResults.front() );
    BOOST_CHECK_EQUAL( fullResult["status"].get<std::string>(), "invalid" );
    BOOST_CHECK_EQUAL( fullResult["error_code"].get<std::string>(), "unknown_tool" );
    BOOST_CHECK_EQUAL( fullResult["blocking_state"].get<std::string>(), "unknown_tool" );
    BOOST_REQUIRE( fullResult["diagnostics"].is_array() );
    BOOST_CHECK_EQUAL( fullResult["diagnostics"].front()["code"].get<std::string>(),
                       "unknown_tool" );
    BOOST_REQUIRE( resultPayload["result_delivery"].is_object() );
    BOOST_CHECK( resultPayload["result_delivery"]["truncated"].get<bool>() );
    BOOST_CHECK( resultPayload["result_delivery"]["complete_result_available"]
                         .get<bool>() );
    BOOST_REQUIRE( resultPayload["preview"]["valid_tools"].is_array() );

    wxString error;
    std::vector<AI_ARTIFACT_RECORD> artifacts = artifactStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind, wxString( wxS( "tool_result" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind, wxString( wxS( "next_action" ) ) );
    BOOST_CHECK_EQUAL(
            resultPayload["result_delivery"]["artifact"]["uri"].get<std::string>(),
            artifacts.front().m_Uri.ToStdString() );

    std::vector<AI_PROMPT_TRACE_ENTRY> traces = traceStore.LoadAll( error );
    BOOST_REQUIRE( !traces.empty() );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "\"status\"" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "unknown_tool_" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( tracePath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeMaterializesLargeScriptToolResultsThroughSharedPath )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "script_output" ) );
    wxString tracePath = uniqueNextActionPromptTracePath( wxS( "script_output" ) );

    auto* provider = new LARGE_SCRIPT_TOOL_NEXT_ACTION_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( path );
    AI_PROMPT_TRACE_STORE traceStore( tracePath );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetArtifactStore( &artifactStore );
    runtime.SetPromptTraceStore( &traceStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.back().m_ToolResults.size(), 1 );

    nlohmann::json fullToolResult =
            toolResultEnvelopeJson( provider->m_Requests.back().m_ToolResults.front() );
    nlohmann::json scriptPayload =
            toolResultPayloadJson( provider->m_Requests.back().m_ToolResults.front() );
    BOOST_CHECK_EQUAL( fullToolResult["status"].get<std::string>(), "success" );
    BOOST_CHECK( scriptPayload["result_delivery"]["truncated"].get<bool>() );
    BOOST_CHECK_EQUAL( scriptPayload["preview"]["status"].get<std::string>(),
                       "script_executed" );

    wxString error;
    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "tool_result" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind, wxString( wxS( "tool_result" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind,
                       wxString( wxS( "next_action" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_Source,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains(
            wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK_EQUAL(
            scriptPayload["result_delivery"]["artifact"]["uri"].get<std::string>(),
            artifacts.front().m_Uri.ToStdString() );

    std::vector<AI_PROMPT_TRACE_ENTRY> traces = traceStore.LoadAll( error );
    BOOST_REQUIRE( !traces.empty() );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "script_executed" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "script_output_via_0" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( tracePath );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesAbandonedHiddenAttemptAuditArtifact )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "failed_attempt" ) );

    auto* provider = new APPLY_CANDIDATE_TOOL_NEXT_ACTION_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetArtifactStore( &artifactStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Steps().back().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );

    wxString error;
    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "failed_hidden_attempt" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId, wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId, wxString( wxS( "board-1" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind,
                       wxString( wxS( "next_action" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains( wxS( "abandoned" ) ) );
    BOOST_CHECK( artifacts.front().m_MetadataJson.Contains(
            wxS( "render_gate_failed" ) ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "failed_hidden_attempt" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "attempt_journal" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "review_decision" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "call_apply_candidate" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesOversizedVisualObservationBeforeNextActionDecision )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "visual" ) );

    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"visual_artifact_recorded\"}" ) } );
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetArtifactStore( &artifactStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );
    trigger.m_ContextSnapshot.m_Visual.m_Source = wxS( "pcbnew.canvas.annotated_roi" );
    trigger.m_ContextSnapshot.m_Visual.m_MimeType = wxS( "image/png" );
    trigger.m_ContextSnapshot.m_Visual.m_DataUri =
            wxS( "data:image/png;base64,abcdefghijklmnopqrstuvwxyz0123456789" );
    trigger.m_ContextSnapshot.m_Visual.m_FrameId = wxS( "frame-next-1" );
    trigger.m_ContextSnapshot.m_Visual.m_FrameKind = wxS( "annotated_roi" );
    trigger.m_ContextSnapshot.m_Visual.m_WidthPx = 640;
    trigger.m_ContextSnapshot.m_Visual.m_HeightPx = 480;
    trigger.m_ContextSnapshot.m_Visual.m_ByteSize = 4096;
    trigger.m_ContextSnapshot.m_Visual.m_SidecarJson =
            wxS( "{\"frame_id\":\"frame-next-1\","
                 "\"frame_kind\":\"annotated_roi\","
                 "\"attempt_id\":\"attempt-next\","
                 "\"preview_id\":\"preview-next\","
                 "\"anchors\":[{\"anchor_id\":\"route-A\"}]}" );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );

    wxString error;
    std::vector<AI_ARTIFACT_RECORD> artifacts = artifactStore.LoadAll( error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_Kind,
                       wxString( wxS( "visual_observation" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind,
                       wxString( wxS( "next_action" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_ProjectId,
                       wxString( wxS( "project-a" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_DocumentId,
                       wxString( wxS( "board-1" ) ) );
    BOOST_CHECK( provider->m_Requests.front().m_ContextSnapshot.m_Visual.m_SidecarJson
                         .Contains( artifacts.front().m_Uri ) );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains(
            wxS( "data:image/png;base64,abcdefghijklmnopqrstuvwxyz0123456789" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "frame-next-1" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "route-A" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeArchivesValidationToolResultAsValidationReportArtifact )
{
    wxString path = uniqueNextActionArtifactManifestPath( wxS( "validation_report" ) );

    auto* provider = new TOOL_CALLING_NEXT_ACTION_PROVIDER();
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    runtime.SetServices( &services.m_Validation, &services.m_Preview );
    runtime.SetArtifactStore( &artifactStore );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );

    wxString error;
    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "validation_report" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    BOOST_REQUIRE_EQUAL( artifacts.size(), 1 );
    BOOST_CHECK_EQUAL( artifacts.front().m_AgentKind,
                       wxString( wxS( "next_action" ) ) );
    BOOST_CHECK_EQUAL( artifacts.front().m_Source,
                       wxString( wxS( "validate_hidden_attempt" ) ) );

    bool sawValidationArtifactRef = false;

    for( const AI_PROVIDER_REQUEST& request : provider->m_Requests )
    {
        for( const AI_TOOL_CALL_RECORD& result : request.m_ToolResults )
        {
            if( result.m_ToolName != wxS( "validate_hidden_attempt" ) )
                continue;

            nlohmann::json parsed = toolResultPayloadJson( result );

            if( parsed.is_discarded() || !parsed.is_object()
                || !parsed.contains( "artifact_ref" ) )
            {
                continue;
            }

            sawValidationArtifactRef = true;
            BOOST_CHECK_EQUAL( parsed["artifact_ref"]["kind"].get<std::string>(),
                               "validation_report" );
            BOOST_CHECK_EQUAL( parsed["artifact_ref"]["uri"].get<std::string>(),
                               artifacts.front().m_Uri.ToStdString() );
        }
    }

    BOOST_CHECK( sawValidationArtifactRef );

    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( artifacts.front().m_Uri,
                                              archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "validation" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "issue_count" ) ) );

    wxRemoveFile( path );
    wxRemoveFile( artifacts.front().m_BlobPath );
}


BOOST_AUTO_TEST_CASE( RuntimeReplayTraceRecordsFullNextActionLoop )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    const nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    BOOST_REQUIRE( trace["schema"].is_object() );
    BOOST_CHECK_EQUAL( trace["schema"]["name"].get<std::string>(),
                       "kisurf.next_action.replay_trace" );
    BOOST_CHECK_EQUAL( trace["schema"]["version"].get<unsigned>(),
                       AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );
    BOOST_CHECK( AiValidateNextActionReplayTraceJson(
                         traces.front().m_ReplayJson )
                         .m_Valid );
    BOOST_CHECK_EQUAL( trace["runtime_step_id"].get<uint64_t>(), 1 );
    BOOST_CHECK_EQUAL( trace["terminal_state"].get<std::string>(), "published" );
    BOOST_REQUIRE( trace["semantic_event"].is_object() );
    BOOST_CHECK_EQUAL( trace["semantic_event"]["kind"].get<std::string>(), "layout" );
    BOOST_CHECK( trace["semantic_event"]["slot_id"].get<std::string>().find(
                         "layout" ) != std::string::npos );
    BOOST_REQUIRE( trace["observation_packet"].is_object() );
    BOOST_CHECK_EQUAL( trace["observation_packet"]["observation_packet_id"].get<uint64_t>(),
                       1 );
    BOOST_CHECK( !trace["observation_packet"]["structured_facts"].contains(
            "work_state_packet" ) );
    BOOST_CHECK_EQUAL(
            trace["observation_packet"]["structured_facts"]["context_access"]
                 ["workspace_observation_tool"].get<std::string>(),
            "observation_read" );
    BOOST_REQUIRE( trace["llm_decision"].is_object() );
    BOOST_CHECK_EQUAL( trace["llm_decision"]["decision_kind"].get<std::string>(),
                       "attempt" );
    BOOST_REQUIRE( trace["attempts"].is_array() );
    BOOST_REQUIRE_EQUAL( trace["attempts"].size(), 1 );
    BOOST_CHECK( trace["attempts"].at( 0 )["hidden_attempt_journal"]
                         ["operations"]
                                 .is_array() );
    BOOST_CHECK( trace["attempts"].at( 0 )["render_outputs"].is_object() );
    BOOST_CHECK( trace["attempts"].at( 0 )["validation_facts"].is_object() );
    BOOST_CHECK( trace["attempts"].at( 0 )["budget_counters"].is_object() );
    BOOST_REQUIRE( trace["llm_review_decision"].is_object() );
    BOOST_CHECK_EQUAL( trace["llm_review_decision"]["decision_kind"].get<std::string>(),
                       "publish" );
    BOOST_REQUIRE( trace["publish_decision"].is_object() );
    BOOST_CHECK( trace["publish_decision"]["preview_gate_result"]["allowed"].get<bool>() );
    BOOST_CHECK_EQUAL( trace["published_suggestion_id"].get<uint64_t>(),
                       suggestion->m_Id );
}


BOOST_AUTO_TEST_CASE( ReplayTraceValidationRejectsMissingSchema )
{
    AI_NEXT_ACTION_REPLAY_TRACE_VALIDATION_RESULT result =
            AiValidateNextActionReplayTraceJson(
                    wxS( "{\"runtime\":\"next_action\","
                         "\"runtime_step_id\":1,"
                         "\"terminal_state\":\"published\"}" ) );

    BOOST_CHECK( !result.m_Valid );
    BOOST_CHECK_EQUAL( result.m_ErrorCode, wxString( wxS( "missing_schema" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceEvaluationSummarizesPublishedAttempt )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson( traces.front().m_ReplayJson );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_SchemaVersion,
                       AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );
    BOOST_CHECK_EQUAL( evaluation.m_RuntimeStepId, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_TerminalState,
                       wxString( wxS( "published" ) ) );
    BOOST_CHECK( evaluation.m_Published );
    BOOST_CHECK( !evaluation.m_Accepted );
    BOOST_CHECK_EQUAL( evaluation.m_AttemptCount, 1 );
    BOOST_CHECK_GE( evaluation.m_HiddenOperationCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_RenderResultCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_ValidationResultCount, 1 );
    BOOST_CHECK_GE( evaluation.m_BudgetToolRoundCount, 1 );
    BOOST_CHECK_GE( evaluation.m_BudgetMutationCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_BudgetRenderCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_BudgetValidationCount, 1 );
    BOOST_CHECK_GE( evaluation.m_BudgetCreatedObjectCount, 1 );
    BOOST_CHECK_GE( evaluation.m_BudgetTouchedObjectCount, 1 );
    BOOST_CHECK( evaluation.m_PreviewGateAllowed );
    BOOST_CHECK( evaluation.m_WorkStateInteractionSemanticsPresent );
    BOOST_CHECK( !evaluation.m_HasBlockingValidationIssue );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"hidden_operation_count\"" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"budget_mutation_count\"" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"budget_render_count\":1" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"preview_gate_allowed\":true" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"work_state_interaction_semantics_present\":true" ) ) );

    wxArrayString batchInput;
    batchInput.Add( traces.front().m_ReplayJson );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_REQUIRE( batch.m_Valid );
    BOOST_CHECK_GE( batch.m_BudgetToolRoundCount, 1 );
    BOOST_CHECK_GE( batch.m_BudgetMutationCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_BudgetRenderCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_BudgetValidationCount, 1 );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"budget_render_count\":1" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceEvaluationCountsValidationIssues )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    trace["attempts"].at( 0 )["validation_facts"]["issues"] =
            nlohmann::json::array(
                    { { { "kind", "clearance" },
                        { "severity", "warning" },
                        { "blocking", true } },
                      { { "kind", "courtyard_overlap" },
                        { "severity", "error" },
                        { "blocking", false } } } );

    wxString traceJson = wxString::FromUTF8( trace.dump().c_str() );

    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson( traceJson );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_ValidationIssueCount, 2 );
    BOOST_CHECK( evaluation.m_ValidationIssueKindCountsJson.Contains(
            wxS( "\"clearance\":1" ) ) );
    BOOST_CHECK( evaluation.m_ValidationIssueKindCountsJson.Contains(
            wxS( "\"courtyard_overlap\":1" ) ) );
    BOOST_CHECK( evaluation.m_ValidationIssueSeverityCountsJson.Contains(
            wxS( "\"warning\":1" ) ) );
    BOOST_CHECK( evaluation.m_ValidationIssueSeverityCountsJson.Contains(
            wxS( "\"error\":1" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"validation_issue_count\":2" ) ) );

    wxArrayString batchInput;
    batchInput.Add( traceJson );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_REQUIRE( batch.m_Valid );
    BOOST_CHECK_EQUAL( batch.m_ValidationIssueCount, 2 );
    BOOST_CHECK( batch.m_ValidationIssueKindCountsJson.Contains(
            wxS( "\"clearance\":1" ) ) );
    BOOST_CHECK( batch.m_ValidationIssueSeverityCountsJson.Contains(
            wxS( "\"error\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"validation_issue_count\":2" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceEvaluationCountsPreviewGateFeedback )
{
    auto* provider =
            new SCRIPT_RENDER_PUBLISH_GATE_VALIDATE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson( traces.front().m_ReplayJson );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_DecisionToolResultCount, 0 );
    BOOST_CHECK_EQUAL( evaluation.m_ReviewToolResultCount, 3 );
    BOOST_CHECK_EQUAL( evaluation.m_PreviewGateFeedbackCount, 1 );
    BOOST_CHECK( evaluation.m_PreviewGateFeedbackReasonCountsJson.Contains(
            wxS( "\"validation_freshness_failed\":1" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"review_tool_result_count\":3" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"preview_gate_feedback_count\":1" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"validation_freshness_failed\":1" ) ) );

    wxArrayString batchInput;
    batchInput.Add( traces.front().m_ReplayJson );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_REQUIRE( batch.m_Valid );
    BOOST_CHECK_EQUAL( batch.m_DecisionToolResultCount, 0 );
    BOOST_CHECK_EQUAL( batch.m_ReviewToolResultCount, 3 );
    BOOST_CHECK_EQUAL( batch.m_PreviewGateFeedbackCount, 1 );
    BOOST_CHECK( batch.m_PreviewGateFeedbackReasonCountsJson.Contains(
            wxS( "\"validation_freshness_failed\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"review_tool_result_count\":3" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"preview_gate_feedback_count\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"validation_freshness_failed\":1" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceEvaluationCountsRollbackAttempts )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"revise_candidate\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson( traces.front().m_ReplayJson );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_AttemptCount, 2 );
    BOOST_CHECK_EQUAL( evaluation.m_RollbackAttemptCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_RolledBackAttemptCount, 1 );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"rollback_attempt_count\":1" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.Contains(
            wxS( "\"rolled_back_attempt_count\":1" ) ) );

    wxArrayString batchInput;
    batchInput.Add( traces.front().m_ReplayJson );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_REQUIRE( batch.m_Valid );
    BOOST_CHECK_EQUAL( batch.m_RollbackAttemptCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_RolledBackAttemptCount, 1 );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"rollback_attempt_count\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"rolled_back_attempt_count\":1" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceEvaluationRejectsInvalidTrace )
{
    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson(
                    wxS( "{\"runtime\":\"next_action\","
                         "\"runtime_step_id\":1,"
                         "\"terminal_state\":\"published\"}" ) );

    BOOST_CHECK( !evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_ErrorCode, wxString( wxS( "missing_schema" ) ) );
    BOOST_CHECK( evaluation.m_QualityMetricJson.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( ReplayTraceMigrationKeepsCurrentSchemaTraceUnchanged )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    AI_NEXT_ACTION_REPLAY_TRACE_MIGRATION_RESULT migration =
            AiMigrateNextActionReplayTraceJson(
                    traces.front().m_ReplayJson,
                    AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );

    BOOST_CHECK( migration.m_Valid );
    BOOST_CHECK( !migration.m_Migrated );
    BOOST_CHECK_EQUAL( migration.m_SourceSchemaVersion,
                       AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );
    BOOST_CHECK_EQUAL( migration.m_TargetSchemaVersion,
                       AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION );
    BOOST_CHECK_EQUAL( migration.m_ReplayJson, traces.front().m_ReplayJson );
    BOOST_CHECK( AiValidateNextActionReplayTraceJson(
                         migration.m_ReplayJson )
                         .m_Valid );
}


BOOST_AUTO_TEST_CASE( ReplayTraceMigrationRejectsUnsupportedTargetVersion )
{
    AI_NEXT_ACTION_REPLAY_TRACE_MIGRATION_RESULT migration =
            AiMigrateNextActionReplayTraceJson(
                    wxS( "{\"schema\":{\"name\":\"kisurf.next_action.replay_trace\","
                         "\"version\":1},"
                         "\"runtime\":\"next_action\","
                         "\"runtime_step_id\":1,"
                         "\"terminal_state\":\"published\","
                         "\"semantic_event\":{},"
                         "\"observation_packet\":{},"
                         "\"llm_decision\":{},"
                         "\"tool_results\":{},"
                         "\"attempts\":[],"
                         "\"llm_review_decision\":{}}" ),
                    AI_NEXT_ACTION_REPLAY_TRACE_SCHEMA_VERSION + 1 );

    BOOST_CHECK( !migration.m_Valid );
    BOOST_CHECK_EQUAL( migration.m_ErrorCode,
                       wxString( wxS( "unsupported_target_schema_version" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceBatchEvaluationAggregatesValidAndInvalidTraces )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    wxArrayString batchInput;
    batchInput.Add( traces.front().m_ReplayJson );
    batchInput.Add( wxS( "{\"runtime\":\"next_action\","
                         "\"runtime_step_id\":2,"
                         "\"terminal_state\":\"published\"}" ) );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_CHECK( !batch.m_Valid );
    BOOST_CHECK_EQUAL( batch.m_TotalTraceCount, 2 );
    BOOST_CHECK_EQUAL( batch.m_ValidTraceCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_InvalidTraceCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_FirstErrorCode,
                       wxString( wxS( "missing_schema" ) ) );
    BOOST_CHECK_EQUAL( batch.m_PublishedCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_AttemptCount, 1 );
    BOOST_CHECK_GE( batch.m_HiddenOperationCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_RenderResultCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_ValidationResultCount, 1 );
    BOOST_CHECK_EQUAL( batch.m_WorkStateInteractionSemanticsPresentCount, 1 );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"invalid_trace_count\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"published_count\":1" ) ) );
    BOOST_CHECK( batch.m_SummaryJson.Contains(
            wxS( "\"work_state_interaction_semantics_present_count\":1" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceBatchJsonEvaluationUsesVersionedBatchSchema )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json batch =
            { { "schema",
                { { "name", "kisurf.next_action.replay_batch" },
                  { "version", AI_NEXT_ACTION_REPLAY_BATCH_SCHEMA_VERSION } } },
              { "id", "placement-replay-batch" },
              { "traces", nlohmann::json::array( { trace } ) } };

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceBatchJson(
                    wxString::FromUTF8( batch.dump().c_str() ) );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_TotalTraceCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_ValidTraceCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_PublishedCount, 1 );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"batch_id\":\"placement-replay-batch\"" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayTraceBatchJsonEvaluationRejectsNonObjectTraces )
{
    nlohmann::json batch =
            { { "schema",
                { { "name", "kisurf.next_action.replay_batch" },
                  { "version", AI_NEXT_ACTION_REPLAY_BATCH_SCHEMA_VERSION } } },
              { "id", "bad-replay-batch" },
              { "traces", nlohmann::json::array( { 17 } ) } };

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceBatchJson(
                    wxString::FromUTF8( batch.dump().c_str() ) );

    BOOST_CHECK( !evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_FirstErrorCode == wxS( "invalid_trace_entry" ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"batch_id\":\"bad-replay-batch\"" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksExpectedTraceOutcome )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json golden =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-published" },
              { "description", "placement via next action publishes a preview" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_hidden_operation_count", 1 } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( golden.dump().c_str() ) );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_RecordId,
                       wxString( wxS( "placement-via-published" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"record_id\":\"placement-via-published\"" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains( wxS( "\"passed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksExpectedWorkState )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json golden =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-wrong-work-state" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "work_state", "routing" } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( golden.dump().c_str() ) );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( !evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_WorkState,
                       wxString( wxS( "layout" ) ) );
    BOOST_CHECK_EQUAL( evaluation.m_ErrorCode,
                       wxString( wxS( "work_state_mismatch" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"work_state\":\"layout\"" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksInnerLoopMetrics )
{
    auto* provider =
            new SCRIPT_RENDER_PUBLISH_GATE_VALIDATE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-gate-feedback-loop" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_review_tool_result_count", 3 },
                  { "min_preview_gate_feedback_count", 1 },
                  { "min_preview_gate_feedback_reason_counts",
                    { { "validation_freshness_failed", 1 } } } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT passEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( passing.dump().c_str() ) );

    BOOST_CHECK( passEvaluation.m_Valid );
    BOOST_CHECK( passEvaluation.m_Passed );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_review_tool_result_count\":3" ) ) );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_preview_gate_feedback_count\":1" ) ) );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_preview_gate_feedback_reason_counts\":{\"validation_freshness_failed\":1}" ) ) );

    nlohmann::json failing = passing;
    failing["id"] = "placement-gate-feedback-loop-too-high";
    failing["expected"]["min_preview_gate_feedback_count"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failEvaluation.m_Valid );
    BOOST_CHECK( !failEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failEvaluation.m_ErrorCode,
            wxString( wxS( "preview_gate_feedback_count_below_minimum" ) ) );

    failing = passing;
    failing["id"] = "placement-gate-feedback-loop-reason-too-high";
    failing["expected"]["min_preview_gate_feedback_reason_counts"]
           ["validation_freshness_failed"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failReasonEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failReasonEvaluation.m_Valid );
    BOOST_CHECK( !failReasonEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failReasonEvaluation.m_ErrorCode,
            wxString( wxS( "preview_gate_feedback_reason_count_below_minimum" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksAcceptGateMetrics )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( suggestion.has_value() );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );
    AI_CONTEXT_VERSION     drifted = suggestion->m_ContextVersion;
    drifted.m_DocumentRevision += 1;

    BOOST_REQUIRE( !runtime.Accept( suggestion->m_Id, edit, drifted ) );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-accept-context-drift" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "expired" },
                  { "published", true },
                  { "min_accept_gate_result_count", 1 },
                  { "min_accept_gate_reason_counts",
                    { { "context_drift", 1 } } } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT passEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( passing.dump().c_str() ) );

    BOOST_CHECK( passEvaluation.m_Valid );
    BOOST_CHECK( passEvaluation.m_Passed );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_accept_gate_result_count\":1" ) ) );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_accept_gate_reason_counts\":{\"context_drift\":1}" ) ) );

    nlohmann::json failing = passing;
    failing["id"] = "placement-via-accept-context-drift-too-high";
    failing["expected"]["min_accept_gate_result_count"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failEvaluation.m_Valid );
    BOOST_CHECK( !failEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failEvaluation.m_ErrorCode,
            wxString( wxS( "accept_gate_result_count_below_minimum" ) ) );

    failing = passing;
    failing["id"] = "placement-via-accept-context-drift-reason-too-high";
    failing["expected"]["min_accept_gate_reason_counts"]["context_drift"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failReasonEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failReasonEvaluation.m_Valid );
    BOOST_CHECK( !failReasonEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failReasonEvaluation.m_ErrorCode,
            wxString( wxS( "accept_gate_reason_count_below_minimum" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksBudgetMetrics )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-budget-metrics" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_budget_mutation_count", 1 },
                  { "min_budget_render_count", 1 },
                  { "min_budget_validation_count", 1 },
                  { "min_budget_created_object_count", 1 },
                  { "min_budget_touched_object_count", 1 } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT passEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( passing.dump().c_str() ) );

    BOOST_CHECK( passEvaluation.m_Valid );
    BOOST_CHECK( passEvaluation.m_Passed );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_budget_render_count\":1" ) ) );

    nlohmann::json failing = passing;
    failing["id"] = "placement-via-budget-render-too-high";
    failing["expected"]["min_budget_render_count"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failEvaluation.m_Valid );
    BOOST_CHECK( !failEvaluation.m_Passed );
    BOOST_CHECK_EQUAL( failEvaluation.m_ErrorCode,
                       wxString( wxS( "budget_render_count_below_minimum" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksRollbackMetrics )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"revise_candidate\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-rollback-retry" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_rollback_attempt_count", 1 },
                  { "min_rolled_back_attempt_count", 1 } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT passEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( passing.dump().c_str() ) );

    BOOST_CHECK( passEvaluation.m_Valid );
    BOOST_CHECK( passEvaluation.m_Passed );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_rollback_attempt_count\":1" ) ) );
    BOOST_CHECK( passEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_rolled_back_attempt_count\":1" ) ) );

    wxArrayString dataset;
    dataset.Add( wxString::FromUTF8( passing.dump().c_str() ) );

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT datasetEvaluation =
            AiEvaluateNextActionReplayGoldenDataset( dataset );

    BOOST_REQUIRE( datasetEvaluation.m_Valid );
    BOOST_REQUIRE( datasetEvaluation.m_Passed );
    BOOST_CHECK_EQUAL( datasetEvaluation.m_TraceRollbackAttemptCount, 1 );
    BOOST_CHECK_EQUAL( datasetEvaluation.m_TraceRolledBackAttemptCount, 1 );
    BOOST_CHECK( datasetEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_rollback_attempt_count\":1" ) ) );
    BOOST_CHECK( datasetEvaluation.m_SummaryJson.Contains(
            wxS( "\"trace_rolled_back_attempt_count\":1" ) ) );

    nlohmann::json failing = passing;
    failing["expected"]["min_rollback_attempt_count"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT rollbackFail =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( rollbackFail.m_Valid );
    BOOST_CHECK( !rollbackFail.m_Passed );
    BOOST_CHECK_EQUAL(
            rollbackFail.m_ErrorCode,
            wxString( wxS( "rollback_attempt_count_below_minimum" ) ) );

    failing = passing;
    failing["expected"]["min_rolled_back_attempt_count"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT rolledBackFail =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( rolledBackFail.m_Valid );
    BOOST_CHECK( !rolledBackFail.m_Passed );
    BOOST_CHECK_EQUAL(
            rolledBackFail.m_ErrorCode,
            wxString( wxS( "rolled_back_attempt_count_below_minimum" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationChecksValidationIssueMetrics )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    trace["attempts"].at( 0 )["validation_facts"]["issues"] =
            nlohmann::json::array(
                    { { { "kind", "clearance" },
                        { "severity", "warning" },
                        { "blocking", false } },
                      { { "kind", "courtyard_overlap" },
                        { "severity", "error" },
                        { "blocking", false } } } );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-validation-issues" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_validation_issue_count", 2 },
                  { "min_validation_issue_kind_counts",
                    { { "clearance", 1 }, { "courtyard_overlap", 1 } } },
                  { "min_validation_issue_severity_counts",
                    { { "warning", 1 }, { "error", 1 } } } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT passEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( passing.dump().c_str() ) );

    BOOST_CHECK( passEvaluation.m_Valid );
    BOOST_CHECK( passEvaluation.m_Passed );

    nlohmann::json failing = passing;
    failing["id"] = "placement-via-validation-issues-too-high";
    failing["expected"]["min_validation_issue_count"] = 3;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failEvaluation.m_Valid );
    BOOST_CHECK( !failEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failEvaluation.m_ErrorCode,
            wxString( wxS( "validation_issue_count_below_minimum" ) ) );

    failing = passing;
    failing["id"] = "placement-via-validation-issue-kind-too-high";
    failing["expected"]["min_validation_issue_kind_counts"]["clearance"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failKindEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failKindEvaluation.m_Valid );
    BOOST_CHECK( !failKindEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failKindEvaluation.m_ErrorCode,
            wxString( wxS( "validation_issue_kind_count_below_minimum" ) ) );

    failing = passing;
    failing["id"] = "placement-via-validation-issue-severity-too-high";
    failing["expected"]["min_validation_issue_severity_counts"]["error"] = 2;

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT failSeverityEvaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( failing.dump().c_str() ) );

    BOOST_CHECK( failSeverityEvaluation.m_Valid );
    BOOST_CHECK( !failSeverityEvaluation.m_Passed );
    BOOST_CHECK_EQUAL(
            failSeverityEvaluation.m_ErrorCode,
            wxString( wxS( "validation_issue_severity_count_below_minimum" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenRecordEvaluationReportsExpectationMismatch )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json golden =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-wrong-terminal" },
              { "replay_trace", trace },
              { "expected", { { "terminal_state", "accepted" } } } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenRecordJson(
                    wxString::FromUTF8( golden.dump().c_str() ) );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( !evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_ErrorCode,
                       wxString( wxS( "terminal_state_mismatch" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetEvaluationAggregatesTraceQualityMetrics )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    trace["attempts"].at( 0 )["validation_facts"]["issues"] =
            nlohmann::json::array(
                    { { { "kind", "clearance" },
                        { "severity", "warning" },
                        { "blocking", false } } } );
    trace["publish_decision"]["accept_gate_result"] =
            { { "allowed", false },
              { "reasons", nlohmann::json::array( { "context_drift" } ) } };

    nlohmann::json record =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-quality-metrics" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_budget_mutation_count", 1 },
                  { "min_budget_render_count", 1 },
                  { "min_budget_validation_count", 1 },
                  { "min_accept_gate_result_count", 1 },
                  { "min_accept_gate_reason_counts",
                    { { "context_drift", 1 } } } } } };

    wxArrayString dataset;
    dataset.Add( wxString::FromUTF8( record.dump().c_str() ) );

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDataset( dataset );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_REQUIRE( evaluation.m_Passed );

    nlohmann::json summary =
            nlohmann::json::parse( evaluation.m_SummaryJson.ToStdString() );

    BOOST_REQUIRE( summary.is_object() );
    BOOST_CHECK_EQUAL( summary["trace_budget_mutation_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_render_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_validation_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_accept_gate_result_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL(
            summary["trace_accept_gate_reason_counts"]["context_drift"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL( summary["trace_validation_issue_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_kind_counts"]["clearance"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_severity_counts"]["warning"].get<int>(),
            1 );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetEvaluationAggregatesRecordResults )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json passing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-passes" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_hidden_operation_count", 1 } } } };

    nlohmann::json failing =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-fails" },
              { "replay_trace", trace },
              { "expected", { { "terminal_state", "accepted" } } } };

    wxArrayString dataset;
    dataset.Add( wxString::FromUTF8( passing.dump().c_str() ) );
    dataset.Add( wxString::FromUTF8( failing.dump().c_str() ) );

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDataset( dataset );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( !evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_TotalRecordCount, 2 );
    BOOST_CHECK_EQUAL( evaluation.m_ValidRecordCount, 2 );
    BOOST_CHECK_EQUAL( evaluation.m_InvalidRecordCount, 0 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedRecordCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_FailedRecordCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_FirstFailedRecordId,
                       wxString( wxS( "placement-via-fails" ) ) );
    BOOST_CHECK_EQUAL( evaluation.m_FirstErrorCode,
                       wxString( wxS( "terminal_state_mismatch" ) ) );
    BOOST_CHECK( evaluation.m_ErrorCodeCountsJson.Contains(
            wxS( "\"terminal_state_mismatch\":1" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"failed_record_count\":1" ) ) );

    nlohmann::json summary =
            nlohmann::json::parse( evaluation.m_SummaryJson.ToStdString() );

    BOOST_CHECK_EQUAL(
            summary["error_code_counts"]["terminal_state_mismatch"].get<int>(), 1 );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetJsonEvaluationUsesVersionedDatasetSchema )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json record =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-dataset-json" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_hidden_operation_count", 1 } } } };

    nlohmann::json dataset =
            { { "schema",
                { { "name", "kisurf.next_action.golden_dataset" },
                  { "version",
                    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_SCHEMA_VERSION } } },
              { "id", "next-action-placement-smoke" },
              { "records", nlohmann::json::array( { record } ) } };

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDatasetJson(
                    wxString::FromUTF8( dataset.dump().c_str() ) );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_TotalRecordCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedRecordCount, 1 );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"dataset_id\":\"next-action-placement-smoke\"" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetFileEvaluationRunsVersionedDataset )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"likely_helpful\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    nlohmann::json record =
            { { "schema",
                { { "name", "kisurf.next_action.golden_trace" },
                  { "version", AI_NEXT_ACTION_REPLAY_GOLDEN_SCHEMA_VERSION } } },
              { "id", "placement-via-dataset-file" },
              { "replay_trace", trace },
              { "expected",
                { { "terminal_state", "published" },
                  { "published", true },
                  { "min_hidden_operation_count", 1 } } } };

    nlohmann::json dataset =
            { { "schema",
                { { "name", "kisurf.next_action.golden_dataset" },
                  { "version",
                    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_SCHEMA_VERSION } } },
              { "id", "next-action-placement-file-smoke" },
              { "records", nlohmann::json::array( { record } ) } };

    wxString datasetPath = wxFileName::CreateTempFileName(
            wxS( "kisurf_next_action_golden_dataset" ) );

    {
        wxFFile datasetFile( datasetPath, wxS( "wb" ) );
        BOOST_REQUIRE( datasetFile.IsOpened() );
        BOOST_REQUIRE( datasetFile.Write(
                wxString::FromUTF8( dataset.dump().c_str() ) ) );
    }

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDatasetFile( datasetPath );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_TotalRecordCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedRecordCount, 1 );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"dataset_id\":\"next-action-placement-file-smoke\"" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains( wxS( "\"dataset_path\":" ) ) );

    wxRemoveFile( datasetPath );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetFileEvaluationRunsRepositoryFixture )
{
    wxString datasetPath = repositoryGoldenDatasetPath(
            wxS( "placement_via_inner_loop_smoke.json" ) );

    BOOST_REQUIRE_MESSAGE( wxFileName::FileExists( datasetPath ),
                           "Missing repository golden dataset fixture: "
                                   << datasetPath );

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDatasetFile( datasetPath );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_TotalRecordCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedRecordCount, 1 );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"dataset_id\":\"next-action-placement-via-inner-loop-smoke\"" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains( wxS( "\"dataset_path\":" ) ) );
}


BOOST_AUTO_TEST_CASE( ReplayGoldenDatasetFilesEvaluationAggregatesRepositoryFixtures )
{
    wxArrayString datasetPaths;
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "placement_via_inner_loop_smoke.json" ) ) );
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "routing_segment_inner_loop_smoke.json" ) ) );
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "surface_fill_inner_loop_smoke.json" ) ) );
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "accept_context_drift_inner_loop_smoke.json" ) ) );
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "validation_issue_inner_loop_smoke.json" ) ) );
    datasetPaths.Add( repositoryGoldenDatasetPath(
            wxS( "placement_rollback_retry_inner_loop_smoke.json" ) ) );

    for( const wxString& datasetPath : datasetPaths )
    {
        BOOST_REQUIRE_MESSAGE( wxFileName::FileExists( datasetPath ),
                               "Missing repository golden dataset fixture: "
                                       << datasetPath );
    }

    AI_NEXT_ACTION_REPLAY_GOLDEN_DATASET_BATCH_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayGoldenDatasetFiles( datasetPaths );

    BOOST_CHECK( evaluation.m_Valid );
    BOOST_CHECK( evaluation.m_Passed );
    BOOST_CHECK_EQUAL( evaluation.m_TotalDatasetCount, 6 );
    BOOST_CHECK_EQUAL( evaluation.m_ValidDatasetCount, 6 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedDatasetCount, 6 );
    BOOST_CHECK_EQUAL( evaluation.m_TotalRecordCount, 6 );
    BOOST_CHECK_EQUAL( evaluation.m_PassedRecordCount, 6 );
    BOOST_CHECK_EQUAL( evaluation.m_DatasetPassRate, 1.0 );
    BOOST_CHECK_EQUAL( evaluation.m_RecordPassRate, 1.0 );
    BOOST_CHECK( evaluation.m_WorkStateCountsJson.Contains(
            wxS( "\"placement\":4" ) ) );
    BOOST_CHECK( evaluation.m_WorkStateCountsJson.Contains(
            wxS( "\"routing\":1" ) ) );
    BOOST_CHECK( evaluation.m_WorkStateCountsJson.Contains(
            wxS( "\"structured_surface\":1" ) ) );
    BOOST_CHECK_EQUAL( evaluation.m_ErrorCodeCountsJson, wxString( wxS( "{}" ) ) );

    nlohmann::json summary =
            nlohmann::json::parse( evaluation.m_SummaryJson.ToStdString() );

    BOOST_REQUIRE( summary.is_object() );
    BOOST_CHECK_EQUAL( summary["dataset_pass_rate"].get<double>(), 1.0 );
    BOOST_CHECK_EQUAL( summary["record_pass_rate"].get<double>(), 1.0 );
    BOOST_CHECK_EQUAL( summary["work_state_counts"]["placement"].get<int>(), 4 );
    BOOST_CHECK_EQUAL( summary["work_state_counts"]["routing"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["work_state_counts"]["structured_surface"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_preview_gate_feedback_count"].get<int>(), 6 );
    BOOST_CHECK_EQUAL(
            summary["trace_preview_gate_feedback_reason_counts"]
                   ["render_validation_fresh"]
                           .get<int>(),
            6 );
    BOOST_CHECK_EQUAL( summary["trace_rollback_attempt_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_rolled_back_attempt_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( evaluation.m_TraceRollbackAttemptCount, 1 );
    BOOST_CHECK_EQUAL( evaluation.m_TraceRolledBackAttemptCount, 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_tool_round_count"].get<int>(), 2 );
    BOOST_CHECK_EQUAL( summary["trace_budget_mutation_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_render_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_validation_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_created_object_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_budget_touched_object_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL( summary["trace_accept_gate_result_count"].get<int>(), 1 );
    BOOST_CHECK_EQUAL(
            summary["trace_accept_gate_reason_counts"]["context_drift"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL( summary["trace_validation_issue_count"].get<int>(), 2 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_kind_counts"]["clearance"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_kind_counts"]["courtyard_overlap"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_severity_counts"]["warning"].get<int>(),
            1 );
    BOOST_CHECK_EQUAL(
            summary["trace_validation_issue_severity_counts"]["error"].get<int>(),
            1 );
    BOOST_REQUIRE( summary["error_code_counts"].is_object() );
    BOOST_CHECK( summary["error_code_counts"].empty() );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"total_dataset_count\":6" ) ) );
    BOOST_CHECK( evaluation.m_SummaryJson.Contains(
            wxS( "\"total_record_count\":6" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeExecutesProviderToolCallsBeforeDecisionAndReview )
{
    auto* provider = new TOOL_CALLING_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 4 );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 4 );

    BOOST_CHECK( provider->m_Requests.at( 0 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 1 ).m_ToolResults.size(), 1 );
    BOOST_CHECK_EQUAL( provider->m_Requests.at( 1 ).m_ToolResults.front().m_ToolCallId,
                       wxString( wxS( "call_observation" ) ) );
    BOOST_CHECK_EQUAL( provider->m_Requests.at( 1 ).m_ToolResults.front().m_ToolName,
                       wxString( wxS( "observation_read" ) ) );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_ToolResults.front().m_Executed );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"observation\"" ) ) );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"context_access\"" ) ) );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"minimal_prompt_tools_on_demand\"" ) ) );

    nlohmann::json observationToolEnvelope = nlohmann::json::parse(
            provider->m_Requests.at( 1 ).m_ToolResults.front().m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( observationToolEnvelope["tool"].get<std::string>(),
                       "observation_read" );
    BOOST_CHECK( observationToolEnvelope.value( "ok", false ) );
    BOOST_CHECK( observationToolEnvelope.contains( "execution_id" ) );
    BOOST_CHECK( observationToolEnvelope.contains( "attempt_id" ) );
    BOOST_CHECK( observationToolEnvelope.contains( "blocking_state" ) );
    BOOST_REQUIRE( observationToolEnvelope.contains( "diagnostics" ) );
    BOOST_CHECK( observationToolEnvelope["diagnostics"].is_array() );
    BOOST_REQUIRE( observationToolEnvelope.contains( "payload" ) );
    BOOST_CHECK( observationToolEnvelope["payload"].contains( "observation" ) );

    BOOST_CHECK( provider->m_Requests.at( 2 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK( provider->m_Requests.at( 3 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 3 ).m_ToolResults.size(), 1 );
    BOOST_CHECK_EQUAL( provider->m_Requests.at( 3 ).m_ToolResults.front().m_ToolCallId,
                       wxString( wxS( "call_validate" ) ) );
    BOOST_CHECK_EQUAL( provider->m_Requests.at( 3 ).m_ToolResults.front().m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK( provider->m_Requests.at( 3 ).m_ToolResults.front().m_Executed );
    BOOST_CHECK( provider->m_Requests.at( 3 ).m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"validate.hidden_attempt\"" ) ) );
    BOOST_CHECK( provider->m_Requests.at( 3 ).m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"service_connected\":true" ) ) );

    nlohmann::json validationToolEnvelope = nlohmann::json::parse(
            provider->m_Requests.at( 3 ).m_ToolResults.front().m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( validationToolEnvelope["tool"].get<std::string>(),
                       "validate_hidden_attempt" );
    BOOST_CHECK( validationToolEnvelope.value( "ok", false ) );
    BOOST_REQUIRE( validationToolEnvelope["attempt_id"].is_number_unsigned() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( validationToolEnvelope["attempt_id"].get<uint64_t>(),
                       runtime.Attempts().front().m_Id );
    BOOST_REQUIRE( validationToolEnvelope.contains( "payload" ) );
    BOOST_CHECK( validationToolEnvelope["payload"].contains(
            "attempt_session_journal" ) );

    const nlohmann::json attemptProvenance = nlohmann::json::parse(
            runtime.Attempts().front().m_ProvenanceJson.ToStdString() );
    BOOST_REQUIRE( attemptProvenance.contains( "tool_results" ) );
    BOOST_REQUIRE( attemptProvenance["tool_results"].is_array() );
    BOOST_REQUIRE( !attemptProvenance["tool_results"].empty() );
    const uint64_t observationExecutionId =
            observationToolEnvelope["execution_id"].get<uint64_t>();
    const uint64_t mutationExecutionId =
            attemptProvenance["tool_results"].at( 0 )["execution_id"]
                    .get<uint64_t>();
    const uint64_t validationExecutionId =
            validationToolEnvelope["execution_id"].get<uint64_t>();
    BOOST_CHECK_LT( observationExecutionId, mutationExecutionId );
    BOOST_CHECK_LT( mutationExecutionId, validationExecutionId );

    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"provider_tool_results\"" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"call_validate\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsMalformedBoardViewArgumentsBeforeService )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER( wxS( "kisurf_get_board_view" ),
                                                                            wxS( "{\"unexpected\":true}" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"invalid\"" ) ) );
    BOOST_CHECK_EQUAL( services.m_Preview.m_RenderCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_RenderCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInvalidJsonBoardViewArgumentsBeforeService )
{
    auto* provider =
            new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER( wxS( "kisurf_get_board_view" ), wxS( "{" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "JSON object" ) ) );
    BOOST_CHECK_EQUAL( services.m_Preview.m_RenderCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_RenderCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsMalformedValidationToolArgumentsBeforeService )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "validate_hidden_attempt" ), wxS( "{\"gate\":\"publish\"}" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"invalid\"" ) ) );
    BOOST_CHECK_EQUAL( services.m_Validation.m_RunCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_ValidationCount,
                       1 );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInvalidJsonValidationToolArgumentsBeforeService )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "validate_hidden_attempt" ), wxS( "{" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "JSON object" ) ) );
    BOOST_CHECK_EQUAL( services.m_Validation.m_RunCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_ValidationCount,
                       1 );
}


BOOST_AUTO_TEST_CASE( DecisionCandidateReceiptsComeOnlyFromTheExecutor )
{
    class RECEIPT_PROVIDER : public AI_PROVIDER
    {
    public:
        explicit RECEIPT_PROVIDER( bool aRead ) : m_Read( aRead ) {}
        bool m_Read;

        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = aRequest.m_RequestId;
            BOOST_REQUIRE( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
            if( m_Read && aRequest.m_ToolResults.empty() )
            {
                AI_TOOL_CALL_RECORD read;
                read.m_RequestId = aRequest.m_RequestId;
                read.m_ToolCallId = wxS( "actual_read" );
                read.m_ToolName = wxS( "observation_read" );
                read.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( read );
            }
            else
            {
                response.m_Body = wxS( R"({"decision_kind":"attempt","selected_candidate_index":0})" );
                // Deliberately write a plausible receipt into assistant text without making a call.
                nlohmann::json candidate = { { "arguments", { { "operation", "place_via_preview" },
                        { "net", "GND" }, { "diameter", 600000 }, { "drill", 300000 },
                        { "position", { { "x", 1600 }, { "y", 820 } } } } } };
                nlohmann::json body = nlohmann::json::parse( response.m_Body.ToStdString() );
                body["provider_tool_results"] = { { { "tool_call_id", "fabricated" },
                        { "allowed", true }, { "executed", true },
                        { "result", { { "status", "candidates_generated" },
                                      { "candidates", nlohmann::json::array( { candidate } ) } } } } };
                response.m_Body = wxString::FromUTF8( body.dump() );
            }
            return response;
        }
    };

    for( bool read : { false, true } )
    {
        AI_NEXT_ACTION_RUNTIME runtime( std::make_unique<RECEIPT_PROVIDER>( read ) );
        BOOST_CHECK( !runtime.Update( makeViaTrigger() ) );
        BOOST_CHECK( runtime.Attempts().empty() );
        BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
        const auto& step = runtime.Steps().front();
        const auto body = nlohmann::json::parse( step.m_LlmDecisionJson.ToStdString() );
        const auto receipts = nlohmann::json::parse( step.m_LlmDecisionToolResultsJson.ToStdString() );
        BOOST_REQUIRE( body.at( "provider_tool_results" ) == receipts );
        BOOST_REQUIRE_EQUAL( receipts.size(), read ? 1 : 0 );
        if( read )
            BOOST_CHECK_EQUAL( receipts.at( 0 ).at( "tool_call_id" ).get<std::string>(), "actual_read" );
    }
}


BOOST_AUTO_TEST_CASE( RuntimeSelectsRoutingCandidateReturnedByRegisteredQuery )
{
    auto provider = std::make_unique<SCRIPTED_NEXT_ACTION_PROVIDER>( std::deque<wxString>{
            wxS( R"({"decision_kind":"attempt","selected_candidate_index":0})" ), publishReview() } );
    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime( std::move( provider ), &services.m_Validation, &services.m_Preview );
    auto suggestion = runtime.Update( makeRoutingTrigger() );
    BOOST_REQUIRE( suggestion );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains( wxS( "pcb.create_track_segment" ) ) );
    const auto receipts = nlohmann::json::parse( runtime.Steps().front().m_LlmDecisionToolResultsJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( receipts.size(), 1 );
    BOOST_CHECK_EQUAL( receipts.front().at( "tool_name" ).get<std::string>(), "kisurf_query_candidates" );
    BOOST_CHECK( runtime.CanPreview( suggestion->m_Id ) );
}


BOOST_AUTO_TEST_CASE( ReviewCanSelectAQueriedRouteAfterAnInvalidIndex )
{
    class PROVIDER : public AI_PROVIDER
    {
    public:
        bool m_FailSecondQuery = false;
        bool m_PrependBatch = false;

        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& req ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = req.m_RequestId;
            if( req.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
            {
                response.m_Body = wxS( R"({"decision_kind":"attempt","opportunity_type":"routing"})" );
                return response;
            }

            static const std::pair<wxString, wxString> calls[] = {
                { wxS( "kisurf_query_candidates" ), wxS( "{}" ) },
                { wxS( "shadow_apply_candidate" ), wxS( R"({"candidate_index":7})" ) },
                { wxS( "shadow_apply_candidate" ), wxS( R"({"candidate_index":0})" ) },
                { wxS( "kisurf_get_board_view" ), wxS( "{}" ) },
                { wxS( "validate_hidden_attempt" ), wxS( R"({"level":"drc_lite"})" ) }
            };
            size_t n = req.m_ToolResults.size();
            if( m_PrependBatch )
            {
                if( n == 0 )
                {
                    AI_TOOL_CALL_RECORD call;
                    call.m_RequestId = req.m_RequestId;
                    call.m_ToolCallId = wxS( "earlier_batch" );
                    call.m_ToolName = wxS( "routing_create_bus_segments" );
                    call.m_ArgumentsJson = wxS( R"({"segments":[{"start":{"x":10,"y":20},"end":{"x":50,"y":20},"net":"GND"}],"layer":"F.Cu","width":150000})" );
                    response.m_ToolCalls.push_back( std::move( call ) );
                    return response;
                }
                --n;
            }
            if( n == 2 )
            {
                const auto& rejected = req.m_ToolResults.back();
                BOOST_CHECK( !rejected.m_ErrorCode.empty() );
                if( !m_FailSecondQuery )
                    BOOST_CHECK_EQUAL( rejected.m_ErrorCode, wxString( wxS( "candidate_not_found" ) ) );
                BOOST_CHECK( !rejected.m_Executed );
            }
            if( n == 3 && m_FailSecondQuery )
            {
                BOOST_CHECK_EQUAL( req.m_ToolResults.back().m_ErrorCode,
                                   wxString( wxS( "candidate_not_found" ) ) );
                response.m_Body = wxS( R"({"decision_kind":"abandon"})" );
                return response;
            }
            if( n < std::size( calls ) )
            {
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = req.m_RequestId;
                call.m_ToolCallId = wxString::Format( wxS( "review_%zu" ), n );
                call.m_ToolName = calls[n].first;
                call.m_ArgumentsJson = calls[n].second;
                if( n == 1 && m_FailSecondQuery )
                {
                    call.m_ToolName = wxS( "kisurf_query_candidates" );
                    call.m_ArgumentsJson = wxS( R"({"unsupported":true})" );
                }
                response.m_ToolCalls.push_back( call );
            }
            else
                response.m_Body = publishReview();

            return response;
        }
    };

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime( std::make_unique<PROVIDER>(), &services.m_Validation, &services.m_Preview );
    auto suggestion = runtime.Update( makeRoutingTrigger() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_REQUIRE_MESSAGE( suggestion, runtime.Steps().front().m_ReviewDecisionJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const auto& attempt = runtime.Attempts().front();
    BOOST_CHECK_EQUAL( attempt.m_CandidateSuccessfulMutationCount, 1 );
    BOOST_REQUIRE_EQUAL( suggestion->m_EditObjects.size(), 1 );
    BOOST_CHECK( attempt.m_JournalJson.Contains( wxS( "pcb.create_track_segment" ) ) );
    BOOST_CHECK( runtime.CanPreview( suggestion->m_Id ) );

    auto batch = std::make_unique<PROVIDER>();
    batch->m_PrependBatch = true;
    AI_NEXT_ACTION_RUNTIME mixed( std::move( batch ), &services.m_Validation, &services.m_Preview );
    auto twoEdits = mixed.Update( makeRoutingTrigger() );
    BOOST_REQUIRE( twoEdits );
    BOOST_REQUIRE_EQUAL( twoEdits->m_EditObjects.size(), 2 );
    const auto journal = nlohmann::json::parse( mixed.Attempts().front().m_JournalJson.ToStdString() );
    BOOST_CHECK_EQUAL( journal.at( "merged_tool_batches" ).at( 0 ).at( "tool_call_id" ).get<std::string>(),
                       "earlier_batch" );

    auto stale = std::make_unique<PROVIDER>();
    stale->m_FailSecondQuery = true;
    AI_NEXT_ACTION_RUNTIME invalidated( std::move( stale ), &services.m_Validation, &services.m_Preview );
    BOOST_CHECK( !invalidated.Update( makeRoutingTrigger() ) );
    BOOST_REQUIRE_EQUAL( invalidated.Attempts().size(), 1 );
    BOOST_CHECK( !invalidated.Attempts().front().m_CandidateMutationAttempted );
}


BOOST_AUTO_TEST_CASE( QueryingCandidatesDoesNotSelectOrApplyOne )
{
    class QUERY_ONLY_PROVIDER : public AI_PROVIDER
    {
    public:
        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& req ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = req.m_RequestId;
            if( req.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview )
                response.m_Body = wxS( R"({"decision_kind":"abandon"})" );
            else if( req.m_ToolResults.empty() )
            {
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = req.m_RequestId;
                call.m_ToolCallId = wxS( "read_without_selecting" );
                call.m_ToolName = wxS( "kisurf_query_candidates" );
                call.m_ArgumentsJson = wxS( "{}" );
                response.m_ToolCalls.push_back( call );
            }
            else
            {
                const auto payload = toolResultPayloadJson( req.m_ToolResults.back() );
                BOOST_REQUIRE_GT( payload.at( "candidate_count" ).get<size_t>(), 0 );
                response.m_Body = wxS( R"({"decision_kind":"attempt"})" );
            }
            return response;
        }
    };

    AI_NEXT_ACTION_RUNTIME runtime( std::make_unique<QUERY_ONLY_PROVIDER>() );
    BOOST_CHECK( !runtime.Update( makeRoutingTrigger() ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const auto& attempt = runtime.Attempts().front();
    BOOST_CHECK( attempt.m_Candidate.m_ArgumentsJson.empty() );
    BOOST_CHECK_EQUAL( attempt.m_CandidateSuccessfulMutationCount, 0 );
    BOOST_CHECK( !attempt.m_JournalJson.Contains( wxS( "pcb.create_track_segment" ) ) );
}


BOOST_AUTO_TEST_CASE( CandidateIndicesNeverFallBackToAnOlderQuery )
{
    class TWO_QUERY_PROVIDER : public AI_PROVIDER
    {
    public:
        explicit TWO_QUERY_PROVIDER( bool aBadQuery ) : m_BadQuery( aBadQuery ) {}
        bool m_BadQuery;

        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& req ) override
        {
            BOOST_REQUIRE( req.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision );
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = req.m_RequestId;
            const size_t count = req.m_ToolResults.size();
            if( count < 2 )
            {
                if( count )
                    BOOST_REQUIRE_EQUAL( toolResultPayloadJson( req.m_ToolResults.front() )
                                                 .at( "candidate_count" ).get<size_t>(), 1 );
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = req.m_RequestId;
                call.m_ToolCallId = count ? wxS( "second_query" ) : wxS( "first_query" );
                call.m_ToolName = wxS( "kisurf_query_candidates" );
                call.m_ArgumentsJson = count && m_BadQuery ? wxS( R"({"unsupported":true})" ) : wxS( "{}" );
                response.m_ToolCalls.push_back( std::move( call ) );
            }
            else
            {
                BOOST_CHECK_EQUAL( req.m_ToolResults.back().m_ErrorCode.empty(), !m_BadQuery );
                // One candidate in each list does not make a two-candidate list;
                // a failed second read cannot select index zero from the first.
                response.m_Body = m_BadQuery ? wxS( R"({"decision_kind":"attempt","selected_candidate_index":0})" )
                                             : wxS( R"({"decision_kind":"attempt","selected_candidate_index":1})" );
            }
            return response;
        }
    };
    for( bool bad : { false, true } )
    {
        AI_NEXT_ACTION_RUNTIME runtime( std::make_unique<TWO_QUERY_PROVIDER>( bad ) );
        BOOST_CHECK( !runtime.Update( makeRoutingTrigger() ) );
        BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
        const auto records = nlohmann::json::parse( runtime.Steps().front().m_LlmDecisionToolResultsJson.ToStdString() );
        BOOST_CHECK_EQUAL( records.size(), 2 );
        BOOST_CHECK( runtime.Attempts().empty() );
    }
}


BOOST_AUTO_TEST_CASE( TrustedPolylinePlanLowersOnlyValidGeometryIntoHiddenSegments )
{
    for( bool valid : { false, true } )
    {
        AI_EXECUTION_SESSION::OPEN_OPTIONS options;
        options.m_EditorKind = AI_EDITOR_KIND::Pcb;
        options.m_SessionId = 1;
        options.m_BoardId = wxS( "plan" );
        options.m_BaseHash = wxS( "test" );
        AI_EXECUTION_SESSION session( options );
        AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
        attempt.m_HiddenSessionId = attempt.m_Id = 1;
        attempt.m_HiddenStepId = session.BeginStep( wxS( "lower plan" ) );
        nlohmann::json args = { { "layer", "F.Cu" }, { "net", "GND" }, { "width", 150000 },
                                { "alias", "plan_polyline" } };
        if( valid )
            args["points"] = { { { "x", 10 }, { "y", 10 } }, { { "x", 60 }, { "y", 40 } },
                               { { "x", 110 }, { "y", 40 } } };
        nlohmann::json plan;
        plan["plan"]["operations"] = { { { "kind", "pcb.create_track_polyline" }, { "arguments", args } } };
        attempt.m_Candidate.m_ArgumentsJson = wxString::FromUTF8( plan.dump() );
        AI_NEXT_ACTION_TOOL_REGISTRY tools;
        AI_TOOL_CALL_RECORD call;
        call.m_ToolName = wxS( "shadow_apply_candidate" );
        call.m_ArgumentsJson = wxS( R"({"candidate_index":0})" );
        tools.HandleToolCall( AI_PROVIDER_REQUEST{}, call, AI_OBSERVATION_PACKET{}, &attempt, &session );
        BOOST_CHECK_EQUAL( attempt.m_CandidateFailedOperationCount, valid ? 0 : 1 );
        BOOST_CHECK_EQUAL( attempt.m_CandidateSuccessfulMutationCount, valid ? 1 : 0 );
        if( valid )
        {
            BOOST_CHECK( attempt.m_JournalJson.Contains( wxS( "plan_polyline:segment:0" ) ) );
            BOOST_CHECK( attempt.m_JournalJson.Contains( wxS( "plan_polyline:segment:1" ) ) );
        }
        else
        {
            BOOST_CHECK( attempt.m_JournalJson.Contains( wxS( "invalid_arguments" ) ) );
            BOOST_CHECK( !attempt.m_JournalJson.Contains( wxS( "plan_polyline:segment:" ) ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( RuntimeDecisionToolLoopHasNoSeparateRoundBudget )
{
    auto* provider = new LONG_DECISION_TOOL_LOOP_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );

    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 14 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.back().m_ToolResults.size(), 13 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );

    const wxString& toolResults =
            runtime.Steps().front().m_LlmDecisionToolResultsJson;

    BOOST_CHECK( toolResults.Contains( wxS( "call_observation_13" ) ) );
    BOOST_CHECK( !toolResults.Contains( wxS( "tool_round_budget_exceeded" ) ) );
    BOOST_CHECK( toolResults.Contains( wxS( "\"allowed\":true" ) ) );
    BOOST_CHECK( toolResults.Contains( wxS( "\"executed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeReviewToolLoopHasNoSeparateRoundBudget )
{
    auto* provider = new LONG_REVIEW_TOOL_LOOP_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 12 );

    const wxString& review = runtime.Steps().front().m_ReviewDecisionJson;

    BOOST_CHECK( review.Contains( wxS( "call_review_observation_10" ) ) );
    BOOST_CHECK( !review.Contains( wxS( "tool_round_budget_exceeded" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsMutationToolBeforeExceedingPolicy )
{
    auto* provider = new MUTATION_BUDGET_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 8 );

    BOOST_CHECK_EQUAL( toolResults.at( 0 ).m_ToolCallId,
                       wxString( wxS( "call_script_plan_1" ) ) );
    BOOST_CHECK( toolResults.at( 0 ).m_Executed );
    BOOST_CHECK_EQUAL( toolResults.at( 1 ).m_ToolCallId,
                       wxString( wxS( "call_script_plan_2" ) ) );
    BOOST_CHECK( toolResults.at( 1 ).m_Executed );

    BOOST_CHECK( toolResults.at( 6 ).m_Executed );

    const AI_TOOL_CALL_RECORD& rejected = toolResults.at( 7 );
    BOOST_CHECK_EQUAL( rejected.m_ToolCallId,
                       wxString( wxS( "call_script_plan_8" ) ) );
    BOOST_CHECK( !rejected.m_Allowed );
    BOOST_CHECK( !rejected.m_Executed );
    BOOST_CHECK_EQUAL( rejected.m_ErrorCode,
                       wxString( wxS( "mutation_budget_exceeded" ) ) );
    BOOST_CHECK( rejected.m_ResultJson.Contains(
            wxS( "\"status\":\"mutation_budget_exceeded\"" ) ) );
    BOOST_CHECK( rejected.m_ResultJson.Contains(
            wxS( "\"attempt_mutation_count\":8" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL(
            runtime.Attempts().front().m_BudgetCounters.m_MutationCount, 8 );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "budget_via_8" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "provider_tool_result_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsValidationToolBeforeExceedingPolicy )
{
    auto* provider = new FACT_TOOL_BUDGET_NEXT_ACTION_PROVIDER(
            wxS( "validate_hidden_attempt" ), wxS( "call_validate_budget" ),
            wxS( "{\"level\":\"drc_lite\"}" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );

    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 4 );
    BOOST_CHECK( toolResults.at( 2 ).m_Executed );

    const AI_TOOL_CALL_RECORD& rejected = toolResults.at( 3 );
    BOOST_CHECK_EQUAL( rejected.m_ToolCallId,
                       wxString( wxS( "call_validate_budget_4" ) ) );
    BOOST_CHECK( !rejected.m_Allowed );
    BOOST_CHECK( !rejected.m_Executed );
    BOOST_CHECK_EQUAL( rejected.m_ErrorCode,
                       wxString( wxS( "validation_budget_exceeded" ) ) );
    BOOST_CHECK( rejected.m_ResultJson.Contains(
            wxS( "\"status\":\"validation_budget_exceeded\"" ) ) );
    BOOST_CHECK( rejected.m_ResultJson.Contains(
            wxS( "\"attempt_validation_count\":4" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL(
            runtime.Attempts().front().m_BudgetCounters.m_ValidationCount, 4 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "provider_tool_result_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeExecutesShadowApplyCandidateToolAgainstHiddenAttempt )
{
    auto* provider = new APPLY_CANDIDATE_TOOL_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            toolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolCallId,
                       wxString( wxS( "call_apply_candidate" ) ) );
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "shadow_apply_candidate" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"shadow.apply_candidate\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"candidate_already_applied\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"candidate_index\":0" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"checkpoint_id\":" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"session_journal\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"mutation_applied\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"publish_allowed\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"pcb.create_via\"" ) ) );

    const nlohmann::json repeatedEnvelope = toolResultEnvelopeJson( result );
    BOOST_REQUIRE( repeatedEnvelope.is_object() );
    BOOST_CHECK( repeatedEnvelope.value( "ok", false ) );
    BOOST_CHECK_EQUAL( repeatedEnvelope.value( "status", std::string() ),
                       "no_change" );
    BOOST_CHECK_EQUAL( repeatedEnvelope.value( "effect", std::string() ),
                       "no_state_change" );
    BOOST_CHECK( !repeatedEnvelope.value( "state_changed", true ) );
    BOOST_CHECK( !repeatedEnvelope.value( "board_changed", true ) );
    const nlohmann::json repeatedPayload = toolResultPayloadJson( result );
    BOOST_CHECK_EQUAL( repeatedPayload.value( "status", std::string() ),
                       "candidate_already_applied" );
    BOOST_CHECK( !repeatedPayload.value( "mutation_applied", true ) );
    BOOST_CHECK( repeatedPayload.value( "prior_mutation_applied", false ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_REQUIRE_EQUAL( runtime.Suggestions().size(), 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeExecutesBoundedScriptPlanToolAgainstHiddenAttempt )
{
    auto* provider = new BOUNDED_SCRIPT_TOOL_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_CHECK( provider->m_Requests.at( 1 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK( provider->m_Requests.at( 2 ).m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            toolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolCallId,
                       wxString( wxS( "call_script_plan" ) ) );
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"script_executed\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"checkpoint_id\":" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"session_journal\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"lowered_operations\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"script_step_count\":1" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"raw_board_access\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"direct_publish\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"publish_allowed\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"pcb.create_via\"" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"provider_tool_results\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"call_script_plan\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"lowered_operations\"" ) ) );

    const wxString& mergedJournal = runtime.Attempts().front().m_JournalJson;
    BOOST_CHECK( mergedJournal.Contains( wxS( "\"script_via_1\"" ) ) );
    BOOST_CHECK( mergedJournal.Contains(
            wxS( "\"merged_from_tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( mergedJournal.Contains(
            wxS( "\"merged_from_tool_call_id\":\"call_script_plan\"" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "render_freshness_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRollsBackFailedBoundedScriptPlanBeforeReviewContinues )
{
    auto* provider = new FAILING_BOUNDED_SCRIPT_TOOL_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result = toolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolCallId,
                       wxString( wxS( "call_failing_script_plan" ) ) );
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"script_failed\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"error_code\":\"unsupported_script_operation\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"rolled_back\":true" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"rollback_checkpoint_id\":" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"partial_mutation_discarded\":true" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const wxString& journal = runtime.Attempts().front().m_JournalJson;
    BOOST_CHECK( !journal.Contains( wxS( "rollback_probe_via" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "\"rolled_back_tool_call_ids\"" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "call_failing_script_plan" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"partial_mutation_discarded\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksScriptMutationPublishWithoutFreshRender )
{
    auto* provider = new BOUNDED_SCRIPT_TOOL_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 1 );
    BOOST_CHECK_EQUAL( toolResults.front().m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "render_freshness_failed" ) ) );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeLowersSurfacePatchPlanIntoHiddenAttemptJournal )
{
    auto* provider = new SURFACE_PATCH_SCRIPT_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makePanelFillTriggerWithTargetScope() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolCallId,
                       wxString( wxS( "call_surface_patch" ) ) );
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"script_executed\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"kind\":\"surface.apply_patch\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"patch_operation_count\":2" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"surface_patch_fill_class\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"write_policy\":\"fill_empty_only\"" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"publish_allowed\":false" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains( wxS( "\"direct_publish\":false" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    const wxString& journal = runtime.Attempts().front().m_JournalJson;
    BOOST_CHECK( journal.Contains( wxS( "\"kind\":\"surface.apply_patch\"" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "\"surface_patch_fill_class\"" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "\"patch_operation_count\":2" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "\"write_policy\":\"fill_empty_only\"" ) ) );
    BOOST_CHECK( journal.Contains(
            wxS( "\"merged_from_tool_call_id\":\"call_surface_patch\"" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "render_freshness_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( SurfaceReviewRequiresSuccessfulCorrectionAfterPreWriteScriptFailure )
{
    for( bool corrected : { false, true } )
    {
        auto provider = std::make_unique<SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER>();
        provider->m_StartWithWorkerError = true;
        NEXT_ACTION_SCRIPTED_PYTHON_WORKER worker( [corrected]( const AI_EXECUTION_SESSION& session,
                                                               const AI_PYTHON_SCRIPT_REQUEST& req )
        {
            if( corrected && !req.m_ScriptText.Contains( wxS( "bad_script" ) ) )
                return defaultNextActionScriptWorkerResult( session, req );
            AI_PYTHON_SCRIPT_RESULT error;
            error.m_ErrorCode = wxS( "python_exception" );
            error.m_Ok = false;
            return error;
        } );
        PUBLISH_READY_NEXT_ACTION_SERVICES services;
        AI_NEXT_ACTION_RUNTIME runtime( std::move( provider ), &services.m_Validation, &services.m_Preview );
        runtime.SetPythonWorker( &worker );
        BOOST_CHECK_EQUAL( runtime.Update( makePanelFillTriggerWithTargetScope() ).has_value(), corrected );
        BOOST_CHECK_GE( worker.m_RunCount, 2 );
    }
}

BOOST_AUTO_TEST_CASE( BatchingReviewChecksSavesOneProviderRoundWithoutSkippingReview )
{
    size_t serialCalls = 0;
    const wxString directory = uniqueNextActionSessionDirectory( wxS( "batch_checks" ) );
    AI_NEXT_ACTION_SESSION_STORE store( directory );
    for( bool batch : { false, true } )
    {
        auto* provider = new SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER();
        provider->m_BatchChecks = batch;
        PUBLISH_READY_NEXT_ACTION_SERVICES services;
        AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                        &services.m_Validation, &services.m_Preview };
        runtime.SetSessionStore( &store );
        attachDefaultNextActionScriptWorker( runtime );
        BOOST_REQUIRE( runtime.Update( makePanelFillTriggerWithTargetScope() ).has_value() );
        if( !batch )
        {
            serialCalls = provider->m_Requests.size();
            continue;
        }

        BOOST_REQUIRE_EQUAL( provider->m_Requests.size() + 1, serialCalls );
        const auto& review = provider->m_Requests.back();
        BOOST_CHECK( review.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionReview );
        BOOST_REQUIRE_EQUAL( review.m_ToolResults.size(), 3 );
        for( const auto& result : review.m_ToolResults )
            BOOST_CHECK( result.m_Executed && result.m_ErrorCode.empty() );
        const auto body = nlohmann::json::parse( AiTestUtf8( AiTestOpenAiRequestBodyJson( review ) ) );
        const auto& msgs = body.at( "messages" );
        auto calls = std::find_if( msgs.begin(), msgs.end(), []( const auto& msg ) {
            return msg.contains( "tool_calls" ) && msg.at( "tool_calls" ).size() == 2;
        } );
        BOOST_REQUIRE( calls != msgs.end() && std::distance( calls, msgs.end() ) >= 3 );
        for( int i = 0; i < 2; ++i )
        {
            const auto& result = *( calls + 1 + i );
            BOOST_CHECK( result.at( "role" ) == "tool" );
            BOOST_CHECK( result.at( "tool_call_id" ) == calls->at( "tool_calls" ).at( i ).at( "id" ) );
        }

        wxString error;
        const auto session = store.LoadSession( review.m_ConversationId, error );
        BOOST_REQUIRE( error.empty() );
        std::vector<size_t> reviewBatches;
        for( const auto& message : session.m_Messages )
        {
            if( !message.m_ToolCalls.empty()
                && message.m_ToolCalls.front().m_RequestId == review.m_RequestId )
                reviewBatches.push_back( message.m_ToolCalls.size() );
        }
        const std::vector<size_t> expected{ 1, 2 };
        BOOST_CHECK( reviewBatches == expected );
    }
    wxFileName::Rmdir( directory, wxPATH_RMDIR_RECURSIVE );
}

BOOST_AUTO_TEST_CASE( RuntimeNativeGridReviewPublishesWithoutPcbPreviewOrDrcServices )
{
    auto* provider = new SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER();
    provider->m_ReviewGridDiffOnly = true;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    attachDefaultNextActionScriptWorker( runtime );

    auto trigger = makePanelFillTriggerWithTargetScope();
    auto& panel = trigger.m_ContextSnapshot.m_PanelStates.front();
    auto state = nlohmann::json::parse( AiTestUtf8( panel.m_StateJson ) );
    state["surface_instance"] = 1;
    state["surface_revision"] = 17;
    state["selection_fingerprint"] = "cell:row.power:class";
    state["overlap_set"] = { "row.power", "row.gpio" };
    panel.m_StateJson = wxString::FromUTF8( state.dump() );

    auto suggestion = runtime.Update( trigger );
    const auto& tools = provider->m_Requests.back().m_Context.m_Tools;
    const auto find = [&]( const wxString& name )
    {
        return std::find_if( tools.begin(), tools.end(), [&]( const auto& tool ){ return tool.m_Name == name; } );
    };
    BOOST_CHECK( find( wxS( "routing_create_bus_segments" ) ) == tools.end() );
    BOOST_CHECK( find( wxS( "kisurf_get_board_view" ) ) != tools.end() );
    const auto validator = find( wxS( "validate_hidden_attempt" ) );
    BOOST_REQUIRE( validator != tools.end() );
    const auto schema = nlohmann::json::parse( AiTestUtf8( validator->m_ParametersSchemaJson ) );
    BOOST_CHECK( schema.at( "properties" ).empty() );
    BOOST_CHECK( schema.at( "additionalProperties" ) == false );
    const auto& reviewed = provider->m_Requests.back().m_ToolResults;
    BOOST_REQUIRE_EQUAL( reviewed.size(), 2 );
    BOOST_CHECK_EQUAL( reviewed.front().m_ToolName, wxString( "kisurf_run_script" ) );
    BOOST_CHECK_EQUAL( reviewed.back().m_ToolName, wxString( "validate_hidden_attempt" ) );
    const auto facts = toolResultPayloadJson( reviewed.back() );
    BOOST_REQUIRE_MESSAGE( facts.contains( "grid_observation" ), facts.dump() );
    BOOST_CHECK( facts.at( "grid_observation" ).at( "mode" ) == "native_grid_diff" );
    BOOST_CHECK( facts.at( "validation" ).at( "pcb_drc" ) == "not_applicable" );
    BOOST_REQUIRE( suggestion.has_value() );
}

BOOST_AUTO_TEST_CASE( RuntimeBoardViewToolExposesSurfacePatchPreviewFacts )
{
    auto* provider = new SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makePanelFillTriggerWithTargetScope() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );

    const auto& catalog = publishRequest.m_Context.m_Tools;
    const auto validator = std::find_if( catalog.begin(), catalog.end(), []( const auto& tool )
                                         { return tool.m_Name == wxS( "validate_hidden_attempt" ); } );
    BOOST_REQUIRE( validator != catalog.end() );
    BOOST_CHECK( nlohmann::json::parse( AiTestUtf8( validator->m_ParametersSchemaJson ) )
                         .at( "properties" ).contains( "level" ) );

    const AI_TOOL_CALL_RECORD& renderResult =
            publishRequest.m_ToolResults.at( 1 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_surface_patch" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"tool\":\"kisurf_get_board_view\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"surface_patch_previews\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"kind\":\"surface_patch_preview\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"surface_id\":\"board_setup.clearance\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"table_id\":\"clearance.rules\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"patch_operation_count\":2" ) ) );
    nlohmann::json renderPayload = toolResultPayloadJson( renderResult );
    const nlohmann::json& preview =
            renderPayload["surface_patch_previews"].front();
    BOOST_REQUIRE( preview.contains( "expected_surface_revision" ) );
    BOOST_REQUIRE( preview.contains( "expected_schema_version" ) );
    BOOST_REQUIRE( preview.contains( "expected_selection_fingerprint" ) );
    BOOST_REQUIRE( preview.contains( "expected_overlap_set" ) );
    BOOST_CHECK_EQUAL( preview["expected_surface_revision"].get<int>(), 17 );
    BOOST_CHECK_EQUAL( preview["expected_schema_version"].get<std::string>(),
                       "net-class-v1" );
    BOOST_CHECK_EQUAL(
            preview["expected_selection_fingerprint"].get<std::string>(),
            "cell:row.power:class" );
    BOOST_REQUIRE_EQUAL( preview["expected_overlap_set"].size(), 2 );
    BOOST_REQUIRE( preview.contains( "surface_patch_diff_entries" ) );
    BOOST_REQUIRE_EQUAL( preview["surface_patch_diff_entries"].size(), 2 );
    BOOST_CHECK_EQUAL( preview["surface_patch_diff_entry_count"].get<size_t>(), 2 );

    const nlohmann::json& cellDiff =
            preview["surface_patch_diff_entries"].at( 0 );
    BOOST_CHECK_EQUAL( cellDiff["kind"].get<std::string>(), "set_cell" );
    BOOST_CHECK_EQUAL( cellDiff["surface_id"].get<std::string>(),
                       "board_setup.clearance" );
    BOOST_CHECK_EQUAL( cellDiff["table_id"].get<std::string>(),
                       "clearance.rules" );
    BOOST_CHECK_EQUAL( cellDiff["row_id"].get<std::string>(), "row.power" );
    BOOST_CHECK_EQUAL( cellDiff["column_id"].get<std::string>(), "class" );
    BOOST_CHECK_EQUAL( cellDiff["value"].get<std::string>(), "Power" );
    BOOST_CHECK_EQUAL(
            cellDiff["target_path"].get<std::string>(),
            "surfaces.board_setup.clearance.tables.clearance.rules.rows.row.power.cells.class" );
    BOOST_REQUIRE( cellDiff.contains( "visual_target" ) );
    const nlohmann::json& cellVisualTarget = cellDiff["visual_target"];
    BOOST_CHECK_EQUAL( cellVisualTarget["kind"].get<std::string>(),
                       "table_cell" );
    BOOST_CHECK_EQUAL( cellVisualTarget["surface_id"].get<std::string>(),
                       "board_setup.clearance" );
    BOOST_CHECK_EQUAL( cellVisualTarget["table_id"].get<std::string>(),
                       "clearance.rules" );
    BOOST_CHECK_EQUAL( cellVisualTarget["row_id"].get<std::string>(),
                       "row.power" );
    BOOST_CHECK_EQUAL( cellVisualTarget["column_id"].get<std::string>(),
                       "class" );

    const nlohmann::json& secondCellDiff =
            preview["surface_patch_diff_entries"].at( 1 );
    BOOST_CHECK_EQUAL( secondCellDiff["kind"].get<std::string>(), "set_cell" );
    BOOST_CHECK_EQUAL( secondCellDiff["surface_id"].get<std::string>(),
                       "board_setup.clearance" );
    BOOST_CHECK_EQUAL( secondCellDiff["table_id"].get<std::string>(),
                       "clearance.rules" );
    BOOST_CHECK_EQUAL( secondCellDiff["row_id"].get<std::string>(), "row.gpio" );
    BOOST_CHECK_EQUAL( secondCellDiff["column_id"].get<std::string>(), "class" );
    BOOST_CHECK_EQUAL( secondCellDiff["value"].get<std::string>(), "GPIO" );
    BOOST_CHECK_EQUAL(
            secondCellDiff["target_path"].get<std::string>(),
            "surfaces.board_setup.clearance.tables.clearance.rules.rows.row.gpio.cells.class" );
    BOOST_REQUIRE( preview.contains( "surface_patch_diff_summary" ) );
    const nlohmann::json& diffSummary =
            preview["surface_patch_diff_summary"];
    BOOST_CHECK_EQUAL( diffSummary["diff_entry_count"].get<size_t>(), 2 );
    BOOST_CHECK_EQUAL( diffSummary["table_cell_count"].get<size_t>(), 2 );
    BOOST_CHECK_EQUAL( diffSummary["field_count"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL(
            diffSummary["unknown_previous_value_count"].get<size_t>(), 0 );
    for( const auto& diff : preview.at( "surface_patch_diff_entries" ) )
    {
        BOOST_CHECK( diff.at( "previous_value_known" ).get<bool>() );
        BOOST_CHECK_EQUAL( diff.at( "previous_value" ).get<std::string>(), "" );
    }
    BOOST_CHECK_EQUAL( diffSummary["changed_value_count"].get<size_t>(), 2 );
    BOOST_CHECK_EQUAL( diffSummary["unchanged_value_count"].get<size_t>(), 0 );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"surface_patch_fill_class\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"direct_publish\":false" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains(
            wxS( "\"publish_allowed\":false" ) ) );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );

    const AI_TOOL_CALL_RECORD& validationResult =
            publishRequest.m_ToolResults.at( 2 );
    BOOST_CHECK_EQUAL( validationResult.m_ToolCallId,
                       wxString( wxS( "call_validate_surface_patch" ) ) );
    BOOST_CHECK_EQUAL( validationResult.m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBoardViewToolExpandsSurfacePatchFillOps )
{
    auto* provider = new SURFACE_PATCH_FILL_OPS_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makePanelFillTriggerWithTargetScope() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );

    const AI_TOOL_CALL_RECORD& renderResult =
            publishRequest.m_ToolResults.at( 1 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_surface_patch_fill_ops" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );

    nlohmann::json renderPayload = toolResultPayloadJson( renderResult );
    BOOST_REQUIRE( renderPayload.contains( "surface_patch_previews" ) );
    const nlohmann::json& preview =
            renderPayload["surface_patch_previews"].front();
    BOOST_CHECK_EQUAL( preview["patch_operation_count"].get<size_t>(), 4 );
    BOOST_REQUIRE( preview.contains( "surface_patch_diff_entries" ) );
    BOOST_REQUIRE_EQUAL( preview["surface_patch_diff_entries"].size(), 6 );
    BOOST_CHECK_EQUAL( preview["surface_patch_diff_entry_count"].get<size_t>(), 6 );

    size_t fillRowCount = 0;
    size_t fillColumnCount = 0;
    size_t fillRangeCount = 0;
    size_t setPropertyCount = 0;
    bool   sawPowerClass = false;
    bool   sawPowerPriority = false;
    bool   sawGpioClass = false;
    bool   sawDefaultClearance = false;

    for( const nlohmann::json& diff : preview["surface_patch_diff_entries"] )
    {
        const std::string sourceOp =
                diff.value( "source_patch_op", std::string() );

        if( sourceOp == "fill_row" )
            ++fillRowCount;
        else if( sourceOp == "fill_column" )
            ++fillColumnCount;
        else if( sourceOp == "fill_range" )
            ++fillRangeCount;
        else if( sourceOp == "set_property" )
            ++setPropertyCount;

        if( diff.value( "row_id", std::string() ) == "row.power"
            && diff.value( "column_id", std::string() ) == "class"
            && diff["value"].get<std::string>() == "Power" )
        {
            sawPowerClass = true;
        }

        if( diff.value( "row_id", std::string() ) == "row.power"
            && diff.value( "column_id", std::string() ) == "priority"
            && diff["value"].get<int>() == 1 )
        {
            sawPowerPriority = true;
        }

        if( diff.value( "row_id", std::string() ) == "row.gpio"
            && diff.value( "column_id", std::string() ) == "class"
            && diff["value"].get<std::string>() == "GPIO" )
        {
            sawGpioClass = true;
        }

        if( diff.value( "kind", std::string() ) == "set_field"
            && diff.value( "field_id", std::string() ) == "default_clearance"
            && diff["value"].get<std::string>() == "0.20mm" )
        {
            sawDefaultClearance = true;
        }
    }

    BOOST_CHECK_EQUAL( fillRowCount, 2 );
    BOOST_CHECK_EQUAL( fillColumnCount, 2 );
    BOOST_CHECK_EQUAL( fillRangeCount, 1 );
    BOOST_CHECK_EQUAL( setPropertyCount, 1 );
    BOOST_CHECK( sawPowerClass );
    BOOST_CHECK( sawPowerPriority );
    BOOST_CHECK( sawGpioClass );
    BOOST_CHECK( sawDefaultClearance );

    BOOST_REQUIRE( preview.contains( "surface_patch_diff_summary" ) );
    const nlohmann::json& diffSummary =
            preview["surface_patch_diff_summary"];
    BOOST_CHECK_EQUAL( diffSummary["diff_entry_count"].get<size_t>(), 6 );
    BOOST_CHECK_EQUAL( diffSummary["table_cell_count"].get<size_t>(), 5 );
    BOOST_CHECK_EQUAL( diffSummary["field_count"].get<size_t>(), 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeBeginPreviewProjectsSurfacePatchDiffOverlays )
{
    auto* provider = new SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makePanelFillTriggerWithTargetScope() );

    BOOST_REQUIRE( suggestion.has_value() );

    RUNTIME_PREVIEW_RECORDING_ADAPTER adapter;
    AI_PREVIEW_MANAGER                previewManager( adapter );

    BOOST_REQUIRE( runtime.BeginPreview( suggestion->m_Id, previewManager ) );
    BOOST_REQUIRE_EQUAL( adapter.m_BeginIds.size(), 1 );
    BOOST_REQUIRE_EQUAL( adapter.m_Overlays.size(), 2 );
    BOOST_REQUIRE_EQUAL( previewManager.CurrentPreviewOverlays().size(), 2 );

    const AI_PREVIEW_ITEM_OVERLAY& overlay = adapter.m_Overlays.front();
    BOOST_CHECK_EQUAL( overlay.m_OverlayKind,
                       wxString( wxS( "structured_surface_patch" ) ) );
    BOOST_CHECK_EQUAL( overlay.m_Severity, wxString( wxS( "preview" ) ) );
    BOOST_CHECK( overlay.m_ItemLabel.Contains(
            wxS( "surfaces.board_setup.clearance.tables.clearance.rules"
                 ".rows.row.power.cells.class" ) ) );
    BOOST_CHECK( overlay.m_Message.Contains( wxS( "row.power" ) ) );
    BOOST_CHECK( overlay.m_Message.Contains( wxS( "class" ) ) );
    BOOST_CHECK( overlay.m_Message.Contains( wxS( "Power" ) ) );
    BOOST_CHECK( overlay.m_GeometryJson.Contains(
            wxS( "\"kind\":\"table_cell\"" ) ) );
    BOOST_CHECK( overlay.m_GeometryJson.Contains(
            wxS( "\"column_id\":\"class\"" ) ) );
    BOOST_CHECK( overlay.m_GeometryJson.Contains(
            wxS( "\"proposed_value\":\"Power\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBoardViewToolExposesValueAwareSurfacePatchDiff )
{
    auto* provider = new SURFACE_PATCH_REVISE_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makePanelFillTriggerWithTargetScope() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );

    const AI_TOOL_CALL_RECORD& renderResult =
            publishRequest.m_ToolResults.at( 2 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_surface_patch_revision" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );

    nlohmann::json renderPayload = toolResultPayloadJson( renderResult );
    BOOST_REQUIRE( renderPayload.contains( "surface_patch_previews" ) );
    BOOST_REQUIRE_EQUAL( renderPayload["surface_patch_previews"].size(), 2 );

    const nlohmann::json& revisedPreview =
            renderPayload["surface_patch_previews"].at( 1 );
    BOOST_CHECK_EQUAL( revisedPreview["alias"].get<std::string>(),
                       "surface_patch_revised" );
    BOOST_REQUIRE( revisedPreview.contains( "surface_patch_diff_entries" ) );
    BOOST_REQUIRE_EQUAL( revisedPreview["surface_patch_diff_entries"].size(), 1 );

    const nlohmann::json& diff =
            revisedPreview["surface_patch_diff_entries"].front();
    BOOST_CHECK_EQUAL( diff["target_path"].get<std::string>(),
                       "surfaces.board_setup.clearance.tables.clearance.rules.rows.row.power.cells.class" );
    BOOST_REQUIRE( diff.contains( "previous_value" ) );
    BOOST_REQUIRE( diff.contains( "proposed_value" ) );
    BOOST_REQUIRE( diff.contains( "value_changed" ) );
    BOOST_CHECK_EQUAL( diff["previous_value"].get<std::string>(), "Power" );
    BOOST_CHECK_EQUAL( diff["proposed_value"].get<std::string>(), "HighPower" );
    BOOST_CHECK( diff["value_changed"].get<bool>() );
    BOOST_REQUIRE( revisedPreview.contains( "surface_patch_diff_summary" ) );
    const nlohmann::json& summary =
            revisedPreview["surface_patch_diff_summary"];
    BOOST_CHECK_EQUAL( summary["diff_entry_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["table_cell_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["field_count"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL( summary["changed_value_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["unchanged_value_count"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL(
            summary["unknown_previous_value_count"].get<size_t>(), 0 );
}


BOOST_AUTO_TEST_CASE( RuntimeRoutingCreateBusSegmentsToolLowersAndFeedsBoardView )
{
    auto* provider =
            new ROUTING_CREATE_BUS_SEGMENTS_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 2 );

    const AI_TOOL_CALL_RECORD& editResult =
            toolResults.at( 0 );
    BOOST_CHECK_EQUAL( editResult.m_ToolCallId,
                       wxString( wxS( "call_routing_bus_edit" ) ) );
    BOOST_CHECK_EQUAL( editResult.m_ToolName,
                       wxString( wxS( "routing_create_bus_segments" ) ) );
    BOOST_CHECK( editResult.m_Allowed );
    BOOST_CHECK( editResult.m_Executed );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"tool\":\"routing.create_bus_segments\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"operation_count\":2" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"kind\":\"pcb.create_track_segment\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains( wxS( "\"net\":\"D0\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains( wxS( "\"net\":\"D1\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"routing_bus_edit:lane:0\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"routing_bus_edit:lane:1\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"merged_from_tool\":\"routing.create_bus_segments\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"direct_publish\":false" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"publish_allowed\":false" ) ) );

    const AI_TOOL_CALL_RECORD& renderResult =
            toolResults.at( 1 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_routing_bus_edit" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeExecutesRoutingCandidateBoundedPlanThroughScriptTool )
{
    auto* provider =
            new ROUTING_CANDIDATE_PLAN_THEN_SCRIPT_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 3 );

    const AI_TOOL_CALL_RECORD& scriptResult =
            toolResults.at( 1 );
    BOOST_CHECK_EQUAL( scriptResult.m_ToolCallId,
                       wxString( wxS( "call_execute_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL( scriptResult.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( scriptResult.m_Allowed );
    BOOST_CHECK( scriptResult.m_Executed );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"status\":\"script_executed\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"kind\":\"pcb.delete_items\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"kind\":\"pcb.create_track_polyline\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"replace_path_polyline:segment:0\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"replace_path_polyline:segment:1\"" ) ) );

    const AI_TOOL_CALL_RECORD& renderResult =
            toolResults.at( 2 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "\"call_execute_candidate_plan\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "\"replace_path_polyline:segment:1\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksConstraintReroutePublishWithoutHintedValidation )
{
    auto* provider =
            new ROUTING_CANDIDATE_PLAN_THEN_SCRIPT_NEXT_ACTION_PROVIDER( true );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 3 );

    const AI_TOOL_CALL_RECORD& scriptResult =
            toolResults.at( 1 );
    BOOST_CHECK_EQUAL( scriptResult.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "\"status\":\"script_executed\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains(
            wxS( "run_validate_hidden_attempt_before_publish" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_hint_not_satisfied" ) ) );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesConstraintRerouteAfterHintedValidation )
{
    auto* provider =
            new ROUTING_CANDIDATE_PLAN_THEN_SCRIPT_NEXT_ACTION_PROVIDER( true, true );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 6 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 4 );

    const AI_TOOL_CALL_RECORD& validationResult =
            publishRequest.m_ToolResults.at( 3 );
    BOOST_CHECK_EQUAL( validationResult.m_ToolCallId,
                       wxString( wxS( "call_validate_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL( validationResult.m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK( validationResult.m_Allowed );
    BOOST_CHECK( validationResult.m_Executed );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"tool\":\"validate.hidden_attempt\"" ) ) );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"scope\":\"affected_area\"" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_CHECK( !runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_hint_not_satisfied" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"call_validate_candidate_plan\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksConstraintRerouteWhenHintedValidationPrecedesMutation )
{
    auto* provider =
            new CONSTRAINT_REROUTE_VALIDATE_BEFORE_EXECUTE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 6 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 4 );

    BOOST_CHECK_EQUAL(
            toolResults.at( 1 ).m_ToolCallId,
            wxString( wxS( "call_validate_before_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL(
            toolResults.at( 2 ).m_ToolCallId,
            wxString( wxS( "call_execute_candidate_plan" ) ) );
    const nlohmann::json scriptResult =
            toolResultPayloadJson( toolResults.at( 2 ) );
    const std::string scriptStatus = scriptResult.value( "status", std::string() );
    BOOST_CHECK_EQUAL( scriptStatus, "script_executed" );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_hint_not_satisfied" ) ) );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeAllowsRolledBackConstraintMutationWithoutHintedValidation )
{
    auto* provider =
            new CONSTRAINT_REROUTE_EXECUTE_THEN_ROLLBACK_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 6 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 4 );

    BOOST_CHECK_EQUAL(
            toolResults.at( 1 ).m_ToolCallId,
            wxString( wxS( "call_execute_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL(
            toolResults.at( 2 ).m_ToolCallId,
            wxString( wxS( "call_rollback_candidate_plan" ) ) );
    BOOST_CHECK( toolResults.at( 2 ).m_ResultJson.Contains(
            wxS( "\"rolled_back_tool_call_id\":\"call_execute_candidate_plan\"" ) ) );

    BOOST_CHECK( !runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_hint_not_satisfied" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"call_rollback_candidate_plan\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksConstraintRerouteWhenHintedRenderPrecedesMutation )
{
    auto* provider =
            new CONSTRAINT_REROUTE_RENDER_BEFORE_EXECUTE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 6 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 4 );

    BOOST_CHECK_EQUAL(
            toolResults.at( 1 ).m_ToolCallId,
            wxString( wxS( "call_render_before_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL(
            toolResults.at( 2 ).m_ToolCallId,
            wxString( wxS( "call_execute_candidate_plan" ) ) );
    BOOST_CHECK_EQUAL(
            toolResults.at( 3 ).m_ToolCallId,
            wxString( wxS( "call_validate_after_stale_render" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "render_hint_not_satisfied" ) ) );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeHiddenAttemptExecutesAtomicOperationIntoShadowJournal )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    const wxString journal = runtime.Attempts().front().m_JournalJson;
    BOOST_CHECK( journal.Contains( wxS( "\"kind\":\"pcb.create_via\"" ) ) );
    BOOST_CHECK( journal.Contains( wxS( "\"created_handles\":[{\"" ) ) );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_ToolRoundCount, 3 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_MutationCount, 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_RenderCount, 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_ValidationCount, 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_CreatedObjectCount, 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_TouchedObjectCount, 1 );
    BOOST_CHECK( runtime.Attempts().front().m_BudgetCounters.m_TouchedObjectSetJson.Contains(
            wxS( "ai://session/" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "budget_counters" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "touched_object_set" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeCandidateMutationProvenanceComesFromUnifiedExecutor )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    const AI_NEXT_ACTION_ATTEMPT_RECORD& attempt = runtime.Attempts().front();
    const nlohmann::json provenance = nlohmann::json::parse(
            attempt.m_ProvenanceJson.ToStdString(), nullptr, false );
    BOOST_REQUIRE( provenance.is_object() );
    BOOST_REQUIRE( provenance.contains( "tool_results" ) );
    BOOST_REQUIRE( provenance["tool_results"].is_array() );
    BOOST_REQUIRE_GE( provenance["tool_results"].size(), 1 );

    const nlohmann::json& mutation = provenance["tool_results"].front();
    BOOST_CHECK_EQUAL( mutation.value( "tool", std::string() ),
                       "shadow_apply_candidate" );
    BOOST_CHECK_EQUAL( mutation.value( "effect", std::string() ),
                       "hidden_mutation" );
    BOOST_CHECK_GT( mutation.value( "execution_id", uint64_t{ 0 } ), 0 );
    BOOST_CHECK_EQUAL( mutation.value( "attempt_id", uint64_t{ 0 } ),
                       attempt.m_Id );
    BOOST_CHECK( mutation.value( "state_changed", false ) );
    BOOST_CHECK( !mutation.value( "board_changed", true ) );
    BOOST_REQUIRE( mutation.contains( "payload" ) );
    BOOST_REQUIRE( mutation["payload"].is_object() );
    BOOST_CHECK_EQUAL( mutation["payload"].value( "tool", std::string() ),
                       "shadow.apply_candidate" );
    BOOST_CHECK_EQUAL( mutation["payload"].value( "attempt_id", uint64_t{ 0 } ),
                       attempt.m_Id );
    BOOST_CHECK_EQUAL( mutation["payload"].value( "candidate_index", size_t{ 1 } ),
                       attempt.m_CandidateIndex );
    BOOST_CHECK( mutation["payload"].value( "mutation_applied", false ) );
    BOOST_CHECK( mutation["payload"].value( "mutated_shadow", false ) );
    BOOST_CHECK( !mutation["payload"].value( "live_board_touched", true ) );
    BOOST_CHECK( mutation["payload"].contains( "session_journal" ) );
}


BOOST_AUTO_TEST_CASE( ShadowApplyCandidatePreservesDirectFailureAcrossRepeatedCall )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );
    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 9401;
    AI_OBSERVATION_PACKET observation;
    observation.m_Id = 9402;

    AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
    attempt.m_Id = 9403;
    attempt.m_CandidateIndex = 0;
    attempt.m_HiddenSessionId = attempt.m_Id;
    attempt.m_Candidate.m_ArgumentsJson = wxS( "{}" );

    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = attempt.m_HiddenSessionId;
    options.m_BoardId = wxS( "next-action-direct-failure" );
    options.m_BaseHash = wxS( "direct-failure-base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );
    attempt.m_BaseCheckpointId = session.Checkpoint( wxS( "before failure" ) );
    attempt.m_HiddenStepId = session.BeginStep( wxS( "failing candidate" ) );

    AI_NEXT_ACTION_TOOL_EXECUTION_BINDING binding;
    binding.m_Tools = &nextActionTools;
    binding.m_Observation = &observation;
    binding.m_Attempt = &attempt;
    binding.m_AttemptSession = &session;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_direct_failure" );
    call.m_ToolName = wxS( "shadow_apply_candidate" );
    call.m_ArgumentsJson = wxS( "{\"candidate_index\":0}" );

    const AI_TOOL_INVOCATION_RESULT first =
            executor.HandleToolCall( request, call, &binding );
    const nlohmann::json firstEnvelope = nlohmann::json::parse(
            first.m_ResultJson.ToStdString() );
    const nlohmann::json& firstPayload = firstEnvelope["payload"];
    BOOST_CHECK( !firstEnvelope.value( "ok", true ) );
    BOOST_CHECK( !firstEnvelope.value( "state_changed", true ) );
    BOOST_CHECK( !firstEnvelope.value( "board_changed", true ) );
    BOOST_CHECK_EQUAL( firstPayload.value( "status", std::string() ),
                       "candidate_failed" );
    BOOST_CHECK( !firstPayload.value( "mutation_applied", true ) );
    BOOST_CHECK( !firstPayload.value( "mutated_shadow", true ) );
    BOOST_CHECK_EQUAL( firstPayload.value( "successful_mutation_count", 99 ), 0 );
    BOOST_CHECK_EQUAL( firstPayload.value( "failed_operation_count", 0 ), 1 );
    const size_t operationCount = session.Journal().Operations().size();
    BOOST_REQUIRE_EQUAL( operationCount, 1 );

    call.m_ToolCallId = wxS( "call_direct_failure_repeat" );
    const AI_TOOL_INVOCATION_RESULT repeated =
            executor.HandleToolCall( request, call, &binding );
    const nlohmann::json repeatedEnvelope = nlohmann::json::parse(
            repeated.m_ResultJson.ToStdString() );
    const nlohmann::json& repeatedPayload = repeatedEnvelope["payload"];
    BOOST_CHECK( !repeatedEnvelope.value( "ok", true ) );
    BOOST_CHECK( !repeatedEnvelope.value( "state_changed", true ) );
    BOOST_CHECK( !repeatedEnvelope.value( "board_changed", true ) );
    BOOST_CHECK_EQUAL( repeatedPayload.value( "status", std::string() ),
                       "candidate_failed" );
    BOOST_CHECK( !repeatedPayload.value( "mutation_applied", true ) );
    BOOST_CHECK( !repeatedPayload.value( "mutated_shadow", true ) );
    BOOST_CHECK_EQUAL( repeatedPayload.value( "successful_mutation_count", 99 ), 0 );
    BOOST_CHECK_EQUAL( repeatedPayload.value( "failed_operation_count", 0 ), 1 );
    BOOST_CHECK_EQUAL( session.Journal().Operations().size(), operationCount );
}


BOOST_AUTO_TEST_CASE( ShadowApplyCandidateReportsPartialPlanMutationFacts )
{
    AI_NEXT_ACTION_TOOL_REGISTRY nextActionTools;
    AI_TOOL_REGISTRY registry;
    RegisterNextActionRuntimeTools( registry, nextActionTools, AI_NEXT_ACTION_TOOL_PHASE::HiddenAttempt );
    AI_ACTIVITY_LOG executorLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::NextAction,
                               executorLog );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 9411;
    AI_OBSERVATION_PACKET observation;
    observation.m_Id = 9412;

    AI_NEXT_ACTION_ATTEMPT_RECORD attempt;
    attempt.m_Id = 9413;
    attempt.m_CandidateIndex = 0;
    attempt.m_HiddenSessionId = attempt.m_Id;
    attempt.m_Candidate.m_ArgumentsJson =
            wxS( "{\"plan\":{\"operations\":["
                 "{\"kind\":\"pcb.create_via\",\"arguments\":{"
                 "\"position\":{\"x\":1000,\"y\":2000},"
                 "\"net\":\"GND\",\"alias\":\"partial_via\"}},"
                 "{\"kind\":\"pcb.create_shape\",\"arguments\":{}}]}}" );

    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = attempt.m_HiddenSessionId;
    options.m_BoardId = wxS( "next-action-partial-failure" );
    options.m_BaseHash = wxS( "partial-failure-base" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    AI_EXECUTION_SESSION session( options );
    attempt.m_BaseCheckpointId = session.Checkpoint( wxS( "before partial" ) );
    attempt.m_HiddenStepId = session.BeginStep( wxS( "partial candidate" ) );

    AI_NEXT_ACTION_TOOL_EXECUTION_BINDING binding;
    binding.m_Tools = &nextActionTools;
    binding.m_Observation = &observation;
    binding.m_Attempt = &attempt;
    binding.m_AttemptSession = &session;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = request.m_RequestId;
    call.m_ToolCallId = wxS( "call_partial_failure" );
    call.m_ToolName = wxS( "shadow_apply_candidate" );
    call.m_ArgumentsJson = wxS( "{\"candidate_index\":0}" );

    const AI_TOOL_INVOCATION_RESULT result =
            executor.HandleToolCall( request, call, &binding );
    const nlohmann::json envelope = nlohmann::json::parse(
            result.m_ResultJson.ToStdString() );
    const nlohmann::json& payload = envelope["payload"];
    BOOST_CHECK( !envelope.value( "ok", true ) );
    BOOST_CHECK_EQUAL( envelope.value( "effect", std::string() ),
                       "hidden_mutation" );
    BOOST_CHECK( envelope.value( "state_changed", false ) );
    BOOST_CHECK( !envelope.value( "board_changed", true ) );
    BOOST_CHECK_EQUAL( payload.value( "status", std::string() ),
                       "candidate_partially_applied" );
    BOOST_CHECK( payload.value( "mutation_applied", false ) );
    BOOST_CHECK( payload.value( "mutated_shadow", false ) );
    BOOST_CHECK( payload.value( "partial_mutation", false ) );
    BOOST_CHECK_EQUAL( payload.value( "successful_mutation_count", 0 ), 1 );
    BOOST_CHECK_EQUAL( payload.value( "failed_operation_count", 0 ), 1 );
    BOOST_CHECK_EQUAL( session.Journal().Operations().size(), 2 );
}


BOOST_AUTO_TEST_CASE( RuntimeBuildAttemptDoesNotCallAtomicExecutorDirectly )
{
    const std::string runtimeSource = readNextActionRuntimeSource();
    const std::string buildAttemptBody = nextActionSourceFunctionBody(
            runtimeSource,
            "AI_NEXT_ACTION_RUNTIME::buildAttempt(",
            "AI_NEXT_ACTION_RUNTIME::buildPublishDecision(" );

    BOOST_CHECK_EQUAL(
            buildAttemptBody.find( "AI_ATOMIC_OPERATION_EXECUTOR::Execute" ),
            std::string::npos );
    BOOST_CHECK( buildAttemptBody.find( "AI_TOOL_EXECUTOR" )
                 != std::string::npos );
    BOOST_CHECK( buildAttemptBody.find( "shadow_apply_candidate" )
                 != std::string::npos );
}


BOOST_AUTO_TEST_CASE( RuntimeCoercesMalformedReviewBeforeAbandoningActiveToolPreview )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "The hidden attempt looks acceptable; publish the preview." ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );

    const AI_PROVIDER_REQUEST& recoveryRequest = provider->m_Requests.back();
    BOOST_CHECK( recoveryRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK( recoveryRequest.m_ToolResults.empty() );
    BOOST_CHECK( requestToolResultsAreRegisteredNextActionTools(
            recoveryRequest ) );

    const std::vector<nlohmann::json> feedbackFacts =
            nextActionRuntimeFeedbackFacts( recoveryRequest );
    BOOST_REQUIRE_EQUAL( feedbackFacts.size(), 1 );
    const nlohmann::json& feedback = feedbackFacts.front();
    BOOST_CHECK_EQUAL( feedback.value( "schema", std::string() ),
                       "kisurf.ai.next_action_runtime_feedback" );
    BOOST_CHECK_EQUAL( feedback.value( "schema_version", 0 ), 1 );
    BOOST_CHECK_EQUAL( feedback.value( "feedback_type", std::string() ),
                       "review_schema" );
    BOOST_CHECK_EQUAL( feedback.value( "status", std::string() ),
                       "invalid_review_schema" );
    BOOST_CHECK( feedback.contains( "required_fields" ) );
    BOOST_CHECK( feedback.contains( "required_review_basis" ) );
    BOOST_CHECK( feedback.contains( "original_review_excerpt" ) );

    const std::string feedbackText = feedback.dump();
    BOOST_CHECK_EQUAL( feedbackText.find( "retry" ), std::string::npos );
    BOOST_CHECK_EQUAL( feedbackText.find( "retry_hint" ), std::string::npos );
    BOOST_CHECK_EQUAL( feedbackText.find( "fallback" ), std::string::npos );
    BOOST_CHECK( !providerMessagesContainToolName(
            recoveryRequest, "review_schema_feedback" ) );
    BOOST_CHECK( !providerMessagesContainToolName(
            recoveryRequest, "preview_gate_feedback" ) );
    BOOST_CHECK( runtime.CanPreview( suggestion->m_Id ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotConstructInternalFeedbackAsToolCallRecords )
{
    const std::string runtimeSource = readNextActionRuntimeSource();

    BOOST_CHECK_EQUAL(
            runtimeSource.find( "AI_TOOL_CALL_RECORD previewGateFeedbackToolResult" ),
            std::string::npos );
    BOOST_CHECK_EQUAL(
            runtimeSource.find( "AI_TOOL_CALL_RECORD reviewSchemaFeedbackToolResult" ),
            std::string::npos );
    BOOST_CHECK_EQUAL(
            runtimeSource.find( "m_ToolName = wxS( \"preview_gate_feedback\" )" ),
            std::string::npos );
    BOOST_CHECK_EQUAL(
            runtimeSource.find( "m_ToolName = wxS( \"review_schema_feedback\" )" ),
            std::string::npos );
}


BOOST_AUTO_TEST_CASE( RuntimeCarriesMessageListAcrossActiveNextActionEvents )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"first_step\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"second_step\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE( runtime.Update( makeChangedViaTrigger() ).has_value() );

    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );
    const AI_PROVIDER_REQUEST& firstDecision = provider->m_Requests.at( 0 );
    const AI_PROVIDER_REQUEST& secondDecision = provider->m_Requests.at( 2 );

    BOOST_CHECK_EQUAL( firstDecision.m_ConversationId,
                       secondDecision.m_ConversationId );

    auto recentStepsBlock = std::find_if(
            secondDecision.m_ProviderInputBlocks.begin(),
            secondDecision.m_ProviderInputBlocks.end(),
            []( const AI_PROVIDER_INPUT_BLOCK& aBlock )
            {
                return aBlock.m_Id == wxS( "next_action.recent_steps" );
            } );

    BOOST_CHECK( recentStepsBlock == secondDecision.m_ProviderInputBlocks.end() );
    BOOST_REQUIRE_EQUAL( firstDecision.m_Context.m_Messages.size(), 1 );
    BOOST_CHECK_EQUAL( firstDecision.m_Context.m_Messages.front().m_Role, wxString( wxS( "user" ) ) );
    BOOST_CHECK( firstDecision.m_Context.m_Messages.front().m_Text.Contains( firstDecision.m_UserText ) );
    BOOST_CHECK( !firstDecision.m_Context.m_Messages.front().m_Text.Contains( wxS( "first_step" )) );
    BOOST_REQUIRE( !secondDecision.m_Context.m_Messages.empty() );

    const auto firstStepMessage = std::find_if(
            secondDecision.m_Context.m_Messages.begin(),
            secondDecision.m_Context.m_Messages.end(),
            []( const AI_MODEL_MESSAGE& aMessage )
            {
                return aMessage.m_Text.Contains( wxS( "first_step" ) );
            } );
    const auto firstReviewMessage = std::find_if(
            secondDecision.m_Context.m_Messages.begin(),
            secondDecision.m_Context.m_Messages.end(),
            []( const AI_MODEL_MESSAGE& aMessage )
            {
                return aMessage.m_Text.Contains( wxS( "acceptable" ) );
            } );
    const auto secondStepMessage = std::find_if(
            secondDecision.m_Context.m_Messages.begin(),
            secondDecision.m_Context.m_Messages.end(),
            []( const AI_MODEL_MESSAGE& aMessage )
            {
                return aMessage.m_Text.Contains( wxS( "second_step" ) );
            } );

    BOOST_CHECK( firstStepMessage != secondDecision.m_Context.m_Messages.end() );
    BOOST_CHECK( firstReviewMessage != secondDecision.m_Context.m_Messages.end() );
    BOOST_CHECK( secondStepMessage == secondDecision.m_Context.m_Messages.end() );
}


BOOST_AUTO_TEST_CASE( RuntimeUsesConfiguredOutputTokenLimitForNextActionEpisodes )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"budget_probe\"}" ) } );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };
    runtime.SetModelContextWindow( 300000 );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 1 );
    BOOST_CHECK_EQUAL( provider->m_Requests.front().m_ContextOutputTokenLimit,
                       240000 );
}


BOOST_AUTO_TEST_CASE( RestartingNextActionDoesNotReplaceAnotherBoardsEpisode )
{
    const wxString directory = uniqueNextActionSessionDirectory( wxS( "restart" ) );
    auto episode = [&]( const wxString& document )
    {
        AI_NEXT_ACTION_SESSION_STORE store( directory );
        auto provider = std::make_unique<SCRIPTED_NEXT_ACTION_PROVIDER>(
                std::deque<wxString>{ wxS( R"({"decision_kind":"wait"})" ) }, false );
        AI_NEXT_ACTION_RUNTIME runtime( std::move( provider ) );
        runtime.SetSessionStore( &store );
        AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
        trigger.m_ContextSnapshot.m_DocumentId = document;
        runtime.Update( trigger );
        BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
        return runtime.Steps().front().m_ConversationId;
    };
    const uint64_t first = episode( "first-board" );
    const uint64_t second = episode( "second-board" );
    BOOST_REQUIRE_NE( first, second );
    AI_NEXT_ACTION_SESSION_STORE store( directory );
    wxString error;
    BOOST_CHECK_EQUAL( store.LoadSession( first, error ).m_DocumentId, wxString( "first-board" ) );
    BOOST_CHECK_EQUAL( store.LoadSession( second, error ).m_DocumentId, wxString( "second-board" ) );
    wxFileName::Rmdir( directory, wxPATH_RMDIR_RECURSIVE );
}


BOOST_AUTO_TEST_CASE( RuntimeWritesNextActionSessionJsonPerActiveActionState )
{
    wxString directory = uniqueNextActionSessionDirectory( wxS( "active_state" ) );

    AI_NEXT_ACTION_SESSION_STORE store( directory );
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"placement_first\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"reason_code\":\"placement_second\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"routing\","
                   "\"reason_code\":\"routing_first\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    runtime.SetSessionStore( &store );

    AI_SUGGESTION_TRIGGER firstPlacement = makeViaTrigger();
    firstPlacement.m_ContextSnapshot.m_ProjectId = wxS( "project-session" );
    firstPlacement.m_ContextSnapshot.m_DocumentId = wxS( "board-session" );
    AI_SUGGESTION_TRIGGER secondPlacement = makeChangedViaTrigger();
    secondPlacement.m_ContextSnapshot.m_ProjectId = wxS( "project-session" );
    secondPlacement.m_ContextSnapshot.m_DocumentId = wxS( "board-session" );

    BOOST_REQUIRE( runtime.Update( firstPlacement ).has_value() );
    BOOST_REQUIRE( runtime.Update( secondPlacement ).has_value() );
    BOOST_REQUIRE_GE( runtime.Steps().size(), 2 );

    const uint64_t placementConversationId =
            runtime.Steps().at( 0 ).m_ConversationId;
    BOOST_CHECK_EQUAL( runtime.Steps().at( 1 ).m_ConversationId,
                       placementConversationId );
    BOOST_CHECK( wxFileExists( store.SessionPath( placementConversationId ) ) );

    wxFFile placementFile( store.SessionPath( placementConversationId ),
                           wxS( "rb" ) );
    BOOST_REQUIRE( placementFile.IsOpened() );
    wxString placementContent;
    BOOST_REQUIRE( placementFile.ReadAll( &placementContent, wxConvUTF8 ) );
    placementFile.Close();

    BOOST_CHECK( placementContent.Contains(
            wxS( "kisurf.ai.next_action_session" ) ) );
    nlohmann::json placementJson =
            nlohmann::json::parse( placementContent.ToStdString() );
    BOOST_CHECK_EQUAL( placementJson["session_type"].get<std::string>(),
                       std::string( "placement" ) );
    BOOST_CHECK( placementContent.Contains( wxS( "placement_first" ) ) );
    BOOST_CHECK( placementContent.Contains( wxS( "placement_second" ) ) );
    BOOST_CHECK_EQUAL( placementJson["step_count"].get<int>(), 2 );
    BOOST_REQUIRE( placementJson.contains( "messages" ) );
    BOOST_REQUIRE( placementJson["messages"].is_array() );
    BOOST_CHECK_EQUAL( placementJson["message_count"].get<size_t>(),
                       placementJson["messages"].size() );
    BOOST_CHECK_GT( placementJson["message_count"].get<size_t>(), 0 );

    wxString loadError;
    AI_NEXT_ACTION_SESSION_RECORD placementSession =
            store.LoadSession( placementConversationId, loadError );
    BOOST_CHECK( loadError.IsEmpty() );
    BOOST_CHECK_EQUAL( placementSession.m_ConversationId,
                       placementConversationId );
    BOOST_CHECK_EQUAL( placementSession.m_Messages.size(),
                       placementJson["messages"].size() );

    AI_SUGGESTION_TRIGGER routing = makeRoutingTrigger();
    routing.m_ContextSnapshot.m_ProjectId = wxS( "project-session" );
    routing.m_ContextSnapshot.m_DocumentId = wxS( "board-session" );

    BOOST_REQUIRE( runtime.Update( routing ).has_value() );
    BOOST_REQUIRE_GE( runtime.Steps().size(), 3 );

    const uint64_t routingConversationId =
            runtime.Steps().at( 2 ).m_ConversationId;
    BOOST_CHECK_NE( routingConversationId, placementConversationId );
    BOOST_CHECK( wxFileExists( store.SessionPath( routingConversationId ) ) );

    wxFFile routingFile( store.SessionPath( routingConversationId ),
                         wxS( "rb" ) );
    BOOST_REQUIRE( routingFile.IsOpened() );
    wxString routingContent;
    BOOST_REQUIRE( routingFile.ReadAll( &routingContent, wxConvUTF8 ) );
    routingFile.Close();

    nlohmann::json routingJson =
            nlohmann::json::parse( routingContent.ToStdString() );
    BOOST_CHECK_EQUAL( routingJson["session_type"].get<std::string>(),
                       std::string( "routing" ) );
    BOOST_CHECK( routingContent.Contains( wxS( "routing_first" ) ) );
    BOOST_CHECK( !routingContent.Contains( wxS( "placement_first" ) ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );
    const AI_PROVIDER_REQUEST& routingDecision = provider->m_Requests.at( 4 );
    BOOST_REQUIRE_EQUAL( routingDecision.m_Context.m_Messages.size(), 1 );
    BOOST_CHECK( routingDecision.m_Context.m_Messages.front().m_Text.Contains( routingDecision.m_UserText ) );
    BOOST_CHECK( !routingDecision.m_Context.m_Messages.front().m_Text.Contains( wxS( "placement_first" )) );

    wxFileName::Rmdir( directory, wxPATH_RMDIR_RECURSIVE );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPublishWhenNativeBudgetCountersExceedPolicy )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );
    SLOW_PREVIEW_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE         previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_GE( runtime.Attempts().front().m_BudgetCounters.m_WallTimeMs,
                    validationService.m_SleepMs );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"preview_gate_result\"" ) ) );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "budget_policy_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotFallbackToWorkStateCandidateAfterAbandon )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"model_waited_for_user\"}" ) } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().size(), 0 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK_EQUAL(
            static_cast<int>( runtime.Steps().front().m_Status ),
            static_cast<int>( AI_NEXT_ACTION_STEP_STATUS::Abandoned ) );
    BOOST_CHECK( !runtime.Steps().front().m_LlmDecisionJson.Contains(
            wxS( "work_state_candidate_fallback" ) ) );
}


BOOST_AUTO_TEST_CASE( EmptyAttemptCannotPublishWithoutAnExecutedEdit )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( R"({"decision_kind":"attempt"})" ), publishReview() },
            false );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_CallCount, 2 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const auto& attempt = runtime.Attempts().front();
    BOOST_CHECK( !attempt.m_CandidateMutationAttempted );
    BOOST_CHECK( nlohmann::json::parse( attempt.m_JournalJson.ToStdString() )["operations"].empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK_EQUAL(
            static_cast<int>( runtime.Steps().front().m_Status ),
            static_cast<int>( AI_NEXT_ACTION_STEP_STATUS::Abandoned ) );
    BOOST_CHECK( !runtime.Steps().front().m_LlmDecisionJson.Contains(
            wxS( "work_state_candidate" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesActiveViaPlacementWithSemanticAnchor )
{
    AI_SUGGESTION_TRIGGER trigger = makeActiveViaPlacementTrigger();
    std::optional<AI_SUGGESTION_RECORD> candidate =
            AiGenerateViaPlacementCandidate( trigger );
    BOOST_REQUIRE( candidate.has_value() );

    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( R"({"decision_kind":"attempt","selected_candidate_index":0,"opportunity_type":"placement"})" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( trigger );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"selected_tool\":\"placement.generate_via_pattern_candidates\"" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"net\":\"GND\"" ) ) );

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( suggestion->m_ArgumentsJson );

    BOOST_REQUIRE( operation.has_value() );
    BOOST_CHECK( operation->IsPlaceViaPreview() );
    BOOST_CHECK_EQUAL( operation->m_NetName, wxString( wxS( "GND" ) ) );
    BOOST_CHECK_EQUAL( operation->m_Position.x, 1600 );
    BOOST_CHECK_EQUAL( operation->m_Position.y, 820 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "pcb.create_via" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesDrawingZoneShapeCandidate )
{
    AI_SUGGESTION_TRIGGER trigger = makeDrawingZoneTrigger();
    std::optional<AI_SUGGESTION_RECORD> candidate =
            AiGenerateDrawingZoneCandidate( trigger );
    BOOST_REQUIRE( candidate.has_value() );

    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( R"({"decision_kind":"attempt","selected_candidate_index":0,"opportunity_type":"placement"})" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( trigger );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"selected_tool\":\"placement.generate_shape_candidates\"" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "pcb.create_shape" ) ) );

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( suggestion->m_ArgumentsJson );

    BOOST_REQUIRE( operation.has_value() );
    BOOST_CHECK( operation->IsCreateShapePreview() );
    BOOST_CHECK_EQUAL( operation->m_LayerName, wxString( wxS( "Dwgs.User" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "pcb.create_shape" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesDrawingZoneCopperZoneCandidate )
{
    AI_SUGGESTION_TRIGGER trigger = makeCopperZoneDrawingTrigger();
    std::optional<AI_SUGGESTION_RECORD> candidate =
            AiGenerateDrawingZoneCandidate( trigger );
    BOOST_REQUIRE( candidate.has_value() );

    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( R"({"decision_kind":"attempt","selected_candidate_index":0,"opportunity_type":"placement"})" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( trigger );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "\"selected_tool\":\"placement.generate_shape_candidates\"" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains(
            wxS( "pcb.create_zone" ) ) );

    std::optional<AI_SUGGESTION_OPERATION> operation =
            ParseAiSuggestionOperation( suggestion->m_ArgumentsJson );

    BOOST_REQUIRE( operation.has_value() );
    BOOST_CHECK( operation->IsCreateCopperZonePreview() );
    BOOST_CHECK_EQUAL( operation->m_NetName, wxString( wxS( "GND" ) ) );
    BOOST_CHECK_EQUAL( operation->m_LayerName, wxString( wxS( "F.Cu" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "pcb.create_zone" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRollbackRetryRecordsCheckpointRollback )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"try_next_candidate\"}" ) } );

    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 2 );
    BOOST_CHECK( runtime.Attempts().front().m_RollbackJson.Contains(
            wxS( "rollback.attempt" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_RollbackJson.Contains(
            wxS( "rolled_back" ) ) );
    BOOST_CHECK( runtime.Attempts().back().m_RollbackJson.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( RuntimeRollbackRetryContinuesBoundedInnerLoop )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"revise_candidate\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 3 );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 2 );
    BOOST_CHECK( runtime.Attempts().front().m_RollbackJson.Contains(
            wxS( "rollback.attempt" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_RollbackJson.Contains(
            wxS( "rolled_back" ) ) );
    BOOST_CHECK( runtime.Attempts().back().m_RollbackJson.IsEmpty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Steps().front().m_AttemptIds.size(), 2 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
}


BOOST_AUTO_TEST_CASE( RuntimeReviewTurnReceivesPriorAttemptFeedbackAfterRollbackRetry )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"rollback_retry\","
                   "\"reason_code\":\"revise_candidate\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.size(), 3 );

    const AI_PROVIDER_REQUEST& secondReviewRequest = provider->m_Requests[2];
    BOOST_CHECK( secondReviewRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_CHECK( secondReviewRequest.m_UserText.Contains(
            wxS( "\"previous_attempts\"" ) ) );
    BOOST_CHECK( secondReviewRequest.m_UserText.Contains(
            wxS( "\"rollback\"" ) ) );
    BOOST_CHECK( secondReviewRequest.m_UserText.Contains(
            wxS( "\"rollback_attempt\"" ) ) );
    BOOST_CHECK( !secondReviewRequest.m_UserText.Contains(
            wxS( "\"rollback.attempt\"" ) ) );
    BOOST_CHECK( secondReviewRequest.m_UserText.Contains(
            wxS( "\"previous_review_decision\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeReviewRetrySeesMergedScriptAttemptJournal )
{
    auto* provider = new SCRIPT_RETRY_REVIEW_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 2 );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    const AI_PROVIDER_REQUEST& retryReviewRequest = provider->m_Requests.back();
    BOOST_CHECK( retryReviewRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const auto retryBody = nlohmann::json::parse( retryReviewRequest.m_UserText.ToStdString() );
    const auto& previous = retryBody.at( "previous_review_decision" );
    BOOST_CHECK( previous.contains( "decision_kind" ) );
    BOOST_CHECK( !previous.contains( "provider_tool_results" ) && !previous.contains( "runtime_feedback" ) );
    BOOST_CHECK( retryReviewRequest.m_UserText.Contains(
            wxS( "\"previous_attempts\"" ) ) );
    BOOST_CHECK( retryReviewRequest.m_UserText.Contains(
            wxS( "\"session_journal\"" ) ) );
    BOOST_CHECK( retryReviewRequest.m_UserText.Contains(
            wxS( "\"script_via_1\"" ) ) );
    BOOST_CHECK( retryReviewRequest.m_UserText.Contains(
            wxS( "\"merged_from_tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( !retryReviewRequest.m_UserText.Contains(
            wxS( "\"merged_from_tool\":\"script_run_bounded_plan\"" ) ) );
    BOOST_CHECK( !retryReviewRequest.m_UserText.Contains(
            wxS( "\"merged_from_tool\":\"script.run_bounded_plan\"" ) ) );
    BOOST_CHECK( retryReviewRequest.m_UserText.Contains(
            wxS( "\"merged_from_tool_call_id\":\"call_script_plan\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBoardViewSeesScriptResultWithinSameReviewLoop )
{
    auto* provider = new SCRIPT_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 2 );

    const AI_TOOL_CALL_RECORD& renderResult =
            toolResults.at( 1 );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_after_script" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"tool\":\"kisurf_get_board_view\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );

    const AI_TOOL_CALL_RECORD& scriptResult = toolResults.at( 0 );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains( wxS( "\"script_via_1\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains( wxS( "\"merged_from_tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( scriptResult.m_ResultJson.Contains( wxS( "\"merged_from_tool_call_id\":\"call_script_plan\"" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_ToolRoundCount,
                       5 );

    nlohmann::json mergedJournal = nlohmann::json::parse(
            runtime.Attempts().front().m_JournalJson.ToStdString() );
    BOOST_REQUIRE( mergedJournal.contains( "merged_tool_batches" ) );
    BOOST_REQUIRE( mergedJournal["merged_tool_batches"].is_array() );
    BOOST_CHECK_EQUAL( mergedJournal["merged_tool_batches"].size(), 1 );

    size_t mergedScriptOperationCount = 0;

    for( const nlohmann::json& operation : mergedJournal["operations"] )
    {
        if( operation.is_object()
            && operation.value( "merged_from_tool_call_id", std::string() )
                       == "call_script_plan" )
        {
            ++mergedScriptOperationCount;
        }
    }

    BOOST_CHECK_EQUAL( mergedScriptOperationCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksScriptMutationPublishWithoutFreshValidation )
{
    auto* provider = new SCRIPT_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( provider->m_Requests.back() );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 2 );
    BOOST_CHECK_EQUAL( toolResults.at( 1 ).m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_freshness_failed" ) ) );
    BOOST_CHECK( runtime.Suggestions().empty() );
}


BOOST_AUTO_TEST_CASE( RuntimeFeedsPreviewGateFailureBackIntoReviewLoop )
{
    auto* provider =
            new SCRIPT_RENDER_PUBLISH_GATE_VALIDATE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    const auto review = nlohmann::json::parse( runtime.Steps().front().m_ReviewDecisionJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( suggestion.has_value(), review.value( "preview_gate_result", nlohmann::json{} ).dump() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( !runtime.Attempts().front().m_CandidateMutationAttempted );
    BOOST_REQUIRE_EQUAL( suggestion->m_EditObjects.size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_LlmDecisionToolResultsJson == wxS( "[]" ) );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 6 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );
    BOOST_CHECK( requestToolResultsAreRegisteredNextActionTools( publishRequest ) );

    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 0 ).m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 1 ).m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 2 ).m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK_EQUAL(
            publishRequest.m_ToolResults.at( 2 ).m_ToolCallId,
            wxString( wxS( "call_validate_after_gate_feedback" ) ) );

    const std::vector<nlohmann::json> feedbackFacts =
            nextActionRuntimeFeedbackFacts( publishRequest );
    BOOST_REQUIRE_EQUAL( feedbackFacts.size(), 1 );
    const nlohmann::json& gateFeedback = feedbackFacts.front();
    BOOST_CHECK_EQUAL( gateFeedback.value( "schema", std::string() ),
                       "kisurf.ai.next_action_runtime_feedback" );
    BOOST_CHECK_EQUAL( gateFeedback.value( "schema_version", 0 ), 1 );
    BOOST_CHECK_EQUAL( gateFeedback.value( "feedback_type", std::string() ),
                       "preview_gate" );
    BOOST_CHECK_EQUAL( gateFeedback.value( "status", std::string() ),
                       "preview_gate_rejected" );
    BOOST_CHECK( !gateFeedback.value( "publish_allowed", true ) );
    BOOST_CHECK( gateFeedback.contains( "preview_gate_result" ) );
    BOOST_CHECK( gateFeedback.contains( "publish_decision" ) );
    BOOST_CHECK( requestHasPreviewGateFeedbackReason(
            publishRequest, "validation_freshness_failed" ) );
    BOOST_CHECK( !providerMessagesContainToolName(
            publishRequest, "preview_gate_feedback" ) );
    BOOST_CHECK( !providerMessagesContainToolName(
            publishRequest, "review_schema_feedback" ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_CHECK_EQUAL( runtime.Suggestions().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeFeedsRecoverableValidationGateFailureBackIntoReviewLoop )
{
    auto* provider = new VALIDATION_GATE_RECOVERY_NEXT_ACTION_PROVIDER();

    FIRST_BLOCKING_THEN_PASSING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE                        previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 2 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( requestToolResultsAreRegisteredNextActionTools( publishRequest ) );

    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 0 ).m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK_EQUAL(
            publishRequest.m_ToolResults.at( 0 ).m_ToolCallId,
            wxString( wxS( "call_validate_after_validation_gate" ) ) );
    BOOST_CHECK( requestHasPreviewGateFeedbackReason(
            publishRequest, "validation_gate_failed" ) );
    BOOST_REQUIRE_EQUAL( nextActionRuntimeFeedbackFacts( publishRequest ).size(),
                         1 );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_CHECK_EQUAL( runtime.Suggestions().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeFeedsRecoverableRenderGateFailureBackIntoReviewLoop )
{
    auto* provider = new RENDER_GATE_RECOVERY_NEXT_ACTION_PROVIDER();

    PASSING_SESSION_VALIDATION_SERVICE                 validationService;
    FIRST_FAILING_THEN_PASSING_SESSION_PREVIEW_SERVICE previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );
    BOOST_CHECK_EQUAL( previewService.m_RenderCount, 2 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( requestToolResultsAreRegisteredNextActionTools( publishRequest ) );

    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 0 ).m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK_EQUAL(
            publishRequest.m_ToolResults.at( 0 ).m_ToolCallId,
            wxString( wxS( "call_render_after_render_gate" ) ) );
    BOOST_CHECK( requestHasPreviewGateFeedbackReason(
            publishRequest, "render_gate_failed" ) );
    BOOST_REQUIRE_EQUAL( nextActionRuntimeFeedbackFacts( publishRequest ).size(),
                         1 );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_CHECK_EQUAL( runtime.Suggestions().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeFeedsSequentialPreviewGateFailuresBackIntoReviewLoop )
{
    auto* provider =
            new SCRIPT_PUBLISH_GATE_RENDER_VALIDATE_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 7 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );
    BOOST_CHECK( requestToolResultsAreRegisteredNextActionTools( publishRequest ) );

    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 0 ).m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 1 ).m_ToolName, wxString( wxS( "kisurf_get_board_view" ) ) );
    BOOST_CHECK_EQUAL(
            publishRequest.m_ToolResults.at( 1 ).m_ToolCallId,
            wxString( wxS( "call_render_after_gate_feedback" ) ) );
    BOOST_CHECK_EQUAL( publishRequest.m_ToolResults.at( 2 ).m_ToolName,
                       wxString( wxS( "validate_hidden_attempt" ) ) );
    BOOST_CHECK_EQUAL(
            publishRequest.m_ToolResults.at( 2 ).m_ToolCallId,
            wxString( wxS( "call_validate_after_gate_feedback" ) ) );
    const std::vector<nlohmann::json> feedbackFacts =
            nextActionRuntimeFeedbackFacts( publishRequest );
    BOOST_REQUIRE_EQUAL( feedbackFacts.size(), 2 );
    BOOST_CHECK_EQUAL( feedbackFacts.at( 0 ).value(
                               "feedback_type", std::string() ),
                       "preview_gate" );
    BOOST_CHECK_EQUAL( feedbackFacts.at( 1 ).value(
                               "feedback_type", std::string() ),
                       "preview_gate" );
    BOOST_CHECK( requestHasPreviewGateFeedbackReason(
            publishRequest, "validation_freshness_failed" ) );

    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
    BOOST_CHECK_EQUAL( runtime.Suggestions().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":true" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeEditToolWritesActiveFrameAndFeedsRender )
{
    auto* provider = new EDIT_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_CHECK( publishRequest.m_RequestKind
                 == AI_PROVIDER_REQUEST_KIND::NextActionReview );
    const std::vector<AI_TOOL_CALL_RECORD> toolResults =
            toolResultsWithoutPreviewGateFeedback( publishRequest );
    BOOST_REQUIRE_EQUAL( toolResults.size(), 2 );

    const AI_TOOL_CALL_RECORD& editResult =
            toolResults.at( 0 );
    BOOST_CHECK_EQUAL( editResult.m_ToolCallId,
                       wxString( wxS( "call_edit_plan" ) ) );
    BOOST_CHECK_EQUAL( editResult.m_ToolName,
                       wxString( wxS( "kisurf_run_script" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"active_attempt_frame\":true" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"direct_publish\":false" ) ) );
    BOOST_CHECK( editResult.m_ResultJson.Contains(
            wxS( "\"publish_allowed\":false" ) ) );

    const AI_TOOL_CALL_RECORD& renderResult =
            toolResults.at( 1 );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"tool\":\"kisurf_get_board_view\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const wxString& journal = runtime.Attempts().front().m_JournalJson;
    BOOST_CHECK( journal.Contains( wxS( "\"edit_via_1\"" ) ) );
    BOOST_CHECK( journal.Contains(
            wxS( "\"merged_from_tool\":\"kisurf_run_script\"" ) ) );
    BOOST_CHECK( journal.Contains(
            wxS( "\"merged_from_tool_call_id\":\"call_edit_plan\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeValidateToolRefreshesAttemptSessionAfterScriptInSameReviewLoop )
{
    auto* provider = new SCRIPT_THEN_VALIDATE_NEXT_ACTION_PROVIDER();

    TRACKING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE     previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 4 );

    BOOST_REQUIRE_EQUAL( validationService.m_LiveItemCounts.size(), 2 );
    BOOST_CHECK_EQUAL( validationService.m_LiveItemCounts.front(), 1 );
    BOOST_CHECK_EQUAL( validationService.m_LiveItemCounts.back(), 2 );
    BOOST_REQUIRE_EQUAL( validationService.m_BoardIds.size(), 2 );
    BOOST_CHECK_EQUAL( validationService.m_BoardIds.front(),
                       "next-action-hidden" );
    BOOST_CHECK_EQUAL( validationService.m_BoardIds.back(),
                       "next-action-hidden" );
    BOOST_REQUIRE_EQUAL( validationService.m_CheckpointCounts.size(), 2 );
    BOOST_CHECK_EQUAL( validationService.m_CheckpointCounts.front(), 1 );
    BOOST_CHECK_GE( validationService.m_CheckpointCounts.back(), 2 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );
    const AI_TOOL_CALL_RECORD& validationResult =
            publishRequest.m_ToolResults.at( 1 );
    const AI_TOOL_CALL_RECORD& renderResult =
            publishRequest.m_ToolResults.at( 2 );

    BOOST_CHECK_EQUAL( validationResult.m_ToolCallId,
                       wxString( wxS( "call_validate_after_script" ) ) );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"tool\":\"validate.hidden_attempt\"" ) ) );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"shadow_live_item_count\":2" ) ) );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"attempt_session_journal\"" ) ) );
    BOOST_CHECK_EQUAL( renderResult.m_ToolCallId,
                       wxString( wxS( "call_render_after_script" ) ) );
    BOOST_CHECK( renderResult.m_Visual.HasPixels() );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"tool\":\"kisurf_get_board_view\"" ) ) );
    BOOST_CHECK( renderResult.m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_MutationCount,
                       2 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_CreatedObjectCount,
                       2 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_TouchedObjectCount,
                       2 );
}


BOOST_AUTO_TEST_CASE( RuntimeValidateToolPassesRequestedValidationArgs )
{
    auto* provider = new TOOL_CALLING_NEXT_ACTION_PROVIDER(
            wxS( "{\"level\":\"full_drc\",\"scope\":\"affected_area\"}" ) );

    TRACKING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE     previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( validationService.m_ValidationArgs.size(), 2 );

    nlohmann::json toolValidationArgs = nlohmann::json::parse(
            validationService.m_ValidationArgs.back() );

    BOOST_CHECK_EQUAL( toolValidationArgs["level"].get<std::string>(),
                       "full_drc" );
    BOOST_CHECK_EQUAL( toolValidationArgs["scope"].get<std::string>(),
                       "affected_area" );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( publishRequest.m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"validation_args\"" ) ) );
    BOOST_CHECK( publishRequest.m_ToolResults.front().m_ResultJson.Contains(
            wxS( "\"full_drc\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBoardViewToolCapturesCurrentViewportWithoutControlArgs )
{
    auto* provider = new RENDER_TOOL_NEXT_ACTION_PROVIDER( wxS( "{}" ) );

    PASSING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE    previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( previewService.m_RenderArgs.size(), 2 );

    nlohmann::json toolRenderArgs =
            nlohmann::json::parse( previewService.m_RenderArgs.back() );

    BOOST_CHECK( toolRenderArgs.empty() );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 1 );
    BOOST_CHECK( publishRequest.m_ToolResults.front().m_ResultJson.Contains( wxS( "\"render_valid\":true" ) ) );
    BOOST_CHECK( publishRequest.m_ToolResults.front().m_Visual.HasPixels() );
}


BOOST_AUTO_TEST_CASE( RuntimeRollbackToolRestoresAttemptJournalBeforeValidationInSameReviewLoop )
{
    auto* provider = new SCRIPT_ROLLBACK_VALIDATE_NEXT_ACTION_PROVIDER();

    TRACKING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE     previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 5 );

    BOOST_REQUIRE_EQUAL( validationService.m_LiveItemCounts.size(), 2 );
    BOOST_CHECK_EQUAL( validationService.m_LiveItemCounts.front(), 1 );
    BOOST_CHECK_EQUAL( validationService.m_LiveItemCounts.back(), 1 );

    const AI_PROVIDER_REQUEST& publishRequest = provider->m_Requests.back();
    BOOST_REQUIRE_EQUAL( publishRequest.m_ToolResults.size(), 3 );

    const AI_TOOL_CALL_RECORD& rollbackResult =
            publishRequest.m_ToolResults.at( 1 );
    BOOST_CHECK_EQUAL( rollbackResult.m_ToolCallId,
                       wxString( wxS( "call_rollback_script" ) ) );
    BOOST_CHECK( rollbackResult.m_ResultJson.Contains(
            wxS( "\"tool\":\"rollback.attempt\"" ) ) );
    BOOST_CHECK( rollbackResult.m_ResultJson.Contains(
            wxS( "\"status\":\"rolled_back\"" ) ) );
    BOOST_CHECK( rollbackResult.m_ResultJson.Contains(
            wxS( "\"rolled_back_tool_call_id\":\"call_script_plan\"" ) ) );

    const AI_TOOL_CALL_RECORD& validationResult =
            publishRequest.m_ToolResults.at( 2 );
    BOOST_CHECK_EQUAL( validationResult.m_ToolCallId,
                       wxString( wxS( "call_validate_after_rollback" ) ) );
    BOOST_CHECK( validationResult.m_ResultJson.Contains(
            wxS( "\"shadow_live_item_count\":1" ) ) );
    BOOST_CHECK( !validationResult.m_ResultJson.Contains(
            wxS( "script_via_1" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_MutationCount,
                       1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_CreatedObjectCount,
                       1 );
    BOOST_CHECK_EQUAL( runtime.Attempts().front().m_BudgetCounters.m_TouchedObjectCount,
                       1 );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "script_via_1" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInvalidJsonRollbackToolWithoutRollingBack )
{
    auto* provider = new INVALID_ROLLBACK_AFTER_SCRIPT_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.back().m_ToolResults.size(), 2 );

    const AI_TOOL_CALL_RECORD& rollbackResult =
            provider->m_Requests.back().m_ToolResults.at( 1 );
    BOOST_CHECK_EQUAL( rollbackResult.m_ToolCallId,
                       wxString( wxS( "call_invalid_rollback" ) ) );
    BOOST_CHECK_EQUAL( rollbackResult.m_ToolName,
                       wxString( wxS( "rollback_attempt" ) ) );
    BOOST_CHECK( !rollbackResult.m_Allowed );
    BOOST_CHECK( !rollbackResult.m_Executed );
    BOOST_CHECK_EQUAL( rollbackResult.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( rollbackResult.m_ResultJson.Contains(
            wxS( "\"status\":\"invalid\"" ) ) );

    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "invalid_rollback_via" ) ) );
    BOOST_CHECK_GE( runtime.Attempts().front().m_BudgetCounters.m_MutationCount,
                    1 );
    BOOST_CHECK_GE( runtime.Attempts().front().m_BudgetCounters.m_TouchedObjectCount,
                    1 );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInvalidJsonScriptPlanBeforeHiddenMutation )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "ops_apply_bounded_plan" ), wxS( "{" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "ops_apply_bounded_plan" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "unknown_tool" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"ops_apply_bounded_plan\"" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Contains(
            wxS( "\"script_step_id\"" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "merged_tool_batches" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsScriptPlanDirectPublishBeforeHiddenMutation )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "ops_apply_bounded_plan" ),
            wxS( "{\"plan\":{\"operations\":[{\"kind\":\"pcb.create_via\","
                 "\"direct_publish\":true,"
                 "\"arguments\":{\"position\":{\"x\":1000,\"y\":2000},"
                 "\"net\":\"GND\",\"diameter\":600,\"drill\":300,"
                 "\"layer_pair\":{\"top\":\"F.Cu\",\"bottom\":\"B.Cu\"},"
                 "\"alias\":\"forbidden_publish_via\"}}]},\"max_steps\":1}" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "ops_apply_bounded_plan" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "unknown_tool" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"tool\":\"ops_apply_bounded_plan\"" ) ) );
    BOOST_CHECK( !result.m_ResultJson.Contains(
            wxS( "\"script_step_id\"" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "forbidden_publish_via" ) ) );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "merged_tool_batches" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsInvalidJsonShadowApplyCandidateBeforeMutation )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "shadow_apply_candidate" ), wxS( "{" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "shadow_apply_candidate" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_arguments" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "JSON object" ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"status\":\"invalid\"" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( !runtime.Attempts().front().m_JournalJson.Contains(
            wxS( "\"tool\":\"shadow.apply_candidate\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsLegacyCandidateToolBeforeArgumentParsing )
{
    auto* provider = new INVALID_REVIEW_TOOL_ARGUMENT_NEXT_ACTION_PROVIDER(
            wxS( "routing_generate_parallel_segment_candidates" ), wxS( "{" ) );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeRoutingTrigger() );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_REQUIRE_GE( provider->m_Requests.size(), 3 );
    BOOST_REQUIRE_EQUAL( provider->m_Requests.at( 2 ).m_ToolResults.size(), 1 );

    const AI_TOOL_CALL_RECORD& result =
            provider->m_Requests.at( 2 ).m_ToolResults.front();
    BOOST_CHECK_EQUAL( result.m_ToolName,
                       wxString( wxS( "routing_generate_parallel_segment_candidates" ) ) );
    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "unknown_tool" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "Tool is not registered." ) ) );
    BOOST_CHECK( result.m_ResultJson.Contains(
            wxS( "\"error_code\":\"unknown_tool\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPublishWithoutReviewApproval )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"abandon\","
                   "\"reason_code\":\"low_confidence\"}" ) } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPublishWhenReviewOmitsGateBasis )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              wxS( "{\"decision_kind\":\"publish\","
                   "\"reason_code\":\"missing_objective_basis\"}" ) } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"preview_gate_result\"" ) ) );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "review_basis_failed" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPublishWithoutNativeRenderAndValidationFacts )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ) };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK(
            runtime.Attempts().front().m_RenderOutputsJson.Contains( wxS( "\"tool\":\"runtime.render_attempt\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"tool\":\"validate.hidden_attempt\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPublishWhenValidationIssueMarksBlocking )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    BLOCKING_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE          previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_gate_failed" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"kind\":\"geometry_overlap\"" ) ) );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPublishWhenValidationRuleLoadBlocksPublish )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    RULE_LOAD_BLOCKING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE              previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_gate_failed" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"rule_load\"" ) ) );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPublishWhenDerivedValidationStateIsStale )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    STALE_DERIVED_STATE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE               previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "validation_gate_failed" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"connectivity\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"stale\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"refill\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_ValidationFactsJson.Contains(
            wxS( "\"required\"" ) ) );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationFactsExposeIssueGeometryForReview )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    GEOMETRY_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE          previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "issue_geometry_facts" ) );
    BOOST_REQUIRE( facts["issue_geometry_facts"].is_array() );
    BOOST_REQUIRE_EQUAL( facts["issue_geometry_facts"].size(), 1 );
    BOOST_CHECK_EQUAL(
            facts["issue_geometry_facts"].at( 0 )["kind"].get<std::string>(),
            "clearance" );
    BOOST_CHECK_EQUAL(
            facts["issue_geometry_facts"].at( 0 )["severity"].get<std::string>(),
            "warning" );
    BOOST_CHECK_EQUAL(
            facts["issue_geometry_facts"].at( 0 )["geometry"]["bbox"]["w"]
                    .get<int>(),
            30 );
    BOOST_CHECK_EQUAL(
            facts["issue_geometry_facts"].at( 0 )["geometry"]["layer"]
                    .get<std::string>(),
            "F.Cu" );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationIssueGeometryCreatesVisualCropArtifact )
{
    wxString path = uniqueNextActionArtifactManifestPath(
            wxS( "validation_issue_crop" ) );

    auto* provider = new TOOL_CALLING_NEXT_ACTION_PROVIDER();
    PIXEL_BOUNDS_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE              previewService;
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    runtime.SetArtifactStore( &artifactStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );
    trigger.m_ContextSnapshot.m_Visual = makeValidationIssueSourceVisualSnapshot();

    BOOST_REQUIRE( runtime.Update( trigger ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "issue_visual_artifacts" ) );
    BOOST_REQUIRE( facts["issue_visual_artifacts"].is_array() );
    BOOST_REQUIRE_EQUAL( facts["issue_visual_artifacts"].size(), 1 );

    const nlohmann::json& cropRef = facts["issue_visual_artifacts"].at( 0 );
    BOOST_CHECK_EQUAL( cropRef["kind"].get<std::string>(),
                       "visual_observation" );
    BOOST_CHECK_EQUAL( cropRef["frame_kind"].get<std::string>(),
                       "issue_crop" );
    BOOST_CHECK_EQUAL( cropRef["source_issue"]["kind"].get<std::string>(),
                       "clearance" );

    wxString cropUri = wxString::FromUTF8(
            cropRef["uri"].get<std::string>().c_str() );

    wxString error;
    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( cropUri, archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "issue_crop" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "Clearance violation" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "frame-validation-source" ) ) );

    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "visual_observation" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    for( const AI_ARTIFACT_RECORD& artifact : artifacts )
    {
        if( wxFileExists( artifact.m_BlobPath ) )
            wxRemoveFile( artifact.m_BlobPath );
    }

    wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationWorldBoundsIssueCreatesVisualCropArtifact )
{
    wxString path = uniqueNextActionArtifactManifestPath(
            wxS( "validation_world_issue_crop" ) );

    auto* provider = new TOOL_CALLING_NEXT_ACTION_PROVIDER();
    WORLD_BOUNDS_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE              previewService;
    AI_ARTIFACT_STORE artifactStore( path );
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    runtime.SetArtifactStore( &artifactStore );

    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    trigger.m_ContextSnapshot.m_ProjectId = wxS( "project-a" );
    trigger.m_ContextSnapshot.m_DocumentId = wxS( "board-1" );
    wxImage canvas( 224, 176 );
    canvas.SetRGB( wxRect( 0, 0, 224, 176 ), 245, 245, 245 );
    canvas.SetRGB( wxRect( 70, 44, 16, 12 ), 220, 48, 48 );
    AI_VISUAL_CONTEXT_FRAME_REQUEST frame;
    frame.m_FrameId = wxS( "test-roi" );
    frame.m_FrameKind = wxS( "roi_raw" );
    frame.m_PixelBounds = { 40, 24, 200, 152 };
    frame.m_PixelWorldTransform = { 600, 1760, 10, 0, 0, 10 };
    trigger.m_ContextSnapshot.m_Visual =
            BuildAiVisualContextFrameFromImage( canvas, frame, { 80 } ).m_Snapshot;

    BOOST_REQUIRE( runtime.Update( trigger ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "issue_visual_artifacts" ) );
    BOOST_REQUIRE( facts["issue_visual_artifacts"].is_array() );
    BOOST_REQUIRE_EQUAL( facts["issue_visual_artifacts"].size(), 1 );

    const nlohmann::json& cropRef = facts["issue_visual_artifacts"].at( 0 );
    BOOST_CHECK_EQUAL( cropRef["frame_kind"].get<std::string>(),
                       "issue_crop" );
    BOOST_CHECK_EQUAL( cropRef["pixel_bounds"]["left"].get<double>(), 15.0 );
    BOOST_CHECK_EQUAL( cropRef["pixel_bounds"]["top"].get<double>(), 10.0 );
    BOOST_CHECK_EQUAL( cropRef["pixel_bounds"]["right"].get<double>(), 23.0 );
    BOOST_CHECK_EQUAL( cropRef["pixel_bounds"]["bottom"].get<double>(), 16.0 );

    wxString cropUri = wxString::FromUTF8(
            cropRef["uri"].get<std::string>().c_str() );

    wxString error;
    wxString archivedPayload;
    BOOST_REQUIRE( artifactStore.ReadPayload( cropUri, archivedPayload, error ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "issue_crop" ) ) );
    BOOST_CHECK( archivedPayload.Contains( wxS( "Clearance violation" ) ) );

    const auto archive = nlohmann::json::parse( archivedPayload.ToStdString() );
    const auto uri = wxString::FromUTF8( archive.at( "snapshot" ).at( "data_uri" ).get<std::string>() );
    const auto bytes = wxBase64Decode( uri.AfterFirst( ',' ) );
    BOOST_REQUIRE_GT( bytes.GetDataLen(), 0U );
    wxMemoryInputStream stream( bytes.GetData(), bytes.GetDataLen() );
    wxImage crop( stream, wxBITMAP_TYPE_PNG );
    BOOST_REQUIRE( crop.IsOk() );
    BOOST_REQUIRE_EQUAL( crop.GetWidth(), 47 );
    BOOST_REQUIRE_EQUAL( crop.GetHeight(), 40 );
    BOOST_CHECK_EQUAL( int( crop.GetRed( 19, 13 ) ), 220 );
    BOOST_CHECK_EQUAL( int( crop.GetGreen( 19, 13 ) ), 48 );
    BOOST_CHECK_EQUAL( int( crop.GetGreen( 2, 2 ) ), 245 );

    AI_ARTIFACT_QUERY query;
    query.m_Kind = wxS( "visual_observation" );
    std::vector<AI_ARTIFACT_RECORD> artifacts =
            artifactStore.Query( query, error );

    for( const AI_ARTIFACT_RECORD& artifact : artifacts )
    {
        if( wxFileExists( artifact.m_BlobPath ) )
            wxRemoveFile( artifact.m_BlobPath );
    }

    wxRemoveFile( path );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationFactsExposeNativeDrcItemBboxesForReview )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    ITEM_BBOX_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE           previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "issue_geometry_facts" ) );
    BOOST_REQUIRE( facts["issue_geometry_facts"].is_array() );
    BOOST_REQUIRE_EQUAL( facts["issue_geometry_facts"].size(), 1 );

    const nlohmann::json& issueFact = facts["issue_geometry_facts"].at( 0 );
    BOOST_CHECK_EQUAL( issueFact["kind"].get<std::string>(), "clearance" );
    BOOST_CHECK_EQUAL( issueFact["severity"].get<std::string>(), "warning" );
    BOOST_REQUIRE( issueFact.contains( "main_item_bbox" ) );
    BOOST_CHECK_EQUAL( issueFact["main_item_bbox"]["width"].get<int>(), 30 );
    BOOST_REQUIRE( issueFact.contains( "aux_item_bbox" ) );
    BOOST_CHECK_EQUAL( issueFact["aux_item_bbox"]["height"].get<int>(), 80 );
    BOOST_REQUIRE( issueFact.contains( "main_aux_bbox_relation" ) );
    const nlohmann::json& relation = issueFact["main_aux_bbox_relation"];
    BOOST_CHECK_CLOSE( relation["center_delta"]["x"].get<double>(), 60.0,
                       0.001 );
    BOOST_CHECK_CLOSE( relation["center_delta"]["y"].get<double>(), 60.0,
                       0.001 );
    BOOST_CHECK_EQUAL( relation["spacing"]["x"].get<int>(), 10 );
    BOOST_CHECK_EQUAL( relation["spacing"]["y"].get<int>(), 0 );
    BOOST_CHECK( !relation["overlap"]["intersects"].get<bool>() );
    BOOST_REQUIRE( issueFact.contains( "suggested_fix_facts" ) );
    BOOST_REQUIRE_EQUAL( issueFact["suggested_fix_facts"].size(), 1 );
    const nlohmann::json& fixFact = issueFact["suggested_fix_facts"].at( 0 );
    BOOST_CHECK_EQUAL( fixFact["kind"].get<std::string>(),
                       "bbox_clearance_review_hint" );
    BOOST_CHECK_EQUAL( fixFact["source"].get<std::string>(),
                       "main_aux_bbox_relation" );
    BOOST_CHECK_EQUAL( fixFact["preferred_axis"].get<std::string>(), "y" );
    BOOST_CHECK_EQUAL( fixFact["current_spacing"]["x"].get<int>(), 10 );
    BOOST_CHECK_EQUAL( fixFact["current_spacing"]["y"].get<int>(), 0 );
    BOOST_CHECK( !fixFact["overlap"]["intersects"].get<bool>() );
    BOOST_CHECK( fixFact["requires_rule_clearance_context"].get<bool>() );
    BOOST_CHECK_EQUAL( issueFact["layer_name"].get<std::string>(), "F.Cu" );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationFactsExposeNativeDrcIssuePositionForReview )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    POSITION_ISSUE_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE          previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "issue_geometry_facts" ) );
    BOOST_REQUIRE( facts["issue_geometry_facts"].is_array() );
    BOOST_REQUIRE_EQUAL( facts["issue_geometry_facts"].size(), 1 );

    const nlohmann::json& issueFact = facts["issue_geometry_facts"].at( 0 );
    BOOST_CHECK_EQUAL( issueFact["source"].get<std::string>(),
                       "pcbnew.drc_engine" );
    BOOST_CHECK_EQUAL( issueFact["key"].get<std::string>(), "clearance" );
    BOOST_CHECK_EQUAL( issueFact["title"].get<std::string>(),
                       "Clearance violation" );
    BOOST_REQUIRE( issueFact.contains( "position" ) );
    BOOST_CHECK_EQUAL( issueFact["position"]["x"].get<int>(), 123 );
    BOOST_CHECK_EQUAL( issueFact["position"]["y"].get<int>(), 456 );
    BOOST_CHECK_EQUAL( issueFact["layer_name"].get<std::string>(), "F.Cu" );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeValidationFactsExposeReviewSummary )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    SUMMARY_FACTS_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE         previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };

    BOOST_REQUIRE( runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );

    nlohmann::json facts = nlohmann::json::parse(
            runtime.Attempts().front().m_ValidationFactsJson.ToStdString() );

    BOOST_REQUIRE( facts.contains( "validation_summary" ) );
    BOOST_CHECK_EQUAL(
            facts["validation_summary"]["backend"].get<std::string>(),
            "native_drc" );
    BOOST_CHECK_EQUAL(
            facts["validation_summary"]["grade"].get<std::string>(),
            "preview" );
    BOOST_CHECK_EQUAL(
            facts["validation_summary"]["exactness"].get<std::string>(),
            "preview_state" );
    BOOST_CHECK_EQUAL(
            facts["validation_summary"]["connectivity"]["status"]
                    .get<std::string>(),
            "current" );
    BOOST_CHECK_EQUAL(
            facts["validation_summary"]["refill"]["status"].get<std::string>(),
            "not_required" );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPublishWhenDecisionOpportunityMismatchesWorkState )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"routing\","
                   "\"reason_code\":\"wrong_context\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"selected_tool\":\"placement.generate_via_pattern_candidates\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksPlacementPublishWhenDecisionNetMismatchesCandidate )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\","
                   "\"target_net\":\"VCC\","
                   "\"reason_code\":\"wrong_net\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_Candidate.m_ArgumentsJson.Contains(
            wxS( "\"net\":\"GND\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksRoutingPublishWhenDecisionLayerMismatchesCandidate )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"routing\","
                   "\"target_net\":\"GND\","
                   "\"target_layer\":\"B.Cu\","
                   "\"reason_code\":\"wrong_layer\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeRoutingTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_Candidate.m_ArgumentsJson.Contains(
            wxS( "\"layer\":\"F.Cu\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksSurfacePublishWhenDecisionTargetScopeMismatchesCandidate )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"structured_surface\","
                   "\"target_scope\":{\"kind\":\"column\","
                   "\"panel_id\":\"board_setup.clearance\","
                   "\"table_id\":\"clearance.rules\","
                   "\"column\":\"clearance\"},"
                   "\"reason_code\":\"wrong_surface_column\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makePanelFillTriggerWithTargetScope() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 2 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Attempts().front().m_ProvenanceJson.Contains(
            wxS( "\"selected_tool\":\"surface.generate_fill_candidates\"" ) ) );
    BOOST_CHECK( runtime.Attempts().front().m_Candidate.m_ArgumentsJson.Contains(
            wxS( "\"column_id\":\"class\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeBlocksSurfacePatchPublishWhenRenderedTargetScopeMismatchesDecision )
{
    auto* provider =
            new SURFACE_PATCH_WRONG_COLUMN_THEN_RENDER_NEXT_ACTION_PROVIDER();

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makePanelFillTriggerWithTargetScope() ).has_value() );
    BOOST_REQUIRE_GE( provider->m_CallCount, 4 );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "surface_patch_target_scope_failed" ) ) );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"surface_patch_previews\"" ) ) );
    BOOST_CHECK( runtime.Steps().front().m_ReviewDecisionJson.Contains(
            wxS( "\"column_id\":\"clearance\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeWaitDecisionDoesNotRunAttemptOrReview )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"wait\","
                   "\"reason_code\":\"user_busy\"}" ) } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    BOOST_CHECK( !runtime.Update( makeViaTrigger() ).has_value() );
    BOOST_CHECK_EQUAL( provider->m_CallCount, 1 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_AttemptIds.empty() );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
}


BOOST_AUTO_TEST_CASE( RuntimeExpiresPublishedPreviewWhenContextChanges )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( suggestion.has_value() );

    AI_CONTEXT_VERSION current = suggestion->m_ContextVersion;
    current.m_DocumentRevision = 99;

    BOOST_CHECK_EQUAL( runtime.ExpireStale( current ), 1 );

    std::optional<AI_SUGGESTION_RECORD> stored = runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
}


BOOST_AUTO_TEST_CASE( RuntimeExpiresPublishedPreviewWhenDependencyFingerprintChanges )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    AI_SUGGESTION_TRIGGER trigger = makeViewportBoundViaTrigger();

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );
    BOOST_REQUIRE( suggestion.has_value() );

    AI_SUGGESTION_TRIGGER driftedTrigger = makeViewportDriftedViaTrigger();
    AI_NEXT_ACTION_CONTEXT_VERSION drifted =
            AiNextActionContextVersionFromSnapshot( driftedTrigger.m_ContextSnapshot,
                                                    trigger.m_Activity.m_Sequence );

    BOOST_CHECK_EQUAL( runtime.ExpireStale( drifted ), 1 );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( !runtime.CanAccept( suggestion->m_Id ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotPublishWhenPublishTimeContextDrifted )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    AI_NEXT_ACTION_CONTEXT_VERSION drifted = makeDependencyContext( trigger );
    drifted.m_ActivitySequence += 1;
    runtime.SetCurrentContextSampler(
            [drifted]()
            {
                return drifted;
            } );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_CHECK( !suggestion.has_value() );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Abandoned );
}


BOOST_AUTO_TEST_CASE( RuntimePublishesWhenPublishTimeContextStillMatches )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();
    AI_NEXT_ACTION_CONTEXT_VERSION current = makeDependencyContext( trigger );
    runtime.SetCurrentContextSampler(
            [current]()
            {
                return current;
            } );

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK( runtime.CanAccept( suggestion->m_Id ) );
    BOOST_REQUIRE_EQUAL( runtime.Steps().size(), 1 );
    BOOST_CHECK( runtime.Steps().front().m_Status
                 == AI_NEXT_ACTION_STEP_STATUS::Published );
}


BOOST_AUTO_TEST_CASE( ReviewedSurfaceCannotPublishAfterAnotherCellTakesFocus )
{
    class REVIEW_PROVIDER : public SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER
    {
    public:
        AI_PROVIDER_RESPONSE Respond( const AI_PROVIDER_REQUEST& aRequest ) override
        {
            auto response = SURFACE_PATCH_THEN_RENDER_NEXT_ACTION_PROVIDER::Respond( aRequest );
            if( response.m_Body == publishReview() )
                reviewed = true;
            return response;
        }

        bool reviewed = false;
    };

    for( bool changeCell : { false, true } )
    {
        auto* provider = new REVIEW_PROVIDER;
        PUBLISH_READY_NEXT_ACTION_SERVICES services;
        AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                        &services.m_Validation, &services.m_Preview };
        attachDefaultNextActionScriptWorker( runtime );
        auto trigger = makePanelFillTriggerWithTargetScope();
        runtime.SetCurrentContextSampler( [&]()
        {
            auto snapshot = trigger.m_ContextSnapshot;
            if( changeCell && provider->reviewed )
                snapshot.m_PanelStates.front().m_FocusedControlId = "clearance.rules.row.power.class";

            return AiNextActionContextVersionFromSnapshot( snapshot, trigger.m_Activity.m_Sequence );
        } );

        auto published = runtime.Update( trigger );
        BOOST_REQUIRE( provider->reviewed );
        BOOST_CHECK_EQUAL( published.has_value(), !changeCell );
        BOOST_CHECK_EQUAL( runtime.Suggestions().empty(), changeCell );
    }
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsAcceptWhenCurrentContextDrifted )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( suggestion.has_value() );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );
    AI_CONTEXT_VERSION     drifted = suggestion->m_ContextVersion;
    drifted.m_DocumentRevision += 1;

    BOOST_CHECK( !runtime.Accept( suggestion->m_Id, edit, drifted ) );
    BOOST_CHECK( editAdapter.m_AppliedObjects.empty() );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_gate_result\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"gate\":\"accept\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"context_drift\"" ) ) );

    std::vector<AI_NEXT_ACTION_REPLAY_TRACE_RECORD> traces =
            runtime.ReplayTraceRecords();

    BOOST_REQUIRE_EQUAL( traces.size(), 1 );

    nlohmann::json trace =
            nlohmann::json::parse( traces.front().m_ReplayJson.ToStdString() );

    BOOST_REQUIRE( trace["publish_decision"].contains( "accept_gate_result" ) );
    BOOST_CHECK(
            !trace["publish_decision"]["accept_gate_result"]["allowed"].get<bool>() );
    BOOST_REQUIRE(
            trace["publish_decision"]["accept_gate_result"]["reasons"].is_array() );
    BOOST_CHECK_EQUAL(
            trace["publish_decision"]["accept_gate_result"]["reasons"].at( 0 )
                    .get<std::string>(),
            "context_drift" );

    AI_NEXT_ACTION_REPLAY_EVALUATION_RESULT evaluation =
            AiEvaluateNextActionReplayTraceJson( traces.front().m_ReplayJson );

    BOOST_REQUIRE( evaluation.m_Valid );
    BOOST_CHECK_EQUAL( evaluation.m_AcceptGateResultCount, 1 );
    BOOST_CHECK( evaluation.m_AcceptGateReasonCountsJson.Contains(
            wxS( "\"context_drift\":1" ) ) );

    wxArrayString batchInput;
    batchInput.Add( traces.front().m_ReplayJson );

    AI_NEXT_ACTION_REPLAY_BATCH_EVALUATION_RESULT batch =
            AiEvaluateNextActionReplayTraceBatch( batchInput );

    BOOST_REQUIRE( batch.m_Valid );
    BOOST_CHECK_EQUAL( batch.m_AcceptGateResultCount, 1 );
    BOOST_CHECK( batch.m_AcceptGateReasonCountsJson.Contains(
            wxS( "\"context_drift\":1" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsAcceptWhenDependencyFingerprintDrifted )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );
    BOOST_REQUIRE( suggestion.has_value() );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );
    AI_NEXT_ACTION_CONTEXT_VERSION drifted = makeDependencyContext( trigger );
    drifted.m_ActivitySequence += 1;

    BOOST_CHECK( !runtime.Accept( suggestion->m_Id, edit, drifted ) );
    BOOST_CHECK( editAdapter.m_AppliedObjects.empty() );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_gate_result\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"gate\":\"accept\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"context_drift\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsAcceptWhenViewportFingerprintDrifted )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );
    AI_SUGGESTION_TRIGGER trigger = makeViewportBoundViaTrigger();

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );
    BOOST_REQUIRE( suggestion.has_value() );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );
    AI_SUGGESTION_TRIGGER driftedTrigger = makeViewportDriftedViaTrigger();
    AI_NEXT_ACTION_CONTEXT_VERSION drifted =
            AiNextActionContextVersionFromSnapshot( driftedTrigger.m_ContextSnapshot,
                                                    trigger.m_Activity.m_Sequence );

    BOOST_CHECK( !runtime.Accept( suggestion->m_Id, edit, drifted ) );
    BOOST_CHECK( editAdapter.m_AppliedObjects.empty() );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_gate_result\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"gate\":\"accept\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"context_drift\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsAcceptWhenAttemptValidationIsNotAcceptGrade )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );
    ACCEPT_BLOCKING_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE           previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );
    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
    BOOST_CHECK( runtime.CanAccept( suggestion->m_Id ) );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );

    BOOST_CHECK( !runtime.Accept( suggestion->m_Id, edit,
                                  makeDependencyContext( trigger ) ) );
    BOOST_CHECK( editAdapter.m_AppliedObjects.empty() );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_gate_result\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"gate\":\"accept\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_validation_failed\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsAcceptWhenAttemptValidationIsNotExactPreviewState )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );
    INEXACT_ACCEPT_SESSION_VALIDATION_SERVICE validationService;
    PASSING_SESSION_PREVIEW_SERVICE           previewService;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &validationService,
                                    &previewService };
    AI_SUGGESTION_TRIGGER trigger = makeViaTrigger();

    std::optional<AI_SUGGESTION_RECORD> suggestion = runtime.Update( trigger );
    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK_EQUAL( validationService.m_RunCount, 1 );
    BOOST_CHECK( runtime.CanAccept( suggestion->m_Id ) );

    RECORDING_EDIT_ADAPTER editAdapter;
    AI_EDIT_SESSION        edit( editAdapter );

    BOOST_CHECK( !runtime.Accept( suggestion->m_Id, edit,
                                  makeDependencyContext( trigger ) ) );
    BOOST_CHECK( editAdapter.m_AppliedObjects.empty() );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( stored.has_value() );
    BOOST_CHECK( stored->m_Status == AI_SUGGESTION_STATUS::Expired );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_gate_result\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"gate\":\"accept\"" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"allowed\":false" ) ) );
    BOOST_CHECK( stored->m_RuntimeProvenanceJson.Contains(
            wxS( "\"accept_validation_failed\"" ) ) );
}


BOOST_AUTO_TEST_CASE( RuntimeSupersedesPreviousRuntimePreviewLeaseOnNewPublish )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview(),
              wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> first =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( first.has_value() );
    BOOST_CHECK( runtime.CanAccept( first->m_Id ) );

    std::optional<AI_SUGGESTION_RECORD> second =
            runtime.Update( makeChangedViaTrigger() );
    BOOST_REQUIRE( second.has_value() );

    std::optional<AI_SUGGESTION_RECORD> storedFirst =
            runtime.FindSuggestion( first->m_Id );
    std::optional<AI_SUGGESTION_RECORD> storedSecond =
            runtime.FindSuggestion( second->m_Id );
    BOOST_REQUIRE( storedFirst.has_value() );
    BOOST_REQUIRE( storedSecond.has_value() );

    BOOST_CHECK( storedFirst->m_Status == AI_SUGGESTION_STATUS::Superseded );
    BOOST_CHECK( !runtime.CanAccept( first->m_Id ) );
    BOOST_CHECK( !runtime.CanPreview( first->m_Id ) );
    BOOST_CHECK( storedFirst->m_RuntimeProvenanceJson.Contains(
            wxS( "\"active\":false" ) ) );

    BOOST_CHECK( storedSecond->m_Status == AI_SUGGESTION_STATUS::Pending );
    BOOST_CHECK( runtime.CanAccept( second->m_Id ) );
}


BOOST_AUTO_TEST_CASE( RuntimeDoesNotRepublishRejectedRuntimeFingerprint )
{
    auto* provider = new SCRIPTED_NEXT_ACTION_PROVIDER(
            { wxS( "{\"decision_kind\":\"attempt\","
                   "\"opportunity_type\":\"placement\"}" ),
              publishReview() } );

    PUBLISH_READY_NEXT_ACTION_SERVICES services;
    AI_NEXT_ACTION_RUNTIME runtime{ std::unique_ptr<AI_PROVIDER>( provider ),
                                    &services.m_Validation,
                                    &services.m_Preview };
    attachDefaultNextActionScriptWorker( runtime );

    std::optional<AI_SUGGESTION_RECORD> first =
            runtime.Update( makeViaTrigger() );
    BOOST_REQUIRE( first.has_value() );

    AI_SUGGESTION_RECORD duplicatePublish = *first;
    BOOST_REQUIRE( runtime.Reject( first->m_Id ) );

    std::optional<AI_SUGGESTION_RECORD> duplicate =
            runtime.AddPublishedSuggestion( duplicatePublish );

    BOOST_CHECK( !duplicate.has_value() );
    BOOST_REQUIRE_EQUAL( runtime.Suggestions().size(), 1 );
    BOOST_CHECK( runtime.Suggestions().front().m_Status
                 == AI_SUGGESTION_STATUS::Rejected );
    BOOST_CHECK( !runtime.LatestActiveSuggestionId().has_value() );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsNonRuntimePublishedPreviewObjects )
{
    AI_NEXT_ACTION_RUNTIME runtime{
        std::make_unique<SCRIPTED_NEXT_ACTION_PROVIDER>(
                std::deque<wxString>{ wxS( "{\"decision_kind\":\"abandon\"}" ) } )
    };

    AI_SUGGESTION_RECORD suggestion;
    suggestion.m_Kind = AI_SUGGESTION_KIND::Preview;
    suggestion.m_Status = AI_SUGGESTION_STATUS::Pending;
    suggestion.m_Title = wxS( "legacy preview object" );
    suggestion.m_PreviewObjects.push_back( viaRef( 1000, 2000 ) );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.AddPublishedSuggestion( suggestion );

    BOOST_CHECK( !stored.has_value() );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_CHECK( !runtime.LatestActiveSuggestionId().has_value() );
}


BOOST_AUTO_TEST_CASE( RuntimeRejectsRuntimePreviewObjectsWithoutPublishEnvelope )
{
    AI_NEXT_ACTION_RUNTIME runtime{
        std::make_unique<SCRIPTED_NEXT_ACTION_PROVIDER>(
                std::deque<wxString>{ wxS( "{\"decision_kind\":\"abandon\"}" ) } )
    };

    AI_SUGGESTION_RECORD suggestion;
    suggestion.m_Kind = AI_SUGGESTION_KIND::Preview;
    suggestion.m_Status = AI_SUGGESTION_STATUS::Pending;
    suggestion.m_Title = wxS( "runtime marker without lease" );
    suggestion.m_RuntimeProvenanceJson = wxS( "{\"runtime\":\"next_action\"}" );
    suggestion.m_PreviewObjects.push_back( viaRef( 1000, 2000 ) );

    std::optional<AI_SUGGESTION_RECORD> stored =
            runtime.AddPublishedSuggestion( suggestion );

    BOOST_CHECK( !stored.has_value() );
    BOOST_CHECK( runtime.Suggestions().empty() );
    BOOST_CHECK( !runtime.LatestActiveSuggestionId().has_value() );
}


BOOST_AUTO_TEST_CASE( TableCandidateUsesEventDraftIndependentlyOfCanvasInspection )
{
    auto trigger = makePanelFillTriggerWithTargetScope();
    AI_OBSERVATION_PACKET packet;
    packet.m_Kind = "panel";
    packet.m_ContextSnapshot = trigger.m_ContextSnapshot;
    packet.m_ContextSnapshot.m_CanvasItemsDeferred = true;
    packet.m_Activity = trigger.m_Activity;
    AI_NEXT_ACTION_TOOL_REGISTRY tools;
    int reads = 0;
    tools.SetInspectionReader( [&]( const AI_NEXT_ACTION_CONTEXT_VERSION& )
            -> std::shared_ptr<const AI_CONTEXT_SNAPSHOT> { ++reads; return {}; } );

    AI_TOOL_CALL_RECORD call;
    call.m_ToolName = "kisurf_query_candidates";
    call.m_ArgumentsJson = "{}";
    auto checkDraftCandidate = [&]()
    {
        auto result = tools.HandleToolCall( {}, call, packet );
        BOOST_REQUIRE( result.m_Executed );
        auto facts = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
        BOOST_REQUIRE_EQUAL( facts.at( "candidates" ).size(), 1 );
        BOOST_CHECK( facts.at( "candidates" ).at( 0 ).at( "publish_allowed" ) == false );
        BOOST_CHECK_EQUAL( reads, 0 );
    };

    checkDraftCandidate();
    packet.m_InspectedCanvas = std::make_shared<AI_CONTEXT_SNAPSHOT>();
    checkDraftCandidate(); // A cached board inventory does not own the dialog draft.

    packet.m_InspectedCanvas.reset();
    packet.m_Kind = "routing";
    auto route = tools.HandleToolCall( {}, call, packet );
    BOOST_CHECK_EQUAL( route.m_ErrorCode, "canvas_observation_unavailable" );
    BOOST_CHECK_EQUAL( reads, 1 );
    packet.m_Kind = "panel";
    call.m_ToolName = "observation_read";
    call.m_ArgumentsJson = R"({"scope":"workspace"})";
    BOOST_CHECK_EQUAL( tools.HandleToolCall( {}, call, packet ).m_ErrorCode, "canvas_observation_unavailable" );
    BOOST_CHECK_EQUAL( reads, 2 );
}


BOOST_AUTO_TEST_CASE( CanvasEventInspectionIsExplicitCachedAndNotReportedAsEmpty )
{
    AI_NEXT_ACTION_TOOL_REGISTRY tools;
    AI_OBSERVATION_PACKET packet;
    packet.m_Kind = "placement";
    packet.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    packet.m_ContextSnapshot.m_CanvasItemsDeferred = true;
    packet.m_ContextVersion.m_DocumentId = "test-board";
    auto packetJson = [&]() { return nlohmann::json::parse( packet.AsJsonText().ToStdString() ); };
    BOOST_CHECK( packetJson()["editor_state"]["visible_count"].is_null() );
    auto context = nlohmann::json::parse( packet.m_ContextSnapshot.AsJsonText().ToStdString() ).at( "kisurf_context" );
    BOOST_CHECK( context.at( "visible_objects_deferred" ) == true );
    BOOST_CHECK( !context.contains( "visible_object_count" ) );
    BOOST_CHECK( packet.m_ContextSnapshot.AsPromptText().Contains( "visible objects: not observed" ) );

    int reads = 0;
    tools.SetInspectionReader( [&]( const AI_NEXT_ACTION_CONTEXT_VERSION& expected )
            -> std::shared_ptr<const AI_CONTEXT_SNAPSHOT>
    {
        ++reads;
        if( expected.m_DocumentId != "test-board" )
            return {};
        auto full = std::make_shared<AI_CONTEXT_SNAPSHOT>();
        full->m_EditorKind = AI_EDITOR_KIND::Pcb;
        full->m_VisibleObjects.emplace_back( KIID(), PCB_FOOTPRINT_T, "U1" );
        return full;
    } );
    AI_TOOL_CALL_RECORD call;
    call.m_ArgumentsJson = "{}";
    call.m_ToolName = "observation_read";
    packet.m_ContextSnapshot.m_ToolState.m_ModeContextJson =
            wxS( R"({"pending_footprint":{"uuid":"held"},"viewport":{"x":10}})" );
    call.m_ArgumentsJson = wxS( R"({"scope":"active_tool"})" );
    auto active = tools.HandleToolCall( {}, call, packet );
    BOOST_REQUIRE( active.m_Executed );
    auto toolFacts = nlohmann::json::parse( active.m_ResultJson.ToStdString() );
    BOOST_CHECK( toolFacts.at( "mode" ).at( "pending_footprint" ).at( "uuid" ) == "held" );
    BOOST_CHECK( !toolFacts.at( "mode" ).contains( "viewport" ) );
    BOOST_CHECK( !toolFacts.contains( "visible_count" ) );
    call.m_ArgumentsJson = wxS( R"({"scope":42})" );
    BOOST_CHECK_EQUAL( tools.HandleToolCall( {}, call, packet ).m_ErrorCode, "invalid_scope" );
    call.m_ArgumentsJson = "{}";
    BOOST_CHECK_EQUAL( reads, 0 );
    auto result = tools.HandleToolCall( {}, call, packet );
    BOOST_REQUIRE( result.m_Executed );
    auto data = nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( data["observation"]["editor_state"]["visible_count"], 1 );
    call.m_ToolName = "kisurf_query_candidates";
    BOOST_CHECK( tools.HandleToolCall( {}, call, packet ).m_Executed );
    BOOST_CHECK_EQUAL( reads, 1 );
    BOOST_CHECK( packetJson()["editor_state"]["visible_count"].is_null() );

    AI_OBSERVATION_PACKET newer;
    newer.m_ContextSnapshot.m_CanvasItemsDeferred = true;
    newer.m_ContextVersion.m_DocumentId = "different-board";
    auto missing = tools.HandleToolCall( {}, call, newer );
    BOOST_CHECK( !missing.m_Executed );
    BOOST_CHECK_EQUAL( missing.m_ErrorCode, "canvas_observation_unavailable" );
}


BOOST_AUTO_TEST_CASE( FixedRoutingWorkAnchorIgnoresPointerButNotNewLeg )
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::RoutingTrack;
    auto identify = [&]( int start, int end, const char* layer )
    {
        nlohmann::json mode = { { "start", { { "x", start }, { "y", 0 } } },
            { "current_end", { { "x", end }, { "y", 0 } } }, { "layer", layer }, { "net", "GND" } };
        snapshot.m_ToolState.m_ModeContextJson = wxString::FromUTF8( mode.dump() );
        return AiNextActionContextVersionFromSnapshot( snapshot, 1 ).DependencyFingerprint();
    };
    const auto leg = identify( 1, 2, "F.Cu" );
    BOOST_CHECK_EQUAL( leg, identify( 1, 3, "F.Cu" ) );
    BOOST_CHECK_NE( leg, identify( 3, 4, "F.Cu" ) );
    BOOST_CHECK_NE( leg, identify( 1, 2, "B.Cu" ) );
}

BOOST_AUTO_TEST_SUITE_END()
