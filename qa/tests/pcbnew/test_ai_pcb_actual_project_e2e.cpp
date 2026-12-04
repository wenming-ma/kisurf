/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#include <boost/test/unit_test.hpp>

#include "ai_placement_test_provider.h"

#include <kisurf/ai/ai_accept_applier.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_atomic_operation_executor.h>
#include <kisurf/ai/ai_execution_session.h>
#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf/ai/ai_provider.h>
#include <kisurf/ai/ai_python_local_worker.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_shadow_board.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf_ai_pcb_object_resolver.h>
#include <kisurf_ai_pcb_context_adapter.h>
#include <tools/pcb_selection.h>
#include <kisurf_ai_pcb_preview_adapter.h>
#include <kisurf_ai_pcb_session_apply_adapter.h>
#include <kisurf_ai_pcb_session_preview_service.h>
#include <kisurf_ai_pcb_session_validation_service.h>
#include <kisurf_ai_pcb_session_shadow_seeder.h>
#include <kisurf_ai_pcb_suggestion_review.h>
#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_loader.h>
#include <board_design_settings.h>
#include <pcb_io/pcb_io_mgr.h>
#include <settings/settings_manager.h>
#include <json_common.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_track.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_placement_algo.h>
#include <footprint.h>
#include <tool/tool_manager.h>
#include <view/view.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <set>
#include <utility>

namespace
{

std::string demoBoardPath( const std::string& aRelativePath )
{
    const std::filesystem::path sourceFile = __FILE__;
    const std::filesystem::path repoRoot =
            sourceFile.parent_path().parent_path().parent_path().parent_path();

    return ( repoRoot / "demos" / aRelativePath )
            .string();
}


std::string qaDataBoardPath( const std::string& aRelativePath )
{
    const std::filesystem::path sourceFile = __FILE__;
    const std::filesystem::path repoRoot =
            sourceFile.parent_path().parent_path().parent_path().parent_path();

    return ( repoRoot / "qa" / "data" / aRelativePath ).string();
}


AI_EXECUTION_SESSION makeActualProjectSession()
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 9301;
    options.m_BoardId = wxS( "demos/video/video.kicad_pcb" );
    options.m_BaseHash = wxS( "actual-project-demo-hash" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    return AI_EXECUTION_SESSION( std::move( options ) );
}


nlohmann::json handleJson( const AI_SESSION_HANDLE& aHandle )
{
    return {
        { "session_id", aHandle.m_SessionId },
        { "handle_id", aHandle.m_HandleId },
        { "generation", aHandle.m_Generation }
    };
}


std::vector<PCB_VIA*> boardVias( BOARD& aBoard )
{
    std::vector<PCB_VIA*> vias;

    for( PCB_TRACK* track : aBoard.Tracks() )
    {
        if( PCB_VIA* via = dynamic_cast<PCB_VIA*>( track ) )
            vias.push_back( via );
    }

    return vias;
}


size_t boardRoutingItemCount( BOARD& aBoard )
{
    size_t count = 0;

    for( PCB_TRACK* track : aBoard.Tracks() )
    {
        wxUnusedVar( track );
        ++count;
    }

    return count;
}


size_t boardTrackSegmentCount( BOARD& aBoard )
{
    size_t count = 0;

    for( PCB_TRACK* track : aBoard.Tracks() )
    {
        if( !dynamic_cast<PCB_VIA*>( track ) )
            ++count;
    }

    return count;
}


size_t boardNamedNetCount( BOARD& aBoard )
{
    size_t count = 0;

    for( NETINFO_ITEM* net : aBoard.GetNetInfo() )
    {
        if( net && !net->GetNetname().IsEmpty() )
            ++count;
    }

    return count;
}


class FAILING_SHADOW_SEEDER : public AI_SESSION_SHADOW_BOARD_SEEDER
{
public:
    void Seed( AI_EXECUTION_SESSION& aSession ) override
    {
        wxUnusedVar( aSession );
        BOOST_FAIL( "Chat direct current-board tools must not seed a shadow board." );
    }
};


using KI_TEST::SCRIPTED_PLACEMENT_PROVIDER;
using KI_TEST::configureTestFrameCapture;


class PASSING_NEXT_ACTION_VALIDATION_SERVICE : public AI_SESSION_VALIDATION_SERVICE
{
public:
    AI_SESSION_VALIDATION_RESULT RunValidation(
            const AI_EXECUTION_SESSION&,
            const wxString& aArgumentsJson,
            const wxString& ) override
    {
        ++m_RunCount;
        m_LastArgumentsJson = aArgumentsJson;

        AI_SESSION_VALIDATION_RESULT result;
        result.m_ResultJson =
                wxS( "{\"validation\":{\"status\":\"native_checked\","
                     "\"level\":\"drc_lite\","
                     "\"issue_count\":0,"
                     "\"preview_state_exact\":true,"
                     "\"accept_validation_sufficient\":true}}" );
        return result;
    }

    int      m_RunCount = 0;
    wxString m_LastArgumentsJson;
};


AI_ATOMIC_EXECUTION_RESULT executeJson( AI_EXECUTION_SESSION& aSession,
                                        AI_SESSION_OPERATION_KIND aKind,
                                        const nlohmann::json& aArgs )
{
    return AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            aSession, aKind, wxString::FromUTF8( aArgs.dump().c_str() ) );
}


AI_PROVIDER_REQUEST liveToolRequest()
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 9401;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextVersion.m_DocumentRevision = 21;
    request.m_ContextVersion.m_SelectionRevision = 3;
    request.m_ContextVersion.m_ViewRevision = 5;
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Version = request.m_ContextVersion;
    return request;
}


AI_PROVIDER_REQUEST liveToolRequestWithText( const wxString& aUserText )
{
    AI_PROVIDER_REQUEST request = liveToolRequest();
    request.m_UserText = aUserText;
    return request;
}


AI_TOOL_CALL_RECORD liveToolCall( const wxString& aToolName,
                                  const nlohmann::json& aArguments )
{
    static uint64_t callCounter = 0;

    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = 9401;
    call.m_ToolCallId = wxString::Format(
            wxS( "actual_project_live_%llu" ),
            static_cast<unsigned long long>( ++callCounter ) );
    call.m_ToolName = aToolName;
    call.m_ArgumentsJson = wxString::FromUTF8( aArguments.dump().c_str() );
    return call;
}


std::string pythonLiteral( const nlohmann::json& aValue )
{
    if( aValue.is_null() )
        return "None";

    if( aValue.is_boolean() )
        return aValue.get<bool>() ? "True" : "False";

    if( aValue.is_string() || aValue.is_number() )
        return aValue.dump();

    if( aValue.is_array() )
    {
        std::string result = "[";

        for( size_t ii = 0; ii < aValue.size(); ++ii )
        {
            if( ii > 0 )
                result += ", ";

            result += pythonLiteral( aValue.at( ii ) );
        }

        return result + "]";
    }

    if( aValue.is_object() )
    {
        std::string result = "{";
        bool        first = true;

        for( auto it = aValue.begin(); it != aValue.end(); ++it )
        {
            if( !first )
                result += ", ";

            first = false;
            result += nlohmann::json( it.key() ).dump();
            result += ": ";
            result += pythonLiteral( it.value() );
        }

        return result + "}";
    }

    return "None";
}


AI_TOOL_CALL_RECORD liveScriptOperationCall( const nlohmann::json& aOperation )
{
    const std::string    kind = aOperation.value( "kind", std::string() );
    const nlohmann::json arguments = aOperation.contains( "arguments" ) && aOperation["arguments"].is_object()
                                             ? aOperation["arguments"]
                                             : nlohmann::json::object();
    std::string method;

    if( kind.starts_with( "pcb." ) )
        method = kind.substr( 4 );
    else if( kind == "surface.apply_patch" )
        method = "apply_surface_patch";

    const std::string    script =
            "session." + method + "(**" + pythonLiteral( arguments ) + ")\n";

    return liveToolCall( wxS( "kisurf_run_script" ),
                         { { "script", script }, { "metadata", { { "script_id", "actual-project-atomic-step" } } } } );
}


std::unique_ptr<AI_PYTHON_LOCAL_WORKER> makeLocalPythonWorker()
{
    return std::make_unique<AI_PYTHON_LOCAL_WORKER>( wxS( "python" ), AI_PYTHON_LOCAL_WORKER::DefaultSdkRootPath() );
}


AI_OBJECT_REF nextActionVisibleViaRef( int aX, int aY )
{
    wxString details;
    details << wxS( "{\"kind\":\"via\",\"position\":{\"x\":" ) << aX
            << wxS( ",\"y\":" ) << aY
            << wxS( "},\"diameter\":600000,\"net_name\":\"GND\"}" );

    return AI_OBJECT_REF( KIID(), PCB_VIA_T,
                          wxString::Format( wxS( "via:%d,%d" ), aX, aY ),
                          details );
}


AI_CONTEXT_SNAPSHOT actualProjectViaNextActionContext()
{
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_ProjectId = wxS( "demo-project" );
    snapshot.m_DocumentId = wxS( "pic_programmer.kicad_pcb" );
    snapshot.m_Version.m_DocumentRevision = 12;
    snapshot.m_Version.m_ViewRevision = 5;
    snapshot.m_ToolState.m_EditorKind = AI_EDITOR_KIND::Pcb;
    snapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingVia;
    snapshot.m_ToolState.m_ContextVersion = snapshot.m_Version;
    snapshot.m_VisibleObjects.push_back( nextActionVisibleViaRef( 100, 50 ) );
    snapshot.m_VisibleObjects.push_back( nextActionVisibleViaRef( 200, 50 ) );
    snapshot.m_VisibleObjects.push_back( nextActionVisibleViaRef( 300, 50 ) );
    return snapshot;
}


AI_ACTIVITY_RECORD actualProjectSuggestionActivity()
{
    AI_ACTIVITY_RECORD activity;
    activity.m_Sequence = 1;
    activity.m_ActionName = wxS( "kisurf.ai.nextAction" );
    return activity;
}


nlohmann::json resultPayload( const AI_TOOL_INVOCATION_RESULT& aResult )
{
    nlohmann::json envelope =
            nlohmann::json::parse( aResult.m_ResultJson.ToStdString() );

    if( envelope.is_object() && envelope.contains( "payload" )
        && envelope["payload"].is_object() )
    {
        return envelope["payload"];
    }

    return envelope;
}


bool viaAtPosition( const BOARD& aBoard, const VECTOR2I& aPosition )
{
    for( PCB_TRACK* track : aBoard.Tracks() )
    {
        if( PCB_VIA* via = dynamic_cast<PCB_VIA*>( track ) )
        {
            if( via->GetPosition() == aPosition )
                return true;
        }
    }

    return false;
}


std::optional<nlohmann::json> findViaItemAtPosition(
        const nlohmann::json& aItemsPayload,
        const VECTOR2I& aPosition )
{
    if( !aItemsPayload.contains( "items" ) || !aItemsPayload["items"].is_array() )
        return std::nullopt;

    for( const nlohmann::json& item : aItemsPayload["items"] )
    {
        const nlohmann::json& geometry = item["geometry"];

        if( geometry.contains( "position" )
            && geometry["position"].value( "x", 0 ) == aPosition.x
            && geometry["position"].value( "y", 0 ) == aPosition.y )
        {
            return item;
        }
    }

    return std::nullopt;
}


nlohmann::json itemHandlesFromPayload( const nlohmann::json& aItemsPayload )
{
    nlohmann::json handles = nlohmann::json::array();

    if( !aItemsPayload.contains( "items" ) || !aItemsPayload["items"].is_array() )
        return handles;

    for( const nlohmann::json& item : aItemsPayload["items"] )
    {
        if( item.contains( "handle" ) )
            handles.push_back( item["handle"] );
    }

    return handles;
}

} // namespace


BOOST_AUTO_TEST_SUITE( AiPcbActualProjectE2E )


BOOST_AUTO_TEST_CASE( VideoBoardSetupObservesOnlyTheFocusedSurface )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "video/video.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    BOOST_REQUIRE_GT( board->Tracks().size(), 8000u );
    board->BuildConnectivity();
    KISURF_AI_PCB_CONTEXT_ADAPTER adapter( *board );
    AI_PANEL_STATE_RECORD page;
    page.m_Id = "pcb.board_setup";
    page.m_FocusedControlId = "defaults";
    page.m_StateJson = R"({"focus":{"row":0,"col":1}})";

    using clock = std::chrono::steady_clock;
    auto micros = []( auto t ){ return std::chrono::duration<double, std::micro>( clock::now() - t ).count(); };
    auto start = clock::now();
    auto canvas = adapter.BuildWorkspaceSnapshot();
    double canvasUs = micros( start );
    BOOST_CHECK_GT( canvas.m_VisibleObjects.size(), 8000u );
    const auto facts = nlohmann::json::parse( canvas.m_Summary.ToStdString() );
    const auto& obstacles = facts.at( "obstacle_facts" );
    BOOST_CHECK_EQUAL( obstacles.at( "obstacles" ).size(), 128u );
    BOOST_CHECK( obstacles.at( "obstacle_sample_truncated" ) == true );
    BOOST_CHECK_EQUAL( obstacles.at( "obstacle_count" ).get<size_t>(),
                       board->Footprints().size() + facts.at( "pad_count" ).get<size_t>()
                       + board->Tracks().size() + board->Zones().size() );
    const auto& nets = facts.at( "net_facts" );
    const auto& connectivity = facts.at( "connectivity_summary" );
    BOOST_REQUIRE_EQUAL( nets.size(), facts.at( "net_count" ).get<size_t>() );
    BOOST_REQUIRE( connectivity.at( "net_component_summary_sample_truncated" ) == true );
    for( const auto& net : connectivity.at( "net_component_summaries" ) )
    {
        auto match = std::find_if( nets.begin(), nets.end(), [&]( const auto& n )
                                   { return n.at( "code" ) == net.at( "net_code" ); } );
        BOOST_REQUIRE( match != nets.end() );
        BOOST_CHECK( match->at( "topology" ).at( "components" ) == net.at( "components" ) );
    }

    std::vector<double> times;
    AI_CONTEXT_SNAPSHOT focused;
    for( int i = 0; i < 100; ++i )
    {
        start = clock::now();
        focused = adapter.BuildWorkspaceSnapshot( page );
        times.push_back( micros( start ) );
    }
    std::sort( times.begin(), times.end() );
    BOOST_TEST_MESSAGE( "video PCB: " << board->Tracks().size() << " routing objects, full canvas "
                        << canvasUs << " us, focused capture median " << times[49]
                        << " us, p95 " << times[94] << " us (100 captures; no provider)" );
    BOOST_CHECK( focused.m_VisibleObjects.empty() );
    BOOST_CHECK( focused.m_SelectedObjects.empty() );
    BOOST_CHECK( focused.m_Anchors.empty() );
    BOOST_REQUIRE_EQUAL( focused.m_PanelStates.size(), 1u );
    BOOST_CHECK_EQUAL( focused.m_PanelStates.front().m_StateJson, page.m_StateJson );
    BOOST_CHECK( !focused.m_DocumentId.empty() );
    BOOST_CHECK_EQUAL( focused.m_DocumentId, canvas.m_DocumentId );
    auto summary = nlohmann::json::parse( focused.m_Summary.ToStdString() );
    BOOST_CHECK_EQUAL( summary["kind"], "pcb_focused_surface" );
    BOOST_CHECK( summary.contains( "layer_context" ) && summary["constraint_facts"].contains( "minimums" ) );
    BOOST_CHECK( !summary.contains( "track_count" ) && !summary.contains( "net_facts" ) );

    auto fingerprint = [&]( const AI_CONTEXT_SNAPSHOT& s )
    {
        return AiNextActionContextVersionFromSnapshot( s, 1 ).DependencyFingerprint();
    };
    auto previous = fingerprint( focused );
    BOOST_CHECK_EQUAL( previous, fingerprint( adapter.BuildWorkspaceSnapshot( page ) ) );
    page.m_StateJson = R"({"focus":{"row":0,"col":2}})";
    auto changedCell = fingerprint( adapter.BuildWorkspaceSnapshot( page ) );
    BOOST_CHECK_NE( previous, changedCell );
    board->IncrementTimeStamp();
    BOOST_CHECK_NE( changedCell, fingerprint( adapter.BuildWorkspaceSnapshot( page ) ) );
}


BOOST_AUTO_TEST_CASE( VideoPlacementEventReadsOnlyNativeSelection )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "video/video.kicad_pcb" ) );
    BOOST_REQUIRE( board && board->Tracks().size() > 8000 && board->Footprints().size() >= 2 );
    KISURF_AI_PCB_CONTEXT_ADAPTER adapter( *board );
    auto it = board->Footprints().begin();
    auto* first = *it++;
    auto* second = *it;
    PCB_SELECTION selection;
    selection.Add( first );
    auto capture = [&]() { return adapter.BuildCanvasEventSnapshot( &selection ); };
    auto identify = [&]() { return AiNextActionContextVersionFromSnapshot( capture(), 1 ).DependencyFingerprint(); };
    const auto before = identify();
    std::vector<double> us;
    for( int i = 0; i < 100; ++i )
    {
        auto start = std::chrono::steady_clock::now();
        auto event = capture();
        us.push_back( std::chrono::duration<double, std::micro>( std::chrono::steady_clock::now() - start ).count() );
        BOOST_REQUIRE( event.m_CanvasItemsDeferred && event.m_VisibleObjects.empty() && event.m_Anchors.empty() );
        BOOST_REQUIRE_EQUAL( event.m_SelectedObjects.size(), 1u );
        BOOST_CHECK( event.m_SelectedObjects.front().m_Uuid == first->m_Uuid );
        BOOST_CHECK_EQUAL( event.m_Version.m_DocumentRevision, board->GetTimeStamp() );
    }
    std::sort( us.begin(), us.end() );
    BOOST_TEST_MESSAGE( "video PCB placement event: median " << us[49] << " us, p95 " << us[94]
                        << " us (100 native selected-footprint captures; no provider)" );
    selection.Clear();
    selection.Add( second );
    BOOST_CHECK_NE( before, identify() );
    selection.Add( first );
    const auto both = identify();
    selection.Clear();
    selection.Add( first );
    selection.Add( second );
    BOOST_CHECK_EQUAL( both, identify() );
}

BOOST_AUTO_TEST_CASE( VideoSlicedInspectionPreservesGeometryAndNeverReturnsMixedRevisions )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "video/video.kicad_pcb" ) );
    BOOST_REQUIRE( board && board->Tracks().size() > 8000 );
    board->BuildConnectivity();
    const auto full = KISURF_AI_PCB_CONTEXT_ADAPTER( *board ).BuildWorkspaceSnapshot();
    using clock = std::chrono::steady_clock;
    std::vector<double> times;
    auto inspected = KISURF_AI_PCB_CONTEXT_ADAPTER::InspectCanvas( [&]( auto portion )
    {
        auto start = clock::now();
        portion( *board );
        times.push_back( std::chrono::duration<double, std::milli>( clock::now() - start ).count() );
        return true;
    } );
    BOOST_REQUIRE( inspected );
    BOOST_REQUIRE_GT( times.size(), 2u );
    std::sort( times.begin(), times.end() );
    BOOST_TEST_MESSAGE( "video inspection: " << times.size() << " native callbacks; p95 "
                        << times[(times.size()-1)*95/100] << " ms, max " << times.back() << " ms" );
    BOOST_CHECK_EQUAL( inspected->m_DocumentId, full.m_DocumentId );
    BOOST_CHECK_EQUAL( inspected->m_Version.m_DocumentRevision, full.m_Version.m_DocumentRevision );
    BOOST_CHECK( inspected->m_Summary == full.m_Summary );
    BOOST_REQUIRE_EQUAL( inspected->m_VisibleObjects.size(), full.m_VisibleObjects.size() );
    BOOST_CHECK( std::equal( full.m_VisibleObjects.begin(), full.m_VisibleObjects.end(),
        inspected->m_VisibleObjects.begin(), []( const auto& a, const auto& b )
        { return a.m_Uuid == b.m_Uuid && a.m_DetailsJson == b.m_DetailsJson; } ) );
    BOOST_REQUIRE_EQUAL( inspected->m_Anchors.size(), full.m_Anchors.size() );
    BOOST_CHECK( std::equal( full.m_Anchors.begin(), full.m_Anchors.end(), inspected->m_Anchors.begin(),
        []( const auto& a, const auto& b ){ return a.m_Id == b.m_Id && a.m_DetailsJson == b.m_DetailsJson; } ) );

    unsigned calls = 0;
    BOOST_CHECK( !KISURF_AI_PCB_CONTEXT_ADAPTER::InspectCanvas( [&]( auto portion )
    {
        if( ++calls == 3 )
            board->IncrementTimeStamp();
        portion( *board );
        return true;
    }, std::chrono::milliseconds( 0 ) ) );
    BOOST_CHECK_EQUAL( calls, 3u );
    calls = 0;
    BOOST_CHECK( !KISURF_AI_PCB_CONTEXT_ADAPTER::InspectCanvas( [&]( auto portion )
    {
        if( ++calls == 3 )
            return false;
        portion( *board );
        return true;
    }, std::chrono::milliseconds( 0 ) ) );
    BOOST_CHECK_EQUAL( calls, 3u );
}

BOOST_AUTO_TEST_CASE( PicProgrammerSeederMatchesLoadedBoardTrackAndViaCounts )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    AI_EXECUTION_SESSION session = makeActualProjectSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder(
            *board,
            KISURF_AI_PCB_SESSION_SHADOW_SEEDER::SEED_OPTIONS{ false } );
    seeder.Seed( session );

    nlohmann::json summary =
            nlohmann::json::parse( session.ShadowBoard().QueryBoardSummary().ToStdString() );
    BOOST_CHECK_EQUAL( summary["track_segments"].get<size_t>(), 370 );
    BOOST_CHECK_EQUAL( summary["vias"].get<size_t>(), 6 );
}


BOOST_AUTO_TEST_CASE( Ecc83NativeRouteBoundariesExcludeHoverAndRefusedFixes )
{
    KI_TEST::TEMPORARY_DIRECTORY tmp( "kisurf-ecc83-route-", "" );
    for( const char* name : { "ecc83-pp_v2.kicad_pcb", "ecc83-pp_v2.kicad_pro" } )
        std::filesystem::copy_file( demoBoardPath( std::string( "ecc83/" ) + name ), tmp.GetPath() / name );
    SETTINGS_MANAGER settings;
    const wxString projectFile = ( tmp.GetPath() / "ecc83-pp_v2.kicad_pro" ).wstring();
    settings.LoadProject( projectFile );
    auto* project = settings.GetProject( projectFile );
    BOOST_REQUIRE( project );
    auto board = BOARD_LOADER::Load( ( tmp.GetPath() / "ecc83-pp_v2.kicad_pcb" ).wstring(),
                                     PCB_IO_MGR::KICAD_SEXP, project );
    BOOST_REQUIRE( board );
    auto* fp = board->FindFootprintByReference( "C1" );
    BOOST_REQUIRE( fp );
    auto* pad = fp->FindPadByNumber( "1" );
    BOOST_REQUIRE( pad );
    const auto start = pad->GetPosition(), end = start + VECTOR2I( 3000000, 0 );
    PNS_KICAD_IFACE_BASE iface;
    PNS::ROUTING_SETTINGS routeSettings( nullptr, "route" );
    PNS::ROUTER router;
    iface.SetBoard( board.get() );
    router.SetInterface( &iface );
    router.LoadSettings( &routeSettings );
    router.SyncWorld();
    const int layer = iface.GetPNSLayerFromBoardLayer( F_Cu );
    auto* item = router.GetWorld()->FindItemByParent( pad );
    BOOST_REQUIRE( item );
    PNS::SIZES_SETTINGS sizes;
    sizes.SetTrackWidth( 863600 );
    router.UpdateSizes( sizes );
    std::vector<bool> events;
    router.SetRoutingBoundaryHandler( [&] { events.push_back( router.RoutingInProgress() ); } );

    BOOST_REQUIRE( router.StartRouting( start, item, layer ) );
    BOOST_CHECK( router.Move( start, item ) );
    BOOST_CHECK( !router.FixRoute( start, nullptr, false, false ) );
    BOOST_REQUIRE_EQUAL( events.size(), 1 );
    BOOST_REQUIRE( router.Move( end, nullptr ) );
    BOOST_CHECK_EQUAL( events.size(), 1 );
    BOOST_CHECK( !router.FixRoute( end, nullptr, false, false ) ); // continues from the fixed point
    BOOST_REQUIRE( router.Placer()->CurrentStart() == end );
    BOOST_CHECK_EQUAL( events.size(), 2 );
    router.UndoLastSegment();
    BOOST_CHECK( router.Placer()->CurrentStart() == start );
    BOOST_CHECK_EQUAL( events.size(), 3 );
    router.StopRouting();
    router.StopRouting();
    BOOST_REQUIRE_EQUAL( events.size(), 4 );
    BOOST_CHECK( !events.back() );
    BOOST_REQUIRE( router.StartRouting( start, item, layer ) );
    BOOST_CHECK_EQUAL( events.size(), 5 );
    BOOST_REQUIRE( router.Move( end, nullptr ) );
    BOOST_REQUIRE( router.FixRoute( end, nullptr, true, false ) );
    router.StopRouting();
    BOOST_CHECK_EQUAL( events.size(), 6 );
}


BOOST_AUTO_TEST_CASE( Ecc83HiddenMoveAndRefillRespectProjectDrcRules )
{
    KI_TEST::TEMPORARY_DIRECTORY tmp( "kisurf-ecc83-drc-", "" );
    for( const auto* filename : { "ecc83-pp_v2.kicad_pcb", "ecc83-pp_v2.kicad_pro" } )
        std::filesystem::copy_file( demoBoardPath( std::string( "ecc83/" ) + filename ),
                                    tmp.GetPath() / filename );

    SETTINGS_MANAGER mgr;
    const wxString projectFile = ( tmp.GetPath() / "ecc83-pp_v2.kicad_pro" ).wstring();
    mgr.LoadProject( projectFile );
    auto* project = mgr.GetProject( projectFile );
    BOOST_REQUIRE( project );
    auto board = BOARD_LOADER::Load( ( tmp.GetPath() / "ecc83-pp_v2.kicad_pcb" ).wstring(),
                                     PCB_IO_MGR::KICAD_SEXP, project );
    BOOST_REQUIRE( board );
    auto* p5 = board->FindFootprintByReference( wxS( "P5" ) );
    BOOST_REQUIRE( p5 );
    const VECTOR2I before = p5->GetPosition();
    auto liveEngine = board->GetDesignSettings().m_DRCEngine;
    BOOST_REQUIRE_EQUAL( board->GetDesignSettings().m_CopperEdgeClearance, 10000 );

    AI_EXECUTION_SESSION session = makeActualProjectSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    seeder.Seed( session );
    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validator( *board );
    AI_NEXT_ACTION_TOOL_REGISTRY tools( &validator );
    auto errorKeys = [&]()
    {
        const auto result = nlohmann::json::parse(
                tools.ValidateAttempt( session, AI_SUGGESTION_RECORD{} ).ToStdString() );
        const auto& facts = result.at( "service_result" ).at( "validation" );
        BOOST_REQUIRE_EQUAL( facts.at( "status" ).get<std::string>(), "native_checked" );
        BOOST_CHECK_EQUAL( facts.at( "validated_state" ).get<std::string>(), "preview_board" );
        std::vector<std::string> keys;
        for( const auto& issue : facts.at( "issues" ) )
        {
            if( issue.at( "severity" ) == "error" )
                keys.push_back( issue.at( "key" ).get<std::string>() );
        }
        BOOST_CHECK_EQUAL( result.at( "drc_error_count" ).get<size_t>(), keys.size() );
        return keys;
    };

    const auto step = session.BeginStep( wxS( "move P5" ) );
    BOOST_REQUIRE( executeJson( session, AI_SESSION_OPERATION_KIND::MoveItems,
                                { { "handles", { "live:" + p5->m_Uuid.AsString().ToStdString() } },
                                  { "delta", { { "x", 500000 }, { "y", 0 } } } } ).m_Ok );
    session.EndStep( step );
    const auto beforeRefill = errorKeys();
    BOOST_REQUIRE_EQUAL( beforeRefill.size(), 1 );
    BOOST_CHECK_EQUAL( beforeRefill.front(), "clearance" );

    const auto refill = session.BeginStep( wxS( "refill affected copper" ) );
    BOOST_REQUIRE( executeJson( session, AI_SESSION_OPERATION_KIND::RefillZones,
                                { { "all", true } } ).m_Ok );
    session.EndStep( refill );
    BOOST_CHECK( errorKeys().empty() );
    BOOST_CHECK( p5->GetPosition() == before );
    BOOST_CHECK( board->GetDesignSettings().m_DRCEngine == liveEngine );

    // Exercise the serialized publish/accept path, not just the in-memory shadow session.
    auto provider = std::make_unique<SCRIPTED_PLACEMENT_PROVIDER>();
    provider->m_ScriptArgs = wxString::FromUTF8( nlohmann::json{ { "script",
            "with session.step('move and refill'):\n    session.move_items(handles=['live:"
            + p5->m_Uuid.AsString().ToStdString()
            + "'], delta={'x':500000,'y':0})\n    session.refill_zones(all=True)" } }.dump().c_str() );
    KIGFX::VIEW view;
    KISURF_AI_PCB_SESSION_PREVIEW_SERVICE preview( *board, view );
    configureTestFrameCapture( preview );
    AI_AGENT_PANEL_MODEL model( std::make_unique<AI_STUB_PROVIDER>() );
    model.SetNextActionProvider( std::move( provider ) );
    model.ConfigureNextActionServices( &preview, &validator, &seeder );
    model.ConfigureNextActionPythonWorker( AI_PYTHON_LOCAL_WORKER::CreateDefault() );
    model.SetNextActionAgentEnabled( true );
    auto context = actualProjectViaNextActionContext();
    context.m_DocumentId = board->GetFileName();
    context.m_VisibleObjects.clear();
    context.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingFootprint;
    const auto activity = actualProjectSuggestionActivity();
    const auto proposal = model.UpdateNextActionSuggestionsIfEnabled( context, activity, wxS( "placing footprint" ) );
    BOOST_REQUIRE( proposal );
    KISURF_AI_PCB_OBJECT_RESOLVER resolver( *board );
    KISURF_AI_PCB_PREVIEW_ADAPTER adapter( resolver, view );
    AI_PREVIEW_MANAGER manager( adapter );
    BOOST_REQUIRE( model.PreviewSuggestion( proposal->m_Id, manager ) );
    BOOST_REQUIRE( !adapter.PreviewedItems().empty() );
    auto* ghost = dynamic_cast<FOOTPRINT*>( adapter.PreviewedItems().front() );
    BOOST_REQUIRE( ghost && ghost != p5 );
    BOOST_CHECK( ghost->GetPosition() == before + VECTOR2I( 500000, 0 ) );
    BOOST_CHECK( p5->GetPosition() == before );
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    KISURF_AI_PCB_SESSION_APPLY_ADAPTER apply( *board, toolManager );
    auto current = AiNextActionContextVersionFromSnapshot( context, activity.m_Sequence );
    current.m_CursorRegionFingerprint = wxS( "pointer_after_tab" );
    const bool accepted = AcceptAiPcbSuggestion( model, proposal->m_Id, apply, validator, current );
    const auto provenance = nlohmann::json::parse(
            model.FindSuggestion( proposal->m_Id )->m_RuntimeProvenanceJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( accepted, provenance.at( "accept_gate_result" ).dump() );
    BOOST_CHECK( p5->GetPosition() == before + VECTOR2I( 500000, 0 ) );
}


BOOST_AUTO_TEST_CASE( DetachedFootprintHasPrivateAbsoluteLandingOnly )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "ecc83/ecc83-pp_v2.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    auto* original = board->FindFootprintByReference( "P5" );
    BOOST_REQUIRE( original );
    std::unique_ptr<FOOTPRINT> held( static_cast<FOOTPRINT*>( original->Duplicate( IGNORE_PARENT_GROUP ) ) );
    held->SetParent( board.get() );
    const wxString uuid = held->m_Uuid.AsString();
    const wxString alias = "live:" + uuid;
    const auto originalCount = board->Footprints().size();
    FOOTPRINT* attachedItem = held.get();
    auto attached = [&] { return attachedItem; };
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( [&] { return board.get(); }, {}, attached );
    AI_EXECUTION_SESSION chat( {} );
    seeder.Seed( chat );
    BOOST_CHECK( !chat.ResolveAlias( alias ) );
    AI_EXECUTION_SESSION::OPEN_OPTIONS opts;
    opts.m_AttachedItemUuid = uuid;
    AI_EXECUTION_SESSION session( opts );
    seeder.Seed( session );
    BOOST_REQUIRE( session.ResolveAlias( alias ) );
    session.BeginStep( "absolute landing" );
    const auto target = nlohmann::json{ { "x", 135640000 }, { "y", 95400000 } };
    BOOST_REQUIRE( executeJson( session, AI_SESSION_OPERATION_KIND::MoveItems,
            { { "handles", { alias.ToStdString() } }, { "target_positions", target } } ).m_Ok );
    const VECTOR2I cursor( 150000000, 100000000 );
    held->SetPosition( cursor );
    {
        KIGFX::VIEW view;
        KISURF_AI_PCB_OBJECT_RESOLVER resolver( *board, attached );
        KISURF_AI_PCB_PREVIEW_ADAPTER preview( resolver, view );
        AI_OBJECT_REF object( held->m_Uuid, PCB_FOOTPRINT_T, "attached" );
        object.m_DetailsJson = wxString::FromUTF8( nlohmann::json{
                { "operation", "footprint_transform_preview" }, { "position", target } }.dump() );
        const auto revision = board->GetTimeStamp();
        preview.BeginPreview( 1 );
        preview.ShowObject( 1, object );
        BOOST_REQUIRE_EQUAL( preview.PreviewedItems().size(), 1 );
        auto* ghost = dynamic_cast<FOOTPRINT*>( preview.PreviewedItems().front() );
        BOOST_REQUIRE( ghost && ghost != held.get() );
        BOOST_CHECK( ghost->GetPosition() == VECTOR2I( 135640000, 95400000 ) );
        BOOST_CHECK_EQUAL( ghost->Pads().size(), held->Pads().size() );
        preview.ClearPreview( 1 );
        BOOST_CHECK_EQUAL( board->GetTimeStamp(), revision );
    }
    int landings = 0;
    KISURF_AI_FOOTPRINT_LANDING_ADAPTER adapter( [&]( const wxString& id, const VECTOR2I& pos, wxString& )
    {
        ++landings;
        return id == uuid && pos == VECTOR2I( 135640000, 95400000 );
    } );
    wxString error;
    BOOST_REQUIRE( adapter.BeginTransaction( session, error ) );
    BOOST_REQUIRE_MESSAGE( adapter.ApplyOperation( session.Journal().Operations().back(), error ), error );
    BOOST_CHECK( adapter.CommitTransaction( error ) );
    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validator( [&] { return board.get(); }, {}, attached );
    auto validate = [&]
    {
        auto result = validator.RunValidation( session, wxS( R"({"level":"drc_lite"})" ), "{}" );
        return nlohmann::json::parse( result.m_ResultJson.ToStdString() ).at( "validation" );
    };
    BOOST_CHECK( validate().at( "preview_state_exact" ) == true );
    attachedItem = original;
    BOOST_CHECK( validate().at( "accept_validation_sufficient" ) == false );
    attachedItem = held.get();
    BOOST_CHECK( held->GetPosition() == cursor );
    BOOST_CHECK_EQUAL( board->Footprints().size(), originalCount );
    BOOST_REQUIRE( executeJson( session, AI_SESSION_OPERATION_KIND::MoveItems,
            { { "handles", { alias.ToStdString() } }, { "delta", { { "x", 10 }, { "y", 0 } } } } ).m_Ok );
    BOOST_CHECK( !adapter.ApplyOperation( session.Journal().Operations().back(), error ) );
    adapter.AbortTransaction();
    BOOST_CHECK( !adapter.CommitTransaction( error ) );
    BOOST_CHECK_EQUAL( landings, 1 );
    BOOST_CHECK( validate().at( "accept_validation_sufficient" ) == false );
    BOOST_CHECK( held->GetPosition() == cursor );

    // The footprint editor inserts before handing ownership to the placement tool.
    board->Add( held.release() );
    AI_EXECUTION_SESSION inserted( opts );
    seeder.Seed( inserted );
    BOOST_CHECK_EQUAL( inserted.ShadowBoard().LiveItemCountByType( "footprint" ), originalCount + 1 );
    inserted.BeginStep( "already inserted" );
    BOOST_REQUIRE( executeJson( inserted, AI_SESSION_OPERATION_KIND::MoveItems,
            { { "handles", { alias.ToStdString() } }, { "target_positions", target } } ).m_Ok );
    auto result = validator.RunValidation( inserted, wxS( R"({"level":"drc_lite"})" ), "{}" );
    BOOST_CHECK( nlohmann::json::parse( result.m_ResultJson.ToStdString() )
                         .at( "validation" ).at( "preview_state_exact" ) == true );
    BOOST_CHECK_EQUAL( board->Footprints().size(), originalCount + 1 );
    BOOST_CHECK( attachedItem->GetPosition() == cursor );
}


static void checkHiddenFootprintScript( bool aTouchPad )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    FOOTPRINT* footprint = board->FindFootprintByReference( wxS( "U3" ) );
    BOOST_REQUIRE( footprint );
    const VECTOR2I before = footprint->GetPosition();
    const std::string uuid = footprint->m_Uuid.AsString().ToStdString();
    BOOST_REQUIRE( !footprint->Pads().empty() );
    const std::string padUuid = footprint->Pads().front()->m_Uuid.AsString().ToStdString();

    class MOVE_PROVIDER : public AI_PROVIDER
    {
    public:
        wxString m_ScriptArgs;
        AI_TOOL_CALL_RECORD m_Result;

        AI_PROVIDER_RESPONSE Generate( const AI_PROVIDER_REQUEST& aRequest ) override
        {
            AI_PROVIDER_RESPONSE response;
            response.m_RequestId = aRequest.m_RequestId;
            if( aRequest.m_RequestKind == AI_PROVIDER_REQUEST_KIND::NextActionDecision )
                response.m_Body = wxS( R"({"decision_kind":"attempt","opportunity_type":"placement"})" );
            else if( aRequest.m_ToolResults.empty() )
            {
                AI_TOOL_CALL_RECORD call;
                call.m_RequestId = aRequest.m_RequestId;
                call.m_ToolCallId = wxS( "move_existing_footprint" );
                call.m_ToolName = wxS( "kisurf_run_script" );
                call.m_ArgumentsJson = m_ScriptArgs;
                response.m_ToolCalls.push_back( call );
            }
            else
            {
                m_Result = aRequest.m_ToolResults.back();
                response.m_Body = wxS( R"({"decision_kind":"abandon","reason_code":"inspection_only"})" );
            }
            return response;
        }
    };

    auto provider = std::make_unique<MOVE_PROVIDER>();
    auto* probe = provider.get();
    std::string script = "with session.step('move U3'):\n    session.move_items(handles=['live:"
                         + uuid + "'], delta={'x':1000000,'y':0})";
    if( aTouchPad )
        script += "\n    session.set_metadata(handle='live:" + padUuid + "', key_values={'role':'test'})";
    probe->m_ScriptArgs = wxString::FromUTF8( nlohmann::json{ { "script", script } }.dump() );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    auto worker = AI_PYTHON_LOCAL_WORKER::CreateDefault();
    KIGFX::VIEW view;
    KISURF_AI_PCB_SESSION_PREVIEW_SERVICE preview( *board, view );
    PASSING_NEXT_ACTION_VALIDATION_SERVICE validation;
    AI_NEXT_ACTION_RUNTIME runtime( std::move( provider ), &validation, &preview );
    runtime.SetShadowBoardSeeder( &seeder );
    runtime.SetPythonWorker( worker.get() );

    AI_SUGGESTION_TRIGGER trigger;
    trigger.m_EditorKind = AI_EDITOR_KIND::Pcb;
    trigger.m_ContextSnapshot = actualProjectViaNextActionContext();
    trigger.m_ContextSnapshot.m_VisibleObjects.clear();
    trigger.m_ContextSnapshot.m_ToolState.m_Kind = AI_TOOL_STATE_KIND::PlacingFootprint;
    trigger.m_ContextVersion = trigger.m_ContextSnapshot.m_Version;
    trigger.m_Activity = actualProjectSuggestionActivity();
    trigger.m_Reason = wxS( "placing footprint" );
    trigger.m_PreviewOnly = true;
    BOOST_CHECK( !runtime.Update( trigger ) );
    BOOST_REQUIRE_MESSAGE( probe->m_Result.m_Executed && probe->m_Result.m_ErrorCode.IsEmpty(),
                           probe->m_Result.m_Message.ToStdString() );
    BOOST_REQUIRE_EQUAL( runtime.Attempts().size(), 1 );
    const auto journal = nlohmann::json::parse( runtime.Attempts().front().m_JournalJson.ToStdString() );
    const auto& items = journal.at( "shadow_items" );
    BOOST_REQUIRE_EQUAL( items.size(), aTouchPad ? 2 : 1 );
    auto findById = [&]( const std::string& id )
    {
        return std::find_if( items.begin(), items.end(), [&]( const auto& item )
        {
            return item.at( "metadata" ).at( "live_uuid" ) == id;
        } );
    };
    const auto parent = findById( uuid );
    BOOST_REQUIRE( parent != items.end() );
    BOOST_CHECK( !parent->contains( "owner_handle" ) );
    BOOST_CHECK_EQUAL( parent->at( "geometry" ).at( "position" ).at( "x" ).get<int>(), before.x + 1000000 );
    if( aTouchPad )
    {
        const auto pad = findById( padUuid );
        BOOST_REQUIRE( pad != items.end() );
        BOOST_CHECK( pad->at( "owner_handle" ) == parent->at( "handle" ) );
        BOOST_CHECK( pad->at( "owner_handle" ) != pad->at( "handle" ) );
    }
    BOOST_CHECK( footprint->GetPosition() == before );
}


BOOST_AUTO_TEST_CASE( PicProgrammerHiddenScriptMovesOnlyTheExistingFootprint )
{
    checkHiddenFootprintScript( false );
}


BOOST_AUTO_TEST_CASE( PicProgrammerHiddenScriptPreservesPadOwnerInReviewJournal )
{
    checkHiddenFootprintScript( true );
}


BOOST_AUTO_TEST_CASE( PicProgrammerHiddenFootprintTranslationMatchesNativePadPositions )
{
    const auto path = demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" );
    auto board = KI_TEST::ReadBoardFromFileOrStream( path );
    BOOST_REQUIRE( board );
    FOOTPRINT* fp = board->FindFootprintByReference( "U3" );
    BOOST_REQUIRE( fp && fp->Pads().size() > 1 );
    const VECTOR2I start = fp->GetPosition();
    const VECTOR2I offset( 2000000, -3000000 );
    auto session = makeActualProjectSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER( *board ).Seed( session );
    const auto checkpoint = session.Checkpoint( "before moving U3" );
    auto checkPads = [&]( BOARD& expected )
    {
        for( FOOTPRINT* owner : expected.Footprints() )
        {
            for( PAD* pad : owner->Pads() )
            {
                const auto handle = session.ResolveAlias( "live:" + pad->m_Uuid.AsString() );
                BOOST_REQUIRE( handle );
                const auto* item = session.ShadowBoard().FindItem( *handle );
                BOOST_REQUIRE( item );
                const auto pos = nlohmann::json::parse( item->m_GeometryJson.ToStdString() ).at( "position" );
                BOOST_CHECK_MESSAGE( pos.at( "x" ) == pad->GetPosition().x && pos.at( "y" ) == pad->GetPosition().y,
                                     owner->GetReference() + " pad " + pad->GetNumber() );
            }
        }
    };
    for( bool absolute : { false, true } )
    {
        auto trial = KI_TEST::ReadBoardFromFileOrStream( path );
        BOOST_REQUIRE( trial );
        const auto target = absolute ? start + offset : offset;
        nlohmann::json args = { { "handles", { "live:" + fp->m_Uuid.AsString().ToStdString() } },
                                { absolute ? "target_positions" : "delta", { { "x", target.x }, { "y", target.y } } } };
        session.BeginStep( "move" );
        auto result = executeJson( session, AI_SESSION_OPERATION_KIND::MoveItems, args );
        BOOST_REQUIRE( result.m_Ok );
        BOOST_REQUIRE_EQUAL( result.m_ResolvedHandles.size(), 1 );
        BOOST_REQUIRE_EQUAL( session.Journal().Operations().size(), 1 );
        KISURF_AI_PCB_SESSION_APPLY_ADAPTER replay( *trial );
        wxString error;
        BOOST_REQUIRE( replay.BeginTransaction( session, error ) );
        BOOST_REQUIRE_MESSAGE( replay.ApplyOperation( session.Journal().Operations().back(), error ), error );
        BOOST_REQUIRE( replay.CommitTransaction( error ) );
        BOOST_REQUIRE( trial->FindFootprintByReference( "U3" )->GetPosition() == start + offset );
        checkPads( *trial );
        BOOST_REQUIRE( session.RollbackTo( checkpoint ) );
        checkPads( *board );
        BOOST_CHECK( fp->GetPosition() == start );
    }
}


BOOST_AUTO_TEST_CASE( PicProgrammerNextActionProviderPreviewAndAcceptAddsVia )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();
    BOOST_REQUIRE( board->FindNet( wxS( "GND" ) ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KIGFX::VIEW view;
    KISURF_AI_PCB_SESSION_PREVIEW_SERVICE previewService( *board, view );
    PASSING_NEXT_ACTION_VALIDATION_SERVICE validationService;
    AI_AGENT_PANEL_MODEL model( std::make_unique<AI_STUB_PROVIDER>() );

    auto provider = std::make_unique<SCRIPTED_PLACEMENT_PROVIDER>();
    provider->m_ScriptArgs = wxS( R"json({"script":"session.create_via(position={'x':1600000,'y':2400000}, net='GND', diameter=600000, drill=300000)"})json" );
    configureTestFrameCapture( previewService );
    model.SetNextActionProvider( std::move( provider ) );
    model.ConfigureNextActionServices( &previewService, &validationService );
    model.ConfigureNextActionPythonWorker( AI_PYTHON_LOCAL_WORKER::CreateDefault() );
    model.SetNextActionAgentEnabled( true );

    AI_CONTEXT_SNAPSHOT context = actualProjectViaNextActionContext();
    AI_ACTIVITY_RECORD activity = actualProjectSuggestionActivity();
    const auto originalVias = boardVias( *board );

    std::optional<AI_SUGGESTION_RECORD> suggestion =
            model.UpdateNextActionSuggestionsIfEnabled( context, activity,
                                                        wxS( "placing via" ) );

    BOOST_REQUIRE( suggestion.has_value() );
    BOOST_CHECK( boardVias( *board ) == originalVias );
    BOOST_CHECK( model.CanPreviewSuggestion( suggestion->m_Id ) );
    BOOST_CHECK( model.CanAcceptSuggestion( suggestion->m_Id ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "preview_lease" ) ) );
    BOOST_CHECK( suggestion->m_RuntimeProvenanceJson.Contains( wxS( "accept_token" ) ) );
    BOOST_CHECK_GE( validationService.m_RunCount, 1 );

    KISURF_AI_PCB_OBJECT_RESOLVER resolver( *board );
    KISURF_AI_PCB_PREVIEW_ADAPTER previewAdapter( resolver, view );
    AI_PREVIEW_MANAGER previewManager( previewAdapter );

    BOOST_CHECK( model.PreviewSuggestion( suggestion->m_Id, previewManager ) );
    BOOST_CHECK( !previewAdapter.PreviewedItems().empty() );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER replayAdapter( *board, toolManager );
    AI_NEXT_ACTION_CONTEXT_VERSION currentContext =
            AiNextActionContextVersionFromSnapshot( context, activity.m_Sequence );

    BOOST_CHECK( AcceptAiPcbSuggestion( model, suggestion->m_Id,
                                        replayAdapter, validationService,
                                        currentContext ) );
    const auto vias = boardVias( *board );
    BOOST_REQUIRE_EQUAL( vias.size(), originalVias.size() + 1 );
    for( PCB_VIA* original : originalVias )
        BOOST_REQUIRE( std::find( vias.begin(), vias.end(), original ) != vias.end() );

    const auto added = std::find_if( vias.begin(), vias.end(), [&]( PCB_VIA* via )
    {
        return std::find( originalVias.begin(), originalVias.end(), via ) == originalVias.end();
    } );
    BOOST_REQUIRE( added != vias.end() );
    BOOST_CHECK( ( *added )->GetPosition() == VECTOR2I( 1600000, 2400000 ) );
    BOOST_CHECK_EQUAL( ( *added )->GetNetCode(), board->FindNet( wxS( "GND" ) )->GetNetCode() );
    BOOST_CHECK_EQUAL( ( *added )->GetFrontWidth(), 600000 );
    BOOST_CHECK_EQUAL( ( *added )->GetDrillValue(), 300000 );

    std::optional<AI_SUGGESTION_RECORD> accepted =
            model.FindSuggestion( suggestion->m_Id );
    BOOST_REQUIRE( accepted.has_value() );
    BOOST_CHECK( accepted->m_Status == AI_SUGGESTION_STATUS::Accepted );
}


BOOST_AUTO_TEST_CASE( DemoBoardSessionCoversQueryCreateUpdateDeleteAndAccept )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "video/video.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    NETINFO_ITEM* gnd = board->FindNet( wxS( "GND" ) );
    BOOST_REQUIRE( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeActualProjectSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> seededTracks =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_REQUIRE( !seededTracks.empty() );

    const nlohmann::json trackGeometry = nlohmann::json::parse(
            seededTracks.front().m_GeometryJson.ToStdString() );
    BOOST_REQUIRE( trackGeometry.contains( "end" ) );
    BOOST_REQUIRE( trackGeometry["end"].contains( "x" ) );
    BOOST_REQUIRE( trackGeometry["end"].contains( "y" ) );

    const VECTOR2I originalTrackEnd( trackGeometry["end"]["x"].get<int>(),
                                     trackGeometry["end"]["y"].get<int>() );
    const VECTOR2I patchedTrackEnd = originalTrackEnd + VECTOR2I( 100000, 50000 );

    const size_t initialViaCount = boardVias( *board ).size();
    const uint64_t stepId = session.BeginStep(
            wxS( "actual project CRUD session" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    std::vector<AI_SHADOW_ITEM> queriedTracks =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_CHECK_EQUAL( queriedTracks.size(), seededTracks.size() );

    AI_ATOMIC_EXECUTION_RESULT createResult =
            executeJson( session, AI_SESSION_OPERATION_KIND::CreateVia,
                         { { "alias", "actual-project-via" },
                           { "net", "GND" },
                           { "diameter", 600000 },
                           { "drill", 300000 },
                           { "position", { { "x", 25000000 }, { "y", 20000000 } } },
                           { "metadata", { { "source", "actual_project_e2e" } } } } );
    BOOST_REQUIRE( createResult.m_Ok );

    AI_ATOMIC_EXECUTION_RESULT updateResult =
            executeJson( session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
                         { { "handle", handleJson( seededTracks.front().m_Handle ) },
                           { "geometry_patch",
                             { { "end",
                                 { { "x", patchedTrackEnd.x },
                                   { "y", patchedTrackEnd.y } } } } } } );
    BOOST_REQUIRE( updateResult.m_Ok );

    AI_ATOMIC_EXECUTION_RESULT deleteResult =
            executeJson( session, AI_SESSION_OPERATION_KIND::DeleteItems,
                         { { "handles", { "actual-project-via" } } } );
    BOOST_REQUIRE( deleteResult.m_Ok );

    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    AI_ACCEPT_APPLY_RESULT accept =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "actual-project-demo-hash" ),
                                      session.ContextVersion(), adapter );
    BOOST_REQUIRE( accept.m_Ok );
    BOOST_CHECK( accept.m_BoardMutated );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount );

    std::vector<AI_SHADOW_ITEM> postItems =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_REQUIRE( !postItems.empty() );
    BOOST_CHECK( session.Journal().Operations().size() >= 3 );
}


BOOST_AUTO_TEST_CASE( DemoBoardChatDirectLiveToolsCoverCreateQueryMoveDelete )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "video/video.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    BOOST_REQUIRE( board->FindNet( wxS( "GND" ) ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t initialViaCount = boardVias( *board ).size();
    const VECTOR2I createdPosition( 25000000, 20000000 );
    const VECTOR2I movedPosition = createdPosition + VECTOR2I( 500000, -250000 );

    AI_TOOL_INVOCATION_RESULT trackAliasQuery = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter", { { "type", "track_segment" } } } } ) );
    BOOST_REQUIRE_MESSAGE( trackAliasQuery.m_Allowed,
                           trackAliasQuery.m_ResultJson.ToStdString() );
    nlohmann::json trackAliasPayload = resultPayload( trackAliasQuery );
    BOOST_CHECK_GT( trackAliasPayload["returned_count"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL( trackAliasPayload["items"][0]["type"].get<std::string>(),
                       "track_segment" );

    AI_TOOL_INVOCATION_RESULT createResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.create_via" },
                               { "arguments",
                                 { { "alias", "chat-direct-e2e-via" },
                                   { "net", "GND" },
                                   { "diameter", 600000 },
                                   { "drill", 300000 },
                                   { "position", { { "x", createdPosition.x }, { "y", createdPosition.y } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( createResult.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );
    BOOST_CHECK( viaAtPosition( *board, createdPosition ) );

    nlohmann::json createPayload = resultPayload( createResult );
    BOOST_CHECK( createPayload["board_mutated"].get<bool>() );
    BOOST_CHECK( !createPayload.contains( "shadow_board_mutated" ) );
    BOOST_CHECK_EQUAL( createPayload["current_board_apply"]["status"].get<std::string>(),
                       "applied" );
    BOOST_CHECK( !createPayload.contains( "session_journal" ) );
    BOOST_CHECK( !createPayload.contains( "shadow_board_mutated" ) );

    AI_TOOL_INVOCATION_RESULT queryCreated = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter", { { "type", "via" } } } } ) );
    BOOST_REQUIRE_MESSAGE( queryCreated.m_Allowed,
                           queryCreated.m_ResultJson.ToStdString() );

    std::optional<nlohmann::json> createdItem =
            findViaItemAtPosition( resultPayload( queryCreated ), createdPosition );
    BOOST_REQUIRE( createdItem.has_value() );

    AI_TOOL_INVOCATION_RESULT moveResult = handler.HandleToolCall(
            request,
            liveScriptOperationCall( { { "kind", "pcb.move_items" },
                                       { "arguments",
                                         { { "handles", nlohmann::json::array( { ( *createdItem )["handle"] } ) },
                                           { "delta", { { "x", 500000 }, { "y", -250000 } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( moveResult.m_Allowed,
                           moveResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( moveResult.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK( !viaAtPosition( *board, createdPosition ) );
    BOOST_CHECK( viaAtPosition( *board, movedPosition ) );

    AI_TOOL_INVOCATION_RESULT queryMoved = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter", { { "type", "via" } } } } ) );
    BOOST_REQUIRE_MESSAGE( queryMoved.m_Allowed,
                           queryMoved.m_ResultJson.ToStdString() );

    std::optional<nlohmann::json> movedItem =
            findViaItemAtPosition( resultPayload( queryMoved ), movedPosition );
    BOOST_REQUIRE( movedItem.has_value() );

    AI_TOOL_INVOCATION_RESULT deleteResult = handler.HandleToolCall(
            request,
            liveScriptOperationCall(
                    { { "kind", "pcb.delete_items" },
                      { "arguments", { { "handles", nlohmann::json::array( { ( *movedItem )["handle"] } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteResult.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount );
    BOOST_CHECK( !viaAtPosition( *board, movedPosition ) );
}


BOOST_AUTO_TEST_CASE( DemoBoardChatDirectLiveFootprintsExposeSortableSizeFactsAndMoveHandles )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_INVOCATION_RESULT queryFootprints = handler.HandleToolCall(
            liveToolRequest(),
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter", { { "type", "footprint" } } } } ) );

    BOOST_REQUIRE_MESSAGE( queryFootprints.m_Allowed,
                           queryFootprints.m_ResultJson.ToStdString() );

    nlohmann::json payload = resultPayload( queryFootprints );
    BOOST_REQUIRE( payload.contains( "items" ) );
    BOOST_REQUIRE( payload["items"].is_array() );
    BOOST_CHECK_EQUAL( payload["returned_count"].get<size_t>(),
                       board->Footprints().size() );
    BOOST_REQUIRE_GT( payload["items"].size(), 0 );

    const nlohmann::json& first = payload["items"].front();
    BOOST_CHECK_EQUAL( first["type"].get<std::string>(), "footprint" );

    const nlohmann::json& geometry = first["geometry"];
    BOOST_REQUIRE( first.contains( "reference" ) );
    BOOST_REQUIRE( first.contains( "value" ) );
    BOOST_REQUIRE( first.contains( "fp_id" ) );
    BOOST_CHECK( first["reference"].is_string() );
    BOOST_CHECK( first["value"].is_string() );
    BOOST_CHECK( first["fp_id"].is_string() );
    BOOST_REQUIRE( geometry.contains( "bbox" ) );
    BOOST_REQUIRE( geometry.contains( "size" ) );
    BOOST_REQUIRE( geometry.contains( "area" ) );
    BOOST_CHECK_GT( geometry["bbox"]["width"].get<int>(), 0 );
    BOOST_CHECK_GT( geometry["bbox"]["height"].get<int>(), 0 );
    BOOST_CHECK_EQUAL( geometry["size"]["width"].get<int>(),
                       geometry["bbox"]["width"].get<int>() );
    BOOST_CHECK_EQUAL( geometry["size"]["height"].get<int>(),
                       geometry["bbox"]["height"].get<int>() );
    BOOST_CHECK_GT( geometry["area"].get<long long>(), 0 );

    FOOTPRINT* footprint = nullptr;

    for( FOOTPRINT* current : board->Footprints() )
    {
        footprint = current;
        break;
    }

    BOOST_REQUIRE( footprint );

    const VECTOR2I originalPosition = footprint->GetPosition();
    const VECTOR2I delta( 250000, -125000 );

    AI_TOOL_INVOCATION_RESULT moveFootprint = handler.HandleToolCall(
            liveToolRequest(),
            liveScriptOperationCall( { { "kind", "pcb.move_items" },
                                       { "arguments",
                                         { { "handles", nlohmann::json::array( { first["handle"] } ) },
                                           { "delta", { { "x", delta.x }, { "y", delta.y } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( moveFootprint.m_Allowed,
                           moveFootprint.m_ResultJson.ToStdString() );
    BOOST_CHECK( moveFootprint.m_Executed );
    BOOST_CHECK_EQUAL( footprint->GetPosition().x,
                       originalPosition.x + delta.x );
    BOOST_CHECK_EQUAL( footprint->GetPosition().y,
                       originalPosition.y + delta.y );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatRunScriptSortsAllFootprintsBySizeOnCurrentBoard )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();
    BOOST_REQUIRE_GT( board->Footprints().size(), 3 );

    std::vector<FOOTPRINT*> sortedFootprints;
    BOX2I originalBounds;

    for( FOOTPRINT* footprint : board->Footprints() )
    {
        sortedFootprints.push_back( footprint );
        originalBounds.Merge( footprint->GetBoundingBox( false ) );
    }

    std::stable_sort( sortedFootprints.begin(), sortedFootprints.end(),
                      []( FOOTPRINT* aLeft, FOOTPRINT* aRight )
                      {
                          const BOX2I leftBox = aLeft->GetBoundingBox( false );
                          const BOX2I rightBox = aRight->GetBoundingBox( false );
                          const long long leftArea =
                                  static_cast<long long>( leftBox.GetWidth() )
                                  * static_cast<long long>( leftBox.GetHeight() );
                          const long long rightArea =
                                  static_cast<long long>( rightBox.GetWidth() )
                                  * static_cast<long long>( rightBox.GetHeight() );

                          if( leftArea != rightArea )
                              return leftArea < rightArea;

                          return aLeft->GetReference() < aRight->GetReference();
                      } );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    auto worker = std::make_unique<AI_PYTHON_LOCAL_WORKER>(
            wxS( "python" ), AI_PYTHON_LOCAL_WORKER::DefaultSdkRootPath() );

    BOOST_REQUIRE_MESSAGE( worker->IsConnected(),
                           worker->SdkRootPath().ToStdString() );

    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter,
                                          nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 32 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    nlohmann::json args;
    for( const auto& tool : registry.ProjectModelTools( AI_AGENT_PROFILE_KIND::Chat ) )
    {
        if( tool.m_Name != wxS( "kisurf_run_script" ) )
            continue;
        const auto schema = nlohmann::json::parse( tool.m_ParametersSchemaJson.ToStdString() );
        for( const auto& example : schema.at( "examples" ) )
            if( example.at( "metadata" ).at( "script_id" ) == "sort-footprints" )
                args = example;
    }
    BOOST_REQUIRE( args.is_object() );

    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            liveToolRequestWithText(
                    wxS( "将所有的封装按照大小从小到大的顺序排列" ) ),
            liveToolCall( wxS( "kisurf_run_script" ), args ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );

    int nextLeft = originalBounds.GetX();
    for( FOOTPRINT* footprint : sortedFootprints )
    {
        const BOX2I box = footprint->GetBoundingBox( false );
        BOOST_CHECK_EQUAL( box.GetX(), nextLeft );
        BOOST_CHECK_EQUAL( box.GetY(), originalBounds.GetY() );
        nextLeft += box.GetWidth() + 1000000;
    }

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_GT( envelope["execution_id"].get<uint64_t>(), 0 );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "script_executed" );
    BOOST_CHECK_EQUAL( envelope["payload"]["script_runtime_backend"]
                               .get<std::string>(),
                       "current_board_operation_loop" );
    BOOST_CHECK_EQUAL( envelope["payload"]["applied_operation_count"].get<size_t>(),
                       1 );
    BOOST_REQUIRE_EQUAL( envelope["payload"]["prefetched_queries"].size(), 1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["prefetched_queries"][0]["returned_count"]
                               .get<size_t>(),
                       sortedFootprints.size() );
    BOOST_CHECK( !envelope["payload"].contains( "session_journal" ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanReuseCreatedAliasAcrossCalls )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t        initialViaCount = boardVias( *board ).size();
    const VECTOR2I      createdPosition( 25000000, 20000000 );
    const VECTOR2I      movedPosition = createdPosition + VECTOR2I( 500000, -250000 );

    AI_TOOL_INVOCATION_RESULT createResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.create_via" },
                               { "arguments",
                                 { { "alias", "crud-smoke-via" },
                                   { "net", "GND" },
                                   { "diameter", 600000 },
                                   { "drill", 300000 },
                                   { "position", { { "x", createdPosition.x }, { "y", createdPosition.y } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );
    BOOST_CHECK( viaAtPosition( *board, createdPosition ) );

    AI_TOOL_INVOCATION_RESULT queryAlias = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter",
                              { { "type", "via" }, { "alias", "crud-smoke-via" } } } } ) );
    BOOST_REQUIRE_MESSAGE( queryAlias.m_Allowed,
                           queryAlias.m_ResultJson.ToStdString() );
    nlohmann::json aliasPayload = resultPayload( queryAlias );
    BOOST_REQUIRE_EQUAL( aliasPayload["returned_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( aliasPayload["items"][0]["alias"].get<std::string>(),
                       "crud-smoke-via" );

    AI_TOOL_INVOCATION_RESULT moveByAlias = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.move_items" },
                               { "arguments",
                                 { { "handles", nlohmann::json::array( { aliasPayload["items"][0]["handle"] } ) },
                                   { "delta", { { "x", 500000 }, { "y", -250000 } } } } } } ) );
    BOOST_REQUIRE_MESSAGE( moveByAlias.m_Allowed,
                           moveByAlias.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK( !viaAtPosition( *board, createdPosition ) );
    BOOST_CHECK( viaAtPosition( *board, movedPosition ) );

    AI_TOOL_INVOCATION_RESULT deleteByAlias = handler.HandleToolCall(
            request,
            liveScriptOperationCall(
                    { { "kind", "pcb.delete_items" },
                      { "arguments",
                        { { "handles", nlohmann::json::array( { aliasPayload["items"][0]["handle"] } ) } } } } ) );
    BOOST_REQUIRE_MESSAGE( deleteByAlias.m_Allowed,
                           deleteByAlias.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount );
    BOOST_CHECK( !viaAtPosition( *board, movedPosition ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveResolvesRelativePointReference )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t        initialViaCount = boardVias( *board ).size();
    const VECTOR2I      basePosition( 25000000, 20000000 );
    const VECTOR2I      relativePosition( 26000000, 19500000 );

    AI_TOOL_INVOCATION_RESULT createBase = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.create_via" },
                                                { "arguments",
                                                  { { "alias", "relative-base-via" },
                                                    { "net", "GND" },
                                                    { "diameter", 0.6 },
                                                    { "drill", 0.3 },
                                                    { "position", nlohmann::json::array( { 25.0, 20.0 } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( createBase.m_Allowed,
                           createBase.m_ResultJson.ToStdString() );
    BOOST_CHECK( createBase.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK( viaAtPosition( *board, basePosition ) );

    AI_TOOL_INVOCATION_RESULT createRelative = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.create_via" },
                                                { "arguments",
                                                  { { "alias", "relative-offset-via" },
                                                    { "net", "GND" },
                                                    { "diameter", 0.6 },
                                                    { "drill", 0.3 },
                                                    { "position",
                                                      { { "relative_to", "relative-base-via" },
                                                        { "anchor", "center" },
                                                        { "offset", { { "x", 1.0 }, { "y", -0.5 } } } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( createRelative.m_Allowed,
                           createRelative.m_ResultJson.ToStdString() );
    BOOST_CHECK( createRelative.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 2 );
    BOOST_CHECK( viaAtPosition( *board, relativePosition ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanMoveCreatedAliasWithTargetPositions )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t        initialViaCount = boardVias( *board ).size();
    const VECTOR2I      createdPosition( 25000000, 20000000 );
    const VECTOR2I      movedPosition( 25500000, 19750000 );

    AI_TOOL_INVOCATION_RESULT createResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.create_via" },
                               { "arguments",
                                 { { "alias", "crud-target-position-via" },
                                   { "net", "GND" },
                                   { "diameter", 600000 },
                                   { "drill", 300000 },
                                   { "position", { { "x", createdPosition.x }, { "y", createdPosition.y } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );
    BOOST_CHECK( viaAtPosition( *board, createdPosition ) );

    AI_TOOL_INVOCATION_RESULT moveResult = handler.HandleToolCall(
            request,
            liveScriptOperationCall( { { "kind", "pcb.move_items" },
                                       { "arguments",
                                         { { "handles", nlohmann::json::array( { nlohmann::json{
                                                                { "alias", "crud-target-position-via" } } } ) },
                                           { "target_positions", nlohmann::json::array( { 25.5, 19.75 } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( moveResult.m_Allowed,
                           moveResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK( !viaAtPosition( *board, createdPosition ) );
    BOOST_CHECK( viaAtPosition( *board, movedPosition ) );

    AI_TOOL_INVOCATION_RESULT deleteResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.delete_items" },
                               { "arguments",
                                 { { "handles", nlohmann::json::array( { nlohmann::json{
                                                        { "alias", "crud-target-position-via" } } } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount );
    BOOST_CHECK( !viaAtPosition( *board, movedPosition ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanMoveOrderedHandlesWithTargetPositions )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t        initialViaCount = boardVias( *board ).size();
    const VECTOR2I      createdPosition( 25000000, 20000000 );
    const VECTOR2I      movedPosition( 25500000, 19750000 );

    AI_TOOL_INVOCATION_RESULT createResult = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.create_via" },
                                                { "arguments",
                                                  { { "alias", "crud-ordered-target-via" },
                                                    { "net", "GND" },
                                                    { "diameter", 0.6 },
                                                    { "drill", 0.3 },
                                                    { "position", { { "x", 25.0 }, { "y", 20.0 } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );
    BOOST_CHECK( viaAtPosition( *board, createdPosition ) );

    AI_TOOL_INVOCATION_RESULT queryResult = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter",
                              { { "type", "via" },
                                { "alias", "crud-ordered-target-via" } } } } ) );

    BOOST_REQUIRE_MESSAGE( queryResult.m_Allowed,
                           queryResult.m_ResultJson.ToStdString() );
    nlohmann::json queryPayload = resultPayload( queryResult );
    BOOST_REQUIRE_EQUAL( queryPayload["returned_count"].get<size_t>(), 1 );

    AI_TOOL_INVOCATION_RESULT moveResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.move_items" },
                               { "arguments",
                                 { { "handles", nlohmann::json::array( { queryPayload["items"][0]["handle"] } ) },
                                   { "target_positions",
                                     nlohmann::json::array( { { { "x", 25.5 }, { "y", 19.75 } } } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( moveResult.m_Allowed,
                           moveResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK( !viaAtPosition( *board, createdPosition ) );
    BOOST_CHECK( viaAtPosition( *board, movedPosition ) );

    AI_TOOL_INVOCATION_RESULT deleteResult = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.delete_items" },
                               { "arguments",
                                 { { "handles", nlohmann::json::array( { nlohmann::json{
                                                        { "alias", "crud-ordered-target-via" } } } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanDeleteAllQueriedTracks )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    const size_t        initialTrackCount = boardTrackSegmentCount( *board );
    BOOST_REQUIRE_GT( initialTrackCount, 0 );

    AI_TOOL_INVOCATION_RESULT queryTracks = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter",
                              { { "type", "track_segment" },
                                { "max_items", 1000 } } } } ) );
    BOOST_REQUIRE_MESSAGE( queryTracks.m_Allowed,
                           queryTracks.m_ResultJson.ToStdString() );

    nlohmann::json queryPayload = resultPayload( queryTracks );
    BOOST_CHECK_EQUAL( queryPayload["total_count"].get<size_t>(),
                       initialTrackCount );
    BOOST_REQUIRE_EQUAL( queryPayload["returned_count"].get<size_t>(),
                         initialTrackCount );
    BOOST_CHECK( !queryPayload["truncated"].get<bool>() );
    BOOST_REQUIRE( queryPayload["items"].is_array() );

    nlohmann::json handles = nlohmann::json::array();

    for( const nlohmann::json& item : queryPayload["items"] )
        handles.push_back( item["handle"] );

    AI_TOOL_INVOCATION_RESULT deleteTracks = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.delete_items" },
                                                { "arguments", { { "handles", std::move( handles ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteTracks.m_Allowed,
                           deleteTracks.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteTracks.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardTrackSegmentCount( *board ), 0 );

    nlohmann::json deletePayload = resultPayload( deleteTracks );
    BOOST_CHECK( deletePayload["board_mutated"].get<bool>() );
    BOOST_CHECK_EQUAL( deletePayload["current_board_apply"]["status"].get<std::string>(),
                       "applied" );
    BOOST_CHECK_EQUAL(
            deletePayload["current_board_apply"]["applied_operation_count"].get<size_t>(),
            1 );
    BOOST_CHECK( !deletePayload.contains( "session_journal" ) );
    BOOST_CHECK( !deletePayload.contains( "shadow_board_mutated" ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveSummaryMatchesLoadedBoardCounts )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    AI_TOOL_INVOCATION_RESULT summaryResult = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_board_summary" ), nlohmann::json::object() ) );
    BOOST_REQUIRE_MESSAGE( summaryResult.m_Allowed,
                           summaryResult.m_ResultJson.ToStdString() );

    nlohmann::json summaryPayload = resultPayload( summaryResult );
    const nlohmann::json& summary = summaryPayload["summary"];
    BOOST_CHECK_EQUAL( summary["pads"].get<size_t>(), board->GetPads().size() );
    BOOST_CHECK_EQUAL( summary["vias"].get<size_t>(), boardVias( *board ).size() );
    BOOST_CHECK_EQUAL( summary["track_segments"].get<size_t>(),
                       boardTrackSegmentCount( *board ) );
    BOOST_REQUIRE( summary.contains( "nets" ) );
    BOOST_REQUIRE( summary["nets"].is_number() );
    BOOST_CHECK_EQUAL( static_cast<size_t>( summary["nets"].get<double>() ),
                       boardNamedNetCount( *board ) );

    AI_TOOL_INVOCATION_RESULT netsResult = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_nets" ), nlohmann::json::object() ) );
    BOOST_REQUIRE_MESSAGE( netsResult.m_Allowed,
                           netsResult.m_ResultJson.ToStdString() );

    nlohmann::json netsPayload = resultPayload( netsResult );
    BOOST_CHECK_EQUAL( netsPayload["nets"].size(), boardNamedNetCount( *board ) );
}


BOOST_AUTO_TEST_CASE( PnsPicProgrammerChatDirectSummaryMatchesLoadedBoardCounts )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            qaDataBoardPath( "pcbnew/pns_regressions/boards/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    BOOST_CHECK_EQUAL( boardTrackSegmentCount( *board ), 370 );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), 6 );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    AI_TOOL_INVOCATION_RESULT summary = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_board_summary" ), nlohmann::json::object() ) );

    BOOST_REQUIRE_MESSAGE( summary.m_Allowed, summary.m_ResultJson.ToStdString() );
    nlohmann::json summaryPayload = resultPayload( summary );
    const nlohmann::json& summaryJson = summaryPayload["summary"];
    BOOST_CHECK_EQUAL( summaryJson["track_segments"].get<size_t>(),
                       boardTrackSegmentCount( *board ) );
    BOOST_CHECK_EQUAL( summaryJson["vias"].get<size_t>(),
                       boardVias( *board ).size() );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCreateViaUsesMillimeterShortcutsAndPreservesExistingVias )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    BOOST_REQUIRE( board->FindNet( wxS( "GND" ) ) );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequestWithText(
            wxS( "Create one GND via at 180mm, 90mm with 0.6mm diameter and 0.3mm drill." ) );
    const size_t initialViaCount = boardVias( *board ).size();
    BOOST_REQUIRE_EQUAL( initialViaCount, 6 );

    AI_TOOL_INVOCATION_RESULT createResult = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.create_via" },
                                                { "arguments",
                                                  { { "alias", "smoke-via-1" },
                                                    { "net", "GND" },
                                                    { "diameter", 0.6 },
                                                    { "drill", 0.3 },
                                                    { "position", nlohmann::json::array( { 180, 90 } ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( createResult.m_Executed );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );

    nlohmann::json createPayload = resultPayload( createResult );
    BOOST_REQUIRE( createPayload["operation_results"].is_array() );
    BOOST_REQUIRE_EQUAL( createPayload["operation_results"].size(), 1 );
    const nlohmann::json& operation = createPayload["operation_results"][0];
    BOOST_REQUIRE( operation["created_items"].is_array() );
    BOOST_REQUIRE_EQUAL( operation["created_items"].size(), 1 );
    const nlohmann::json& geometry = operation["created_items"][0]["geometry"];
    BOOST_CHECK_EQUAL( geometry["position"]["x"].get<int>(), pcbIUScale.mmToIU( 180.0 ) );
    BOOST_CHECK_EQUAL( geometry["position"]["y"].get<int>(), pcbIUScale.mmToIU( 90.0 ) );
    BOOST_CHECK_EQUAL( geometry["diameter"].get<int>(), pcbIUScale.mmToIU( 0.6 ) );
    BOOST_CHECK_EQUAL( geometry["drill"].get<int>(), pcbIUScale.mmToIU( 0.3 ) );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveDeleteDoesNotRequireLiteralDeleteIntent )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequestWithText(
            wxS( "重新布置当前板上的过孔。" ) );
    const size_t initialViaCount = boardVias( *board ).size();
    BOOST_REQUIRE_EQUAL( initialViaCount, 6 );

    AI_TOOL_INVOCATION_RESULT deleteResult = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.delete_items" },
                                                { "arguments", { { "filter", { { "type", "via" } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteResult.m_Executed );
    BOOST_CHECK( boardVias( *board ).empty() );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatRunScriptReplacesTrackFromPrefetchedGeometry )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER handler( makeLocalPythonWorker(), &adapter,
                                          nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    const size_t initialTrackCount = boardTrackSegmentCount( *board );
    BOOST_REQUIRE_GT( initialTrackCount, 0 );

    const std::string script =
            "payload = session.query_items(filter={'type': 'track_segment', "
            "'max_items': 1})\n"
            "track = payload['items'][0]\n"
            "geometry = track['geometry']\n"
            "session.delete_items(handles=[track['handle']])\n"
            "session.create_track_segment(start=geometry['start'], "
            "end=geometry['end'], layer=track['layer'], "
            "net=track.get('net', ''), width=geometry['width'], "
            "alias='rerouted_track')\n";
    nlohmann::json arguments = {
        { "script", script },
        { "queries",
          nlohmann::json::array(
                  { { { "kind", "query.items" },
                      { "filter",
                        { { "type", "track_segment" },
                          { "max_items", 1 } } } } } ) },
        { "metadata", { { "script_id", "replace-prefetched-track" } } }
    };

    AI_TOOL_INVOCATION_RESULT result = handler.HandleToolCall(
            liveToolRequestWithText(
                    wxS( "把当前板上的一条现有布线重新布一遍。" ) ),
            liveToolCall( wxS( "kisurf_run_script" ), arguments ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( boardTrackSegmentCount( *board ), initialTrackCount );

    nlohmann::json payload = resultPayload( result );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(), "script_executed" );
    BOOST_CHECK( payload["board_mutated"].get<bool>() );
    BOOST_REQUIRE_EQUAL( payload["operation_results"].size(), 2 );
    BOOST_CHECK_EQUAL( payload["operation_results"][0]["kind"].get<std::string>(),
                       "pcb.delete_items" );
    BOOST_CHECK_EQUAL( payload["operation_results"][1]["kind"].get<std::string>(),
                       "pcb.create_track_segment" );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveBlocksDuplicateViaCreateInOneRequest )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequestWithText(
            wxS( "Create one GND via at 180mm, 90mm with 0.6mm diameter and 0.3mm drill." ) );
    const size_t initialViaCount = boardVias( *board ).size();
    BOOST_REQUIRE_EQUAL( initialViaCount, 6 );

    nlohmann::json createArgs = {
        { "kind", "pcb.create_via" },
        { "arguments",
          { { "alias", "smoke-via-1" },
            { "net", "GND" },
            { "diameter", 0.6 },
            { "drill", 0.3 },
            { "position", nlohmann::json::array( { 180, 90 } ) } } }
    };

    AI_TOOL_INVOCATION_RESULT first = handler.HandleToolCall( request, liveScriptOperationCall( createArgs ) );

    BOOST_REQUIRE_MESSAGE( first.m_Allowed, first.m_ResultJson.ToStdString() );
    BOOST_CHECK( first.m_Executed );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );

    createArgs["arguments"]["alias"] = "smoke-via-1-retry";
    AI_TOOL_INVOCATION_RESULT duplicate = handler.HandleToolCall( request, liveScriptOperationCall( createArgs ) );

    BOOST_CHECK( !duplicate.m_Allowed );
    BOOST_CHECK( !duplicate.m_Executed );
    BOOST_CHECK_EQUAL( duplicate.m_ErrorCode,
                       wxString( wxS( "duplicate_mutation_blocked" ) ) );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), initialViaCount + 1 );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanDeleteAllRoutingObjects )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    BOOST_REQUIRE_GT( boardTrackSegmentCount( *board ), 0 );
    BOOST_REQUIRE_GT( boardVias( *board ).size(), 0 );
    const size_t initialRoutingCount = boardRoutingItemCount( *board );
    BOOST_REQUIRE_GT( initialRoutingCount, 0 );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    AI_TOOL_INVOCATION_RESULT queryRouting = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter",
                              { { "type", "routing" },
                                { "max_items", 1000 } } } } ) );

    BOOST_REQUIRE_MESSAGE( queryRouting.m_Allowed,
                           queryRouting.m_ResultJson.ToStdString() );
    nlohmann::json routingPayload = resultPayload( queryRouting );
    BOOST_CHECK_EQUAL( routingPayload["total_count"].get<size_t>(),
                       initialRoutingCount );
    BOOST_CHECK_EQUAL( routingPayload["returned_count"].get<size_t>(),
                       initialRoutingCount );
    BOOST_CHECK( !routingPayload["truncated"].get<bool>() );

    AI_TOOL_INVOCATION_RESULT deleteRouting = handler.HandleToolCall(
            request, liveScriptOperationCall(
                             { { "kind", "pcb.delete_items" },
                               { "arguments", { { "handles", itemHandlesFromPayload( routingPayload ) } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteRouting.m_Allowed,
                           deleteRouting.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteRouting.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardRoutingItemCount( *board ), 0 );
    BOOST_CHECK_EQUAL( boardTrackSegmentCount( *board ), 0 );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), 0 );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveCanDeleteAllRoutingObjectsByFilter )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    const size_t initialRoutingCount = boardRoutingItemCount( *board );
    BOOST_REQUIRE_GT( initialRoutingCount, 0 );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER        handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    AI_TOOL_INVOCATION_RESULT deleteRouting = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.delete_items" },
                                                { "arguments", { { "filter", { { "type", "routing" } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteRouting.m_Allowed,
                           deleteRouting.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteRouting.m_Executed );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( boardRoutingItemCount( *board ), 0 );
    BOOST_CHECK_EQUAL( boardTrackSegmentCount( *board ), 0 );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), 0 );
}


BOOST_AUTO_TEST_CASE( PicProgrammerDeletesOwnedPadsExactlyOnce )
{
    const auto path = demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" );
    for( bool padOnly : { true, false } )
    {
        auto board = KI_TEST::ReadBoardFromFileOrStream( path );
        BOOST_REQUIRE( board );
        FOOTPRINT* fp = board->FindFootprintByReference( "U3" );
        BOOST_REQUIRE( fp && fp->Pads().size() > 1 );
        const KIID fpId = fp->m_Uuid;
        const KIID padId = fp->Pads().front()->m_Uuid;
        const auto padCount = fp->Pads().size();
        auto inventory = []( BOARD& b )
        {
            std::set<KIID> ids;
            for( FOOTPRINT* footprint : b.Footprints() )
            {
                ids.insert( footprint->m_Uuid );
                for( PAD* pad : footprint->Pads() )
                    ids.insert( pad->m_Uuid );
            }
            return ids;
        };
        auto expected = inventory( *board );
        std::set<KIID> removed{ padId };
        if( !padOnly )
        {
            removed.insert( fpId );
            for( PAD* pad : fp->Pads() )
                removed.insert( pad->m_Uuid );
        }
        for( const KIID& id : removed )
            expected.erase( id );

        auto session = makeActualProjectSession();
        KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
        seeder.Seed( session );
        auto fpHandle = session.ResolveAlias( "live:" + fpId.AsString() );
        BOOST_REQUIRE( fpHandle );
        const auto checkpoint = session.Checkpoint( "before removal" );
        const auto initialCount = session.ShadowBoard().LiveItemCount();
        nlohmann::json targets = { { "handles", { "live:" + ( padOnly ? padId : fpId ).AsString().ToStdString() } } };
        session.BeginStep( "delete" );
        auto result = executeJson( session, AI_SESSION_OPERATION_KIND::DeleteItems, targets );
        BOOST_REQUIRE( result.m_Ok );
        BOOST_CHECK_EQUAL( result.m_ResolvedHandles.size(), removed.size() );
        BOOST_CHECK_EQUAL( session.ShadowBoard().LiveItemCount(), initialCount - removed.size() );
        if( padOnly )
        {
            const auto* item = session.ShadowBoard().FindItem( *fpHandle );
            BOOST_REQUIRE( item );
            BOOST_CHECK( nlohmann::json::parse( item->m_GeometryJson.ToStdString() ).at( "pad_count" ) == padCount - 1 );
        }
        BOOST_CHECK_EQUAL( fp->Pads().size(), padCount );
        for( const auto& id : removed )
        {
            auto h = session.ResolveAlias( "live:" + id.AsString() );
            BOOST_REQUIRE( h );
            BOOST_CHECK( !session.ShadowBoard().FindItem( *h ) );
        }

        auto trialBoard = KI_TEST::ReadBoardFromFileOrStream( path );
        BOOST_REQUIRE( trialBoard );
        KISURF_AI_PCB_SESSION_APPLY_ADAPTER replay( *trialBoard );
        wxString error;
        BOOST_REQUIRE( replay.BeginTransaction( session, error ) );
        BOOST_REQUIRE_MESSAGE( replay.ApplyOperation( session.Journal().Operations().back(), error ), error );
        BOOST_REQUIRE( replay.CommitTransaction( error ) );
        BOOST_CHECK( inventory( *trialBoard ) == expected );
        BOOST_REQUIRE( session.RollbackTo( checkpoint ) );
        BOOST_CHECK_EQUAL( session.ShadowBoard().LiveItemCount(), initialCount );
        BOOST_REQUIRE( session.ShadowBoard().FindItem( *fpHandle ) );
        BOOST_CHECK( nlohmann::json::parse( session.ShadowBoard().FindItem( *fpHandle )->m_GeometryJson.ToStdString() )
                             .at( "pad_count" ) == padCount );

        nlohmann::json ids = { padId.AsString().ToStdString() };
        if( !padOnly )
            ids.push_back( fpId.AsString().ToStdString() );
        TOOL_MANAGER manager;
        manager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
        KISURF_AI_PCB_SESSION_APPLY_ADAPTER live( *board, manager );
        const auto applied = live.RunCurrentBoardAtomicOperation( AI_SESSION_OPERATION_KIND::DeleteItems,
                wxString::FromUTF8( nlohmann::json{ { "handles", ids } }.dump() ) );
        BOOST_REQUIRE_MESSAGE( applied.m_Ok, applied.m_Message );
        auto receipt = nlohmann::json::parse( applied.m_ResultJson.ToStdString() ).at( "resolved_items" );
        BOOST_REQUIRE_EQUAL( receipt.size(), removed.size() );
        std::set<KIID> reported;
        for( const auto& row : receipt )
            reported.emplace( wxString::FromUTF8( row.at( "uuid" ).get<std::string>() ) );
        BOOST_CHECK( reported == removed );
        BOOST_CHECK( inventory( *board ) == expected );
        for( const auto& id : removed )
            BOOST_CHECK( !board->ResolveItem( id, true ) );
        board->BuildConnectivity();
    }
}


BOOST_AUTO_TEST_CASE( PicProgrammerTypedTrackWidthsRejectInvalidPatchesAndRespectTheLayer )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );
    auto hidden = makeActualProjectSession();
    seeder.Seed( hidden );
    hidden.BeginStep( "Patch a track width" );
    const auto journalSize = hidden.Journal().Operations().size();
    std::map<KIID, int> expected;
    auto width = []( const PCB_TRACK* item )
    {
        const auto* via = dynamic_cast<const PCB_VIA*>( item );
        return via ? via->GetFrontWidth() : item->GetWidth();
    };
    std::string handle;
    std::set<std::string> top;
    for( const PCB_TRACK* item : board->Tracks() )
    {
        if( item->Type() == PCB_TRACE_T && item->GetLayer() == F_Cu )
        {
            auto id = item->m_Uuid.AsString().ToStdString();
            top.insert( id );
            handle = "live:" + id;
        }
        expected[item->m_Uuid] = width( item );
    }
    BOOST_REQUIRE( !handle.empty() && top.size() < expected.size() );
    for( const auto& patch : nlohmann::json::array( {
                 nlohmann::json::object(), { { "width", 222000 }, { "line_width", 1 } },
                 { { "drill", 100000 } }, { { "width", 0 } }, { { "width", 4294967297LL } } } ) )
    {
        BOOST_TEST_CONTEXT( patch.dump() )
        {
            const nlohmann::json args = { { "handle", handle }, { "typed_props", patch } };
            auto result = executeJson( hidden, AI_SESSION_OPERATION_KIND::SetItemProperties, args );
            BOOST_CHECK( !result.m_Ok && result.m_ErrorCode == "invalid_arguments" );
            BOOST_CHECK_EQUAL( hidden.Journal().Operations().size(), journalSize );
            const auto live = handler.HandleToolCall( liveToolRequest(), liveScriptOperationCall(
                    { { "kind", "pcb.set_item_properties" }, { "arguments", args } } ) );
            BOOST_REQUIRE_MESSAGE( live.m_ResultJson.Contains( "invalid_arguments" ), live.m_ResultJson );
            if( patch.contains( "line_width" ) )
                BOOST_CHECK( live.m_ResultJson.Contains( "line_width" ) && live.m_ResultJson.Contains( "track_segment" ) );
            for( const PCB_TRACK* item : board->Tracks() )
                BOOST_CHECK_EQUAL( width( item ), expected.at( item->m_Uuid ) );
        }
    }

    const nlohmann::json filter{ { "type", "track_segment" }, { "layer", "F.Cu" }, { "max_items", 1000 } };
    const nlohmann::json script = {
        { "queries", { { { "kind", "query.items" }, { "filter", filter } } } },
        { "script", "rows = session.query_items(filter=" + pythonLiteral( filter ) + ")['items']\n"
                    "for row in rows:\n"
                    "    session.set_item_properties(handle=row['handle'], typed_props={'width':222000})" }
    };
    const auto edit = handler.HandleToolCall( liveToolRequest(), liveToolCall( "kisurf_run_script", script ) );
    BOOST_REQUIRE_MESSAGE( edit.m_ErrorCode.empty() && edit.m_Executed, edit.m_ResultJson );
    for( const PCB_TRACK* item : board->Tracks() )
        BOOST_CHECK_EQUAL( width( item ), top.contains( item->m_Uuid.AsString().ToStdString() )
                                                 ? 222000 : expected.at( item->m_Uuid ) );
    const auto read = handler.HandleToolCall( liveToolRequest(), liveToolCall( "kisurf_query_items", { { "filter", filter } } ) );
    const auto rows = resultPayload( read ).at( "items" );
    BOOST_REQUIRE_EQUAL( rows.size(), top.size() );
    for( const auto& row : rows )
    {
        BOOST_CHECK_EQUAL( top.erase( row.at( "uuid" ).get<std::string>() ), 1 );
        BOOST_CHECK_EQUAL( row.at( "geometry" ).at( "width" ).get<int>(), 222000 );
    }
}


BOOST_AUTO_TEST_CASE( StickHubCopperArcsStayCurvedInQueriesGhostsAndReplay )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "stickhub/StickHub.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    std::map<KIID, VECTOR2I> mids;
    size_t straight = 0;
    PCB_ARC* arc = nullptr;
    for( PCB_TRACK* track : board->Tracks() )
    {
        if( auto* curved = dynamic_cast<PCB_ARC*>( track ) )
        {
            mids.emplace( curved->m_Uuid, curved->GetMid() );
            arc = curved;
        }
        straight += track->Type() == PCB_TRACE_T;
    }
    BOOST_REQUIRE( arc && straight > 0 );
    BOOST_REQUIRE_EQUAL( mids.size(), 180 );
    TOOL_MANAGER manager;
    manager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    KISURF_AI_PCB_SESSION_APPLY_ADAPTER live( *board, manager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER handler( makeLocalPythonWorker(), &live, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );
    auto hidden = makeActualProjectSession();
    seeder.Seed( hidden );
    auto query = [&]( const std::string& type )
    {
        return resultPayload( handler.HandleToolCall( liveToolRequest(), liveToolCall( "kisurf_query_items",
                { { "filter", { { "type", type }, { "max_items", 1000 } } } } ) ) );
    };
    const auto rows = query( "track_arc" ).at( "items" );
    BOOST_REQUIRE_EQUAL( rows.size(), mids.size() );
    for( const auto& row : rows )
    {
        const auto id = KIID( wxString::FromUTF8( row.at( "uuid" ).get<std::string>() ) );
        const auto& mid = row.at( "geometry" ).at( "mid" );
        BOOST_CHECK( mids.at( id ) == VECTOR2I( mid.at( "x" ).get<int>(), mid.at( "y" ).get<int>() ) );
    }
    BOOST_CHECK_EQUAL( query( "track_segment" ).at( "total_count" ).get<size_t>(), straight );
    BOOST_CHECK_EQUAL( query( "routing" ).at( "total_count" ).get<size_t>(), board->Tracks().size() );
    BOOST_CHECK_EQUAL( hidden.ShadowBoard().LiveItemCountByType( "track_arc" ), mids.size() );
    BOOST_CHECK_EQUAL( hidden.ShadowBoard().LiveItemCountByType( "track_segment" ), straight );

    auto handle = hidden.ResolveAlias( "live:" + arc->m_Uuid.AsString() );
    BOOST_REQUIRE( handle );
    const auto start = arc->GetStart(), end = arc->GetEnd(), mid = arc->GetMid();
    const auto adjusted = mid + VECTOR2I( 8000, 3000 );
    const int width = arc->GetWidth() + 10000;
    const auto original = hidden.Checkpoint( "before moving arc" );
    const auto center = arc->GetPosition() + VECTOR2I( 19000, 26000 );
    auto move = hidden.BeginStep( "translate arc by its native center" );
    BOOST_REQUIRE( executeJson( hidden, AI_SESSION_OPERATION_KIND::MoveItems,
            { { "handles", { handleJson( *handle ) } },
              { "target_positions", { { "x", center.x }, { "y", center.y } } } } ).m_Ok );
    hidden.EndStep( move );
    auto geometry = nlohmann::json::parse( hidden.ShadowBoard().FindItem( *handle )->m_GeometryJson.ToStdString() );
    BOOST_CHECK_EQUAL( geometry.at( "mid" ).at( "x" ).get<int>(), mid.x + 19000 );
    BOOST_CHECK_EQUAL( geometry.at( "mid" ).at( "y" ).get<int>(), mid.y + 26000 );
    BOOST_REQUIRE( hidden.RollbackTo( original ) );
    auto step = hidden.BeginStep( "edit a routed copper arc" );
    auto parallel = executeJson( hidden, AI_SESSION_OPERATION_KIND::CreateTrackSegment,
            { { "parallel_to", handleJson( *handle ) }, { "offset", { { "x", 1000 }, { "y", 1000 } } } } );
    BOOST_CHECK( !parallel.m_Ok && parallel.m_ErrorCode == "invalid_arguments" );
    auto patch = [&]( const nlohmann::json& geometry )
    {
        return executeJson( hidden, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
                { { "handle", handleJson( *handle ) }, { "geometry_patch", geometry } } );
    };
    BOOST_CHECK( !patch( { { "width", width }, { "mid", { { "x", 8000 } } } } ).m_Ok );
    BOOST_CHECK( hidden.Journal().Operations().empty() );
    BOOST_REQUIRE( patch( { { "width", width }, { "mid", { { "x", adjusted.x }, { "y", adjusted.y } } } } ).m_Ok );
    hidden.EndStep( step );
    KIGFX::VIEW view;
    KISURF_AI_PCB_SESSION_PREVIEW_SERVICE service( *board, view );
    KISURF_AI_PCB_OBJECT_RESOLVER resolver( *board );
    KISURF_AI_PCB_PREVIEW_ADAPTER preview( resolver, view );
    auto refs = service.BoardPreviewObjects( hidden );
    BOOST_REQUIRE( refs && refs->size() == 1 );
    preview.BeginPreview( 1 );
    preview.ShowObject( 1, refs->front() );
    BOOST_REQUIRE_EQUAL( preview.PreviewedItems().size(), 1 );
    auto* ghost = dynamic_cast<PCB_ARC*>( preview.PreviewedItems().front() );
    BOOST_REQUIRE( ghost && ghost != arc );
    BOOST_CHECK( ghost->GetStart() == start && ghost->GetMid() == adjusted && ghost->GetEnd() == end );
    BOOST_CHECK_EQUAL( ghost->GetWidth(), width );
    BOOST_CHECK_EQUAL( ghost->GetNetCode(), arc->GetNetCode() );
    BOOST_CHECK_EQUAL( ghost->GetLayer(), arc->GetLayer() );
    const auto ghostBox = ghost->GetBoundingBox();
    const auto findsArc = [&]( int x )
    {
        nlohmann::json filter{ { "type", "track_arc" }, { "handle", handleJson( *handle ) },
                { "bbox", { { "x", x }, { "y", ghostBox.GetTop() }, { "width", 0 }, { "height", 0 } } } };
        return !hidden.ShadowBoard().QueryItems( wxString::FromUTF8( filter.dump() ) ).empty();
    };
    BOOST_CHECK( findsArc( ghostBox.GetLeft() ) );
    BOOST_CHECK( !findsArc( ghostBox.GetRight() + 1 ) );
    preview.ClearPreview( 1 );
    BOOST_CHECK( arc->GetMid() == mid && arc->GetWidth() != width );
    const auto accepted = AI_ACCEPT_APPLIER::Apply( hidden, "actual-project-demo-hash", hidden.ContextVersion(), live );
    BOOST_REQUIRE( accepted.m_Ok && accepted.m_BoardMutated );
    BOOST_CHECK( arc->GetStart() == start && arc->GetMid() == adjusted && arc->GetEnd() == end );
    BOOST_CHECK( arc->GetBoundingBox() == ghostBox );
    BOOST_CHECK_EQUAL( arc->GetWidth(), width );
    for( PCB_TRACK* track : board->Tracks() )
    {
        if( auto* other = dynamic_cast<PCB_ARC*>( track ); other && other != arc )
            BOOST_CHECK( other->GetMid() == mids.at( other->m_Uuid ) );
    }
    auto oldVias = boardVias( *board ).size();
    auto removed = handler.HandleToolCall( liveToolRequest(), liveScriptOperationCall(
            { { "kind", "pcb.delete_items" },
              { "arguments", { { "filter", { { "type", "track_segment" } } } } } } ) );
    BOOST_REQUIRE_MESSAGE( removed.m_Executed && removed.m_ErrorCode.empty(), removed.m_ResultJson );
    BOOST_CHECK_EQUAL( board->Tracks().size(), mids.size() + oldVias );
    BOOST_CHECK_EQUAL( boardVias( *board ).size(), oldVias );
    for( const auto& [id, oldMid] : mids )
    {
        const auto* retained = dynamic_cast<const PCB_ARC*>( board->ResolveItem( id, true ) );
        BOOST_REQUIRE( retained );
        BOOST_CHECK( retained->GetMid() == ( id == arc->m_Uuid ? adjusted : oldMid ) );
    }
}


BOOST_AUTO_TEST_CASE( PicProgrammerHiddenRoutingDimensionsMatchGhostsRollbackAndReplay )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    auto session = makeActualProjectSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER( *board ).Seed( session );
    PCB_TRACK* trace = nullptr;
    for( PCB_TRACK* track : board->Tracks() )
    {
        if( track->Type() == PCB_TRACE_T && track->GetLayer() == F_Cu )
        {
            trace = track;
            break;
        }
    }
    const auto vias = boardVias( *board );
    BOOST_REQUIRE( trace && !vias.empty() );
    PCB_VIA* via = vias.front();
    const auto originalWidth = trace->GetWidth();
    const auto originalDiameter = via->GetFrontWidth();
    const auto originalDrill = via->GetDrillValue();
    const auto traceHandle = session.ResolveAlias( "live:" + trace->m_Uuid.AsString() );
    const auto viaHandle = session.ResolveAlias( "live:" + via->m_Uuid.AsString() );
    BOOST_REQUIRE( traceHandle && viaHandle );

    KIGFX::VIEW view;
    KISURF_AI_PCB_SESSION_PREVIEW_SERVICE service( *board, view );
    KISURF_AI_PCB_OBJECT_RESOLVER resolver( *board );
    KISURF_AI_PCB_PREVIEW_ADAPTER preview( resolver, view );
    auto checkTrial = [&]( int width, int diameter, int drill )
    {
        auto checkItem = [&]( const AI_SESSION_HANDLE& handle, const char* key, int value )
        {
            const auto* item = session.ShadowBoard().FindItem( handle );
            BOOST_REQUIRE( item );
            for( const auto* json : { &item->m_GeometryJson, &item->m_PropertiesJson } )
                BOOST_CHECK_EQUAL( nlohmann::json::parse( json->ToStdString() ).at( key ).get<int>(), value );
        };
        checkItem( *traceHandle, "width", width );
        checkItem( *viaHandle, "diameter", diameter );
        checkItem( *viaHandle, "drill", drill );

        auto refs = service.BoardPreviewObjects( session );
        BOOST_REQUIRE( refs && refs->size() == 2 );
        preview.BeginPreview( 1 );
        for( const auto& ref : *refs )
            preview.ShowObject( 1, ref );
        BOOST_REQUIRE_EQUAL( preview.PreviewedItems().size(), 2 );
        bool sawTrace = false, sawVia = false;
        for( BOARD_ITEM* ghost : preview.PreviewedItems() )
        {
            BOOST_REQUIRE( ghost != trace && ghost != via );
            if( const auto* hole = dynamic_cast<const PCB_VIA*>( ghost ) )
            {
                BOOST_CHECK_EQUAL( hole->GetFrontWidth(), diameter );
                BOOST_CHECK_EQUAL( hole->GetDrillValue(), drill );
                sawVia = true;
            }
            else if( const auto* segment = dynamic_cast<const PCB_TRACK*>( ghost ) )
            {
                BOOST_CHECK_EQUAL( segment->GetWidth(), width );
                sawTrace = true;
            }
        }
        BOOST_CHECK( sawTrace && sawVia );
        preview.ClearPreview( 1 );
        BOOST_CHECK_EQUAL( trace->GetWidth(), originalWidth );
        BOOST_CHECK_EQUAL( via->GetFrontWidth(), originalDiameter );
        BOOST_CHECK_EQUAL( via->GetDrillValue(), originalDrill );
    };
    auto patch = [&]( AI_SESSION_OPERATION_KIND kind, const AI_SESSION_HANDLE& handle,
                      const nlohmann::json& values )
    {
        const char* key = kind == AI_SESSION_OPERATION_KIND::SetItemProperties ? "typed_props" : "geometry_patch";
        const auto result = executeJson( session, kind, { { "handle", handleJson( handle ) }, { key, values } } );
        BOOST_REQUIRE_MESSAGE( result.m_Ok, result.m_Message );
    };
    auto step = session.BeginStep( "Patch dimensions as properties" );
    patch( AI_SESSION_OPERATION_KIND::SetItemProperties, *traceHandle, { { "width", 222000 } } );
    patch( AI_SESSION_OPERATION_KIND::SetItemProperties, *viaHandle, { { "diameter", 810000 }, { "drill", 410000 } } );
    session.EndStep( step );
    checkTrial( 222000, 810000, 410000 );
    const auto checkpoint = session.Checkpoint( "first widths" );
    step = session.BeginStep( "Adjust geometry" );
    patch( AI_SESSION_OPERATION_KIND::UpdateItemGeometry, *traceHandle, { { "width", 333000 } } );
    patch( AI_SESSION_OPERATION_KIND::UpdateItemGeometry, *viaHandle, { { "diameter", 920000 }, { "drill", 420000 } } );
    session.EndStep( step );
    checkTrial( 333000, 920000, 420000 );
    BOOST_REQUIRE( session.RollbackTo( checkpoint ) );
    checkTrial( 222000, 810000, 410000 );

    TOOL_MANAGER manager;
    manager.SetEnvironment( board.get(), nullptr, nullptr, nullptr, nullptr );
    KISURF_AI_PCB_SESSION_APPLY_ADAPTER apply( *board, manager );
    const auto accepted = AI_ACCEPT_APPLIER::Apply( session, "actual-project-demo-hash",
                                                   session.ContextVersion(), apply );
    BOOST_REQUIRE( accepted.m_Ok && accepted.m_BoardMutated );
    BOOST_CHECK_EQUAL( trace->GetWidth(), 222000 );
    BOOST_CHECK_EQUAL( via->GetFrontWidth(), 810000 );
    BOOST_CHECK_EQUAL( via->GetDrillValue(), 410000 );
}


BOOST_AUTO_TEST_CASE( PicProgrammerDeleteFilterCannotWidenLayerScope )
{
    auto board = KI_TEST::ReadBoardFromFileOrStream( demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );
    auto routingIds = [&]
    {
        std::set<KIID> ids;
        for( const PCB_TRACK* track : board->Tracks() )
            ids.insert( track->m_Uuid );
        return ids;
    };
    const auto initial = routingIds();
    std::set<KIID> retained = initial;
    for( const PCB_TRACK* track : board->Tracks() )
    {
        if( track->Type() == PCB_TRACE_T && track->GetLayer() == F_Cu )
            retained.erase( track->m_Uuid );
    }
    BOOST_REQUIRE_LT( retained.size(), initial.size() );
    BOOST_REQUIRE( !retained.empty() );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( *board );
    AI_SESSION_TOOL_CALL_HANDLER handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );
    auto runLive = [&]( const nlohmann::json& filter )
    {
        return handler.HandleToolCall( liveToolRequest(), liveScriptOperationCall(
                { { "kind", "pcb.delete_items" }, { "arguments", { { "filter", filter } } } } ) );
    };
    auto session = makeActualProjectSession();
    seeder.Seed( session );
    session.BeginStep( "Delete top tracks" );
    const auto count = session.ShadowBoard().LiveItemCount();
    const auto entries = session.Journal().Operations().size();

    for( const auto& filter : nlohmann::json::array( {
            { { "type", "track_segment" }, { "layers", "F.Cu" } },
            { { "type", "track_segment" }, { "layer", 0 } },
            { { "type", "track_segment" }, { "layer", "" } },
            { { "type", "track_segment" }, { "max_items", 1 } }, nlohmann::json::object() } ) )
    {
        BOOST_TEST_CONTEXT( filter.dump() )
        {
            const auto hidden = executeJson( session, AI_SESSION_OPERATION_KIND::DeleteItems,
                                             { { "filter", filter } } );
            BOOST_REQUIRE( !hidden.m_Ok );
            BOOST_CHECK_EQUAL( hidden.m_ErrorCode, "invalid_arguments" );
            BOOST_CHECK_EQUAL( session.ShadowBoard().LiveItemCount(), count );
            BOOST_CHECK_EQUAL( session.Journal().Operations().size(), entries );
            const auto live = runLive( filter );
            BOOST_REQUIRE_MESSAGE( live.m_ResultJson.Contains( "invalid_arguments" ), live.m_ResultJson );
            BOOST_CHECK( routingIds() == initial );
        }
    }

    const nlohmann::json top{ { "type", "track_segment" }, { "layer", "F.Cu" } };
    BOOST_REQUIRE( executeJson( session, AI_SESSION_OPERATION_KIND::DeleteItems,
                                { { "filter", top } } ).m_Ok );
    BOOST_CHECK_EQUAL( count - session.ShadowBoard().LiveItemCount(), initial.size() - retained.size() );
    BOOST_CHECK( routingIds() == initial );
    const auto live = runLive( top );
    BOOST_REQUIRE_MESSAGE( live.m_Allowed && live.m_ErrorCode.IsEmpty(), live.m_ResultJson );
    BOOST_CHECK( routingIds() == retained );
}


BOOST_AUTO_TEST_CASE( PicProgrammerChatDirectLiveDoesNotSeedShadowBoard )
{
    std::unique_ptr<BOARD> board = KI_TEST::ReadBoardFromFileOrStream(
            demoBoardPath( "pic_programmer/pic_programmer.kicad_pcb" ) );
    BOOST_REQUIRE( board );

    board->BuildListOfNets();
    board->BuildConnectivity();

    const size_t initialRoutingCount = boardRoutingItemCount( *board );
    BOOST_REQUIRE_GT( initialRoutingCount, 0 );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( *board );
    FAILING_SHADOW_SEEDER                 seeder;
    AI_SESSION_TOOL_CALL_HANDLER          handler( makeLocalPythonWorker(), &adapter, nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_PROVIDER_REQUEST request = liveToolRequest();
    AI_TOOL_INVOCATION_RESULT summary = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_board_summary" ), nlohmann::json::object() ) );

    BOOST_REQUIRE_MESSAGE( summary.m_Allowed, summary.m_ResultJson.ToStdString() );
    nlohmann::json summaryPayload = resultPayload( summary );
    BOOST_CHECK_EQUAL(
            summaryPayload["summary"]["track_segments"].get<size_t>(),
            boardTrackSegmentCount( *board ) );
    BOOST_CHECK( !handler.ActiveSession() );

    AI_TOOL_INVOCATION_RESULT queryRouting = handler.HandleToolCall(
            request,
            liveToolCall( wxS( "kisurf_query_items" ),
                          { { "filter", { { "type", "routing" } } } } ) );

    BOOST_REQUIRE_MESSAGE( queryRouting.m_Allowed,
                           queryRouting.m_ResultJson.ToStdString() );
    nlohmann::json routingPayload = resultPayload( queryRouting );
    BOOST_CHECK_EQUAL( routingPayload["total_count"].get<size_t>(),
                       initialRoutingCount );
    BOOST_CHECK_EQUAL( routingPayload["returned_count"].get<size_t>(),
                       std::min<size_t>( initialRoutingCount, 200 ) );
    BOOST_CHECK_EQUAL(
            routingPayload["truncated"].get<bool>(),
            routingPayload["returned_count"].get<size_t>() < initialRoutingCount );
    BOOST_REQUIRE( routingPayload["items"].is_array() );
    BOOST_REQUIRE( !routingPayload["items"].empty() );
    BOOST_REQUIRE( routingPayload["items"][0]["handle"].contains( "uuid" ) );
    BOOST_CHECK( !routingPayload["items"][0]["handle"].contains( "session_id" ) );
    BOOST_CHECK( !handler.ActiveSession() );

    AI_TOOL_INVOCATION_RESULT deleteRouting = handler.HandleToolCall(
            request, liveScriptOperationCall( { { "kind", "pcb.delete_items" },
                                                { "arguments", { { "filter", { { "type", "routing" } } } } } } ) );

    BOOST_REQUIRE_MESSAGE( deleteRouting.m_Allowed,
                           deleteRouting.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteRouting.m_Executed );
    BOOST_CHECK_EQUAL( boardRoutingItemCount( *board ), 0 );
    BOOST_CHECK( !handler.ActiveSession() );

    nlohmann::json deletePayload = resultPayload( deleteRouting );
    BOOST_CHECK_EQUAL( deletePayload["current_board_apply"]["status"].get<std::string>(),
                       "applied" );
    BOOST_CHECK( !deletePayload.contains( "session_journal" ) );
    BOOST_CHECK( !deletePayload.contains( "shadow_board_mutated" ) );
}


BOOST_AUTO_TEST_SUITE_END()
