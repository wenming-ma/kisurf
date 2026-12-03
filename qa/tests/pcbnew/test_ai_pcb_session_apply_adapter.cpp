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

#include <kisurf/ai/ai_accept_applier.h>
#include <kisurf/ai/ai_activity_log.h>
#include <kisurf/ai/ai_atomic_operation_executor.h>
#include <kisurf/ai/ai_execution_session.h>
#include <kisurf/ai/ai_python_local_worker.h>
#include <kisurf/ai/ai_python_worker.h>
#include <kisurf/ai/ai_session_tool_call_handler.h>
#include <kisurf/ai/ai_shadow_board.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <kisurf_ai_pcb_session_apply_adapter.h>
#include <kisurf_ai_pcb_session_shadow_seeder.h>
#include <kisurf_ai_pcb_session_validation_service.h>

#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <footprint.h>
#include <json_common.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <tool/tool_manager.h>
#include <wx/filename.h>
#include <zone.h>

#include <cstdlib>
#include <set>

namespace
{
AI_EXECUTION_SESSION makeSession()
{
    AI_EXECUTION_SESSION::OPEN_OPTIONS options;
    options.m_SessionId = 211;
    options.m_BoardId = wxS( "pcb-session-accept" );
    options.m_BaseHash = wxS( "board-hash-a" );
    options.m_EditorKind = AI_EDITOR_KIND::Pcb;
    return AI_EXECUTION_SESSION( std::move( options ) );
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


bool viaAtPosition( BOARD& aBoard, const VECTOR2I& aPosition )
{
    for( PCB_VIA* via : boardVias( aBoard ) )
    {
        if( via->GetPosition() == aPosition )
            return true;
    }

    return false;
}


PCB_TRACK* addTrackSegment( BOARD& aBoard, NETINFO_ITEM* aNet,
                            const VECTOR2I& aStart, const VECTOR2I& aEnd )
{
    PCB_TRACK* track = new PCB_TRACK( &aBoard );
    track->SetStart( aStart );
    track->SetEnd( aEnd );
    track->SetLayer( F_Cu );
    track->SetWidth( 100000 );
    track->SetNet( aNet );
    aBoard.Add( track );
    return track;
}


PCB_VIA* addVia( BOARD& aBoard, NETINFO_ITEM* aNet, const VECTOR2I& aPosition )
{
    PCB_VIA* via = new PCB_VIA( &aBoard );
    via->SetPosition( aPosition );
    via->SetWidth( 600000 );
    via->SetPrimaryDrillSize( VECTOR2I( 300000, 300000 ) );
    via->SetLayerPair( F_Cu, B_Cu );
    via->SetNet( aNet );
    aBoard.Add( via );
    return via;
}


ZONE* addZone( BOARD& aBoard, NETINFO_ITEM* aNet,
               const VECTOR2I& aOrigin = VECTOR2I( 0, 0 ) )
{
    ZONE* zone = new ZONE( &aBoard );
    zone->SetLayer( F_Cu );
    zone->SetNet( aNet );

    SHAPE_LINE_CHAIN outline;
    outline.Append( aOrigin + VECTOR2I( 0, 0 ) );
    outline.Append( aOrigin + VECTOR2I( 1000, 0 ) );
    outline.Append( aOrigin + VECTOR2I( 1000, 1000 ) );
    outline.Append( aOrigin + VECTOR2I( 0, 1000 ) );
    outline.SetClosed( true );
    zone->AddPolygon( outline );

    aBoard.Add( zone );
    return zone;
}


PCB_SHAPE* addShape( BOARD& aBoard )
{
    PCB_SHAPE* shape = new PCB_SHAPE( &aBoard, SHAPE_T::SEGMENT );
    shape->SetLayer( F_SilkS );
    shape->SetStart( VECTOR2I( 10, 20 ) );
    shape->SetEnd( VECTOR2I( 30, 40 ) );
    shape->SetWidth( 50000 );
    aBoard.Add( shape );
    return shape;
}


PAD* addFootprintPad( BOARD& aBoard, NETINFO_ITEM* aNet )
{
    FOOTPRINT* footprint = new FOOTPRINT( &aBoard );
    footprint->SetReference( wxS( "U1" ) );
    footprint->SetPosition( VECTOR2I( 1000, 2000 ) );

    PAD* pad = new PAD( footprint );
    pad->SetNumber( wxS( "1" ) );
    pad->SetPosition( VECTOR2I( 1100, 2100 ) );
    pad->SetLayerSet( PAD::SMDMask() );
    pad->SetSize( F_Cu, VECTOR2I( 300, 400 ) );
    pad->SetNet( aNet );
    footprint->Add( pad );

    aBoard.Add( footprint );
    return pad;
}


FOOTPRINT* addFootprintWithPad( BOARD& aBoard, NETINFO_ITEM* aNet )
{
    PAD* pad = addFootprintPad( aBoard, aNet );
    return pad->GetParentFootprint();
}


FOOTPRINT* addSizedFootprint( BOARD& aBoard, NETINFO_ITEM* aNet,
                              const wxString& aReference,
                              const VECTOR2I& aPosition,
                              const VECTOR2I& aPadSize )
{
    FOOTPRINT* footprint = new FOOTPRINT( &aBoard );
    footprint->SetReference( aReference );
    footprint->SetPosition( aPosition );
    footprint->SetLayer( F_Cu );

    PAD* pad = new PAD( footprint );
    pad->SetNumber( wxS( "1" ) );
    pad->SetPosition( aPosition );
    pad->SetLayerSet( PAD::SMDMask() );
    pad->SetShape( PADSTACK::ALL_LAYERS, PAD_SHAPE::RECTANGLE );
    pad->SetSize( PADSTACK::ALL_LAYERS, aPadSize );
    pad->SetNet( aNet );
    footprint->Add( pad );

    aBoard.Add( footprint );
    return footprint;
}


AI_PROVIDER_REQUEST pcbChatRequest()
{
    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 42;
    request.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextVersion.m_DocumentRevision = 1;
    request.m_ContextVersion.m_SelectionRevision = 1;
    request.m_ContextVersion.m_ViewRevision = 1;
    request.m_ContextSnapshot.m_EditorKind = AI_EDITOR_KIND::Pcb;
    request.m_ContextSnapshot.m_Version = request.m_ContextVersion;
    return request;
}


AI_TOOL_CALL_RECORD pcbToolCall( const wxString& aName,
                                const wxString& aArgumentsJson )
{
    AI_TOOL_CALL_RECORD call;
    call.m_RequestId = 42;
    call.m_ToolCallId = wxS( "pcb-tool-call" );
    call.m_ToolName = aName;
    call.m_ArgumentsJson = aArgumentsJson;
    return call;
}


nlohmann::json toolPayload( const AI_TOOL_INVOCATION_RESULT& aResult )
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


class SCRIPTED_PCB_PYTHON_WORKER : public AI_PYTHON_WORKER
{
public:
    explicit SCRIPTED_PCB_PYTHON_WORKER( AI_PYTHON_SCRIPT_RESULT aResult ) :
            m_Result( std::move( aResult ) )
    {
    }

    bool IsConnected() const override { return true; }

    AI_PYTHON_SCRIPT_RESULT RunScript( const AI_EXECUTION_SESSION& aSession,
                                       const AI_PYTHON_SCRIPT_REQUEST& aRequest ) override
    {
        ++m_RunCount;

        AI_PYTHON_SCRIPT_RESULT result = m_Result;
        result.m_HasSessionContext = true;
        result.m_SessionId = aSession.SessionId();
        result.m_BoardId = aRequest.m_BoardId;
        result.m_BaseHash = aRequest.m_BaseHash;
        result.m_Epoch = aRequest.m_Epoch;
        return result;
    }

    AI_PYTHON_SCRIPT_RESULT m_Result;
    size_t                m_RunCount = 0;
};


class QUEUED_PCB_PYTHON_WORKER : public AI_PYTHON_WORKER
{
public:
    explicit QUEUED_PCB_PYTHON_WORKER( std::vector<AI_PYTHON_SCRIPT_RESULT> aResults ) :
            m_Results( std::move( aResults ) )
    {
    }

    bool IsConnected() const override { return true; }

    AI_PYTHON_SCRIPT_RESULT RunScript( const AI_EXECUTION_SESSION&     aSession,
                                       const AI_PYTHON_SCRIPT_REQUEST& aRequest ) override
    {
        AI_PYTHON_SCRIPT_RESULT result =
                m_NextResult < m_Results.size() ? m_Results[m_NextResult++] : AI_PYTHON_SCRIPT_RESULT();
        result.m_HasSessionContext = true;
        result.m_SessionId = aSession.SessionId();
        result.m_BoardId = aRequest.m_BoardId;
        result.m_BaseHash = aRequest.m_BaseHash;
        result.m_Epoch = aRequest.m_Epoch;
        return result;
    }

private:
    std::vector<AI_PYTHON_SCRIPT_RESULT> m_Results;
    size_t                               m_NextResult = 0;
};


class FAILING_SHADOW_SEEDER : public AI_SESSION_SHADOW_BOARD_SEEDER
{
public:
    void Seed( AI_EXECUTION_SESSION& aSession ) override
    {
        wxUnusedVar( aSession );
        BOOST_FAIL( "Chat direct current-board script tools must not seed a shadow board." );
    }
};
} // namespace


BOOST_AUTO_TEST_SUITE( AiPcbSessionApplyAdapter )


BOOST_AUTO_TEST_CASE( StandalonePlacementReceivesOnlyOneReviewedViaAfterTheEntireJournal )
{
    BOARD board;
    board.Add( new NETINFO_ITEM( &board, wxS( "GND" ), 1 ) );
    for( int scenario = 0; scenario < 5; ++scenario )
    {
        AI_EXECUTION_SESSION session = makeSession();
        const auto step = session.BeginStep( wxS( "standalone via" ) );
        const auto via = wxS( R"({"position":{"x":135640000,"y":95400000},"net":"GND","diameter":800000,"drill":400000})" );
        if( scenario != 1 )
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateVia, via ).m_Ok );
        if( scenario == 2 )
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateVia, via ).m_Ok );
        if( scenario == 3 )
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateTrackSegment,
                    wxS( R"({"net":"GND","layer":"F.Cu","width":200000,"start":{"x":0,"y":0},"end":{"x":200000,"y":0}})" ) ).m_Ok );
        AI_SESSION_OPERATION_RECORD validation;
        validation.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
        validation.m_ResultJson = wxS( R"({"validation":{"preview_state_exact":true,"accept_validation_sufficient":true}})" );
        session.AppendOperation( std::move( validation ) );
        session.EndStep( step );
        int calls = 0;
        KISURF_AI_PLACEMENT_APPLY_ADAPTER<PCB_VIA> adapter( board,
                [&]( std::unique_ptr<PCB_VIA> item, wxString& )
                {
                    ++calls;
                    BOOST_CHECK( item->GetPosition() == VECTOR2I( 135640000, 95400000 ) );
                    BOOST_CHECK( item->GetNetname() == wxS( "GND" ) );
                    BOOST_CHECK_EQUAL( item->GetWidth( F_Cu ), 800000 );
                    BOOST_CHECK_EQUAL( item->GetPrimaryDrillSize().x, 400000 );
                    return scenario != 4;
                } );
        const auto result = AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                                      session.ContextVersion(), adapter );
        BOOST_CHECK_EQUAL( result.m_Ok, scenario == 0 );
        BOOST_CHECK_EQUAL( result.m_BoardMutated, scenario == 0 );
        BOOST_CHECK_EQUAL( calls, scenario == 0 || scenario == 4 ? 1 : 0 );
        BOOST_CHECK( board.Tracks().empty() );
    }
}

BOOST_AUTO_TEST_CASE( GraphicPlacementStagesOnlyOneReviewedShapeBeforeFinishingTheNativeGesture )
{
    BOARD board;
    const auto args = wxS( R"({"shape_type":"rectangle","layer":"F.SilkS","width":150000,"geometry":{"start":{"x":100,"y":200},"end":{"x":1000100,"y":2000200}}})" );
    for( int count : { 0, 1, 2 } )
    {
        AI_EXECUTION_SESSION session = makeSession();
        auto step = session.BeginStep( wxS( "review graphic" ) );
        for( int i = 0; i < count; ++i )
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateShape, args ).m_Ok );
        AI_SESSION_OPERATION_RECORD validation;
        validation.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
        validation.m_ResultJson = wxS( R"({"validation":{"preview_state_exact":true,"accept_validation_sufficient":true}})" );
        session.AppendOperation( std::move( validation ) );
        session.EndStep( step );
        int calls = 0;
        KISURF_AI_PLACEMENT_APPLY_ADAPTER<PCB_SHAPE> adapter( board,
                [&]( std::unique_ptr<PCB_SHAPE> item, wxString& )
                {
                    ++calls;
                    BOOST_CHECK( item->GetShape() == SHAPE_T::RECTANGLE );
                    BOOST_CHECK( item->GetStart() == VECTOR2I( 100, 200 ) );
                    BOOST_CHECK( item->GetEnd() == VECTOR2I( 1000100, 2000200 ) );
                    BOOST_CHECK_EQUAL( item->GetWidth(), 150000 );
                    BOOST_CHECK( item->GetLayer() == F_SilkS );
                    return true;
                } );
        const auto result = AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                                      session.ContextVersion(), adapter );
        BOOST_CHECK_EQUAL( result.m_Ok, count == 1 );
        BOOST_CHECK_EQUAL( calls, count == 1 ? 1 : 0 );
        BOOST_CHECK( board.Drawings().empty() );
    }
}

BOOST_AUTO_TEST_CASE( ActiveRouterReceivesOneReviewedPathAndNeverReplaysDirectlyOntoBoard )
{
    BOARD board;
    auto* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    const auto segment = []( int start, int end, int width )
    {
        return wxString::FromUTF8( nlohmann::json{
                { "net", "GND" }, { "layer", "F.Cu" }, { "width", width },
                { "start", { { "x", start }, { "y", 0 } } },
                { "end", { { "x", end }, { "y", 0 } } } }.dump() );
    };

    for( int scenario = 0; scenario < 5; ++scenario )
    {
        AI_EXECUTION_SESSION session = makeSession();
        auto step = session.BeginStep( wxS( "reviewed route" ) );
        for( auto args : { segment( 0, 1000, 150000 ),
                           segment( scenario == 1 ? 1100 : 1000, 2000,
                                    scenario == 2 ? 200000 : 150000 ) } )
        {
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateTrackSegment, args ).m_Ok );
        }
        if( scenario == 3 )
        {
            BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::CreateVia,
                    wxS( R"({"net":"GND","diameter":600000,"drill":300000,"position":{"x":2000,"y":0}})" ) ).m_Ok );
        }
        AI_SESSION_OPERATION_RECORD validation;
        validation.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
        validation.m_ResultJson = wxS( R"({"validation":{"preview_state_exact":true,"accept_validation_sufficient":true}})" );
        session.AppendOperation( std::move( validation ) );
        session.EndStep( step );
        int fixes = 0;
        KISURF_AI_ROUTING_APPLY_ADAPTER adapter( board,
                [&]( const std::vector<VECTOR2I>& points, int net, PCB_LAYER_ID layer,
                     int width, wxString& )
                {
                    ++fixes;
                    const std::vector<VECTOR2I> expected{ { 0, 0 }, { 1000, 0 }, { 2000, 0 } };
                    BOOST_CHECK( points == expected );
                    BOOST_CHECK_EQUAL( net, gnd->GetNetCode() );
                    BOOST_CHECK( layer == F_Cu );
                    BOOST_CHECK_EQUAL( width, 150000 );
                    return scenario != 4;
                } );
        auto result = AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                                session.ContextVersion(), adapter );
        BOOST_CHECK_EQUAL( result.m_Ok, scenario == 0 );
        BOOST_CHECK_EQUAL( fixes, scenario == 0 || scenario == 4 ? 1 : 0 );
        BOOST_CHECK( !result.m_BoardMutated );
        BOOST_CHECK( board.Tracks().empty() );
    }
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesTargetPositionMoveToCreatedVia )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_EXECUTION_SESSION session = makeSession();

    const uint64_t stepId = session.BeginStep( wxS( "create then place via" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"target-via\",\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":10,\"y\":20}}" ) )
                           .m_Ok );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::MoveItems,
            wxS( "{\"handles\":[\"target-via\"],"
                 "\"target_positions\":{\"x\":50,\"y\":60}}" ) )
                           .m_Ok );

    session.EndStep( stepId );
    BOOST_CHECK( boardVias( board ).empty() );

    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );

    std::vector<PCB_VIA*> vias = boardVias( board );
    BOOST_REQUIRE_EQUAL( vias.size(), 1 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().x, 50 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().y, 60 );
    BOOST_CHECK_EQUAL( vias.front()->GetNetCode(), gnd->GetNetCode() );
}


BOOST_AUTO_TEST_CASE( AtomicMoveItemsAcceptsAliasHandleObject )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_EXECUTION_SESSION session = makeSession();

    const uint64_t stepId = session.BeginStep( wxS( "move via by alias object" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"target-via-object\",\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":10,\"y\":20}}" ) )
                           .m_Ok );

    AI_ATOMIC_EXECUTION_RESULT moveResult =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::MoveItems,
                    wxS( "{\"handles\":[{\"alias\":\"target-via-object\"}],"
                         "\"target_positions\":{\"x\":70,\"y\":80}}" ) );

    BOOST_REQUIRE_MESSAGE( moveResult.m_Ok, moveResult.m_Message );

    session.EndStep( stepId );

    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );

    std::vector<PCB_VIA*> vias = boardVias( board );
    BOOST_REQUIRE_EQUAL( vias.size(), 1 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().x, 70 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().y, 80 );
}


BOOST_AUTO_TEST_CASE( AtomicMoveItemsAcceptsExplicitHandlesAndTargetPositions )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_EXECUTION_SESSION session = makeSession();

    const uint64_t stepId = session.BeginStep( wxS( "move via by alias shortcut" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"target-via-shortcut\",\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":10,\"y\":20}}" ) )
                           .m_Ok );

    AI_ATOMIC_EXECUTION_RESULT moveResult =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::MoveItems,
                    wxS( "{\"handles\":[\"target-via-shortcut\"],"
                         "\"target_positions\":[{\"x\":0.07,\"y\":0.08,"
                         "\"units\":\"mm\"}]}" ) );

    BOOST_REQUIRE_MESSAGE( moveResult.m_Ok, moveResult.m_Message );

    session.EndStep( stepId );

    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );

    std::vector<PCB_VIA*> vias = boardVias( board );
    BOOST_REQUIRE_EQUAL( vias.size(), 1 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().x, 70000 );
    BOOST_CHECK_EQUAL( vias.front()->GetPosition().y, 80000 );
}


BOOST_AUTO_TEST_CASE( AcceptedCreatedItemAliasIsRestoredByLiveBoardSeeder )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_EXECUTION_SESSION session = makeSession();

    const uint64_t stepId = session.BeginStep( wxS( "create via with alias" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"persisted-via\",\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":10,\"y\":20}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );
    BOOST_REQUIRE( result.m_Ok );

    AI_EXECUTION_SESSION observedSession = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( observedSession );

    std::vector<AI_SHADOW_ITEM> aliases =
            observedSession.ShadowBoard().QueryItems(
                    wxS( "{\"alias\":\"persisted-via\"}" ) );
    BOOST_REQUIRE_EQUAL( aliases.size(), 1 );
    BOOST_CHECK_EQUAL( aliases.front().m_Type, wxString( wxS( "via" ) ) );
    BOOST_CHECK_EQUAL( aliases.front().m_Net, wxString( wxS( "GND" ) ) );
}


BOOST_AUTO_TEST_CASE( AcceptReplayDeletesLiveSeededItemByAlias )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    PCB_VIA* via = addVia( board, gnd, VECTOR2I( 100, 200 ) );
    KisurfAiPcbRecordLiveItemAlias( board, *via, wxS( "delete-live-via" ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    BOOST_REQUIRE_EQUAL(
            session.ShadowBoard().QueryItems(
                    wxS( "{\"alias\":\"delete-live-via\"}" ) )
                    .size(),
            1 );

    const uint64_t stepId = session.BeginStep( wxS( "delete live via" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    AI_ATOMIC_EXECUTION_RESULT deleteResult =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::DeleteItems,
                    wxS( "{\"handles\":[\"delete-live-via\"]}" ) );

    BOOST_REQUIRE_MESSAGE( deleteResult.m_Ok, deleteResult.m_Message );
    session.EndStep( stepId );

    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE_MESSAGE( result.m_Ok, result.m_Message );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK( boardVias( board ).empty() );
}


BOOST_AUTO_TEST_CASE( CurrentBoardQueryItemsSeesExistingRoutingItems )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 1000, 2000 ),
                     VECTOR2I( 3000, 2000 ) );
    addVia( board, gnd, VECTOR2I( 2500, 2000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );

    AI_CURRENT_BOARD_TOOL_RESULT summary = adapter.QueryCurrentBoardSummary();
    BOOST_REQUIRE_MESSAGE( summary.m_Ok, summary.m_ResultJson.ToStdString() );
    nlohmann::json summaryPayload =
            nlohmann::json::parse( summary.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( summaryPayload["summary"]["track_segments"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summaryPayload["summary"]["vias"].get<size_t>(), 1 );

    AI_CURRENT_BOARD_TOOL_RESULT routing =
            adapter.QueryCurrentBoardItems( wxS( "{\"type\":\"routing\"}" ) );
    BOOST_REQUIRE_MESSAGE( routing.m_Ok, routing.m_ResultJson.ToStdString() );
    nlohmann::json routingPayload =
            nlohmann::json::parse( routing.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( routingPayload["returned_count"].get<size_t>(), 2 );

    std::set<std::string> routingTypes;
    for( const nlohmann::json& item : routingPayload["items"] )
        routingTypes.insert( item["type"].get<std::string>() );

    BOOST_CHECK( routingTypes.contains( "track_segment" ) );
    BOOST_CHECK( routingTypes.contains( "via" ) );

    AI_CURRENT_BOARD_TOOL_RESULT trackAlias =
            adapter.QueryCurrentBoardItems( wxS( "{\"type\":\"tracks\"}" ) );
    BOOST_CHECK( !trackAlias.m_Ok );
    BOOST_CHECK_EQUAL( trackAlias.m_ErrorCode,
                       wxString( wxS( "invalid_filter_type" ) ) );

    AI_CURRENT_BOARD_TOOL_RESULT viaAlias =
            adapter.QueryCurrentBoardItems( wxS( "{\"type\":\"vias\"}" ) );
    BOOST_CHECK( !viaAlias.m_Ok );
    BOOST_CHECK_EQUAL( viaAlias.m_ErrorCode,
                       wxString( wxS( "invalid_filter_type" ) ) );
}


BOOST_AUTO_TEST_CASE( CurrentBoardQueryItemsRejectsUnknownTypeFilters )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 1000, 2000 ),
                     VECTOR2I( 3000, 2000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );

    AI_CURRENT_BOARD_TOOL_RESULT result =
            adapter.QueryCurrentBoardItems( wxS( "{\"type\":\"布线\"}" ) );

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "invalid_filter_type" ) ) );
    BOOST_CHECK( !result.m_Message.IsEmpty() );

    nlohmann::json payload =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(),
                       "invalid_filter_type" );
    BOOST_CHECK_EQUAL( payload["board_mutated"].get<bool>(), false );
    BOOST_REQUIRE( payload["valid_types"].is_array() );
    BOOST_CHECK( std::find( payload["valid_types"].begin(),
                            payload["valid_types"].end(),
                            "routing" ) != payload["valid_types"].end() );
    BOOST_CHECK( std::find( payload["valid_types"].begin(),
                            payload["valid_types"].end(),
                            "tracks" ) == payload["valid_types"].end() );
    BOOST_CHECK( std::find( payload["valid_types"].begin(),
                            payload["valid_types"].end(),
                            "vias" ) == payload["valid_types"].end() );
    BOOST_CHECK( std::find( payload["valid_types"].begin(),
                            payload["valid_types"].end(),
                            "footprints" ) == payload["valid_types"].end() );
    BOOST_CHECK( std::find( payload["valid_types"].begin(),
                            payload["valid_types"].end(),
                            "routes" ) == payload["valid_types"].end() );
}


BOOST_AUTO_TEST_CASE( ChatDirectHandlerReportsUnknownTypeFilterAsToolFailure )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 1000, 2000 ),
                     VECTOR2I( 3000, 2000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_SESSION_TOOL_CALL_HANDLER         handler( nullptr, &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_INVOCATION_RESULT result = handler.HandleToolCall(
            pcbChatRequest(),
            pcbToolCall( wxS( "kisurf_query_items" ),
                         wxS( "{\"filter\":{\"type\":\"布线\"}}" ) ) );

    BOOST_CHECK( !result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "malformed_arguments" ) ) );
    BOOST_CHECK( result.m_Message.Contains( wxS( "布线" ) ) );
    BOOST_CHECK( result.m_Message.Contains(
            wxS( "use only the current filter schema" ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( envelope["ok"].get<bool>(), false );
    BOOST_CHECK_EQUAL( envelope["error_code"].get<std::string>(),
                       "malformed_arguments" );

    nlohmann::json payload = toolPayload( result );
    BOOST_CHECK_EQUAL( payload["status"].get<std::string>(),
                       "malformed_arguments" );
    BOOST_CHECK( !payload.contains( "retryable" ) );
    BOOST_CHECK( !payload.contains( "retry_hint" ) );
    BOOST_REQUIRE( payload["expected_arguments"].is_object() );
    BOOST_REQUIRE( payload["expected_arguments"]["properties"].is_object() );
    BOOST_REQUIRE( payload["expected_arguments"]["properties"]["filter"].is_object() );
}


BOOST_AUTO_TEST_CASE( CurrentBoardQueryItemsBoundsLargeBoardResults )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    for( int ii = 0; ii < 205; ++ii )
    {
        addTrackSegment( board, gnd, VECTOR2I( ii * 1000, 0 ),
                         VECTOR2I( ii * 1000 + 500, 0 ) );
    }

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );

    AI_CURRENT_BOARD_TOOL_RESULT defaultBounded =
            adapter.QueryCurrentBoardItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_REQUIRE_MESSAGE( defaultBounded.m_Ok,
                           defaultBounded.m_ResultJson.ToStdString() );
    nlohmann::json defaultPayload =
            nlohmann::json::parse( defaultBounded.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( defaultPayload["total_count"].get<size_t>(), 205 );
    BOOST_CHECK_EQUAL( defaultPayload["returned_count"].get<size_t>(), 200 );
    BOOST_CHECK( defaultPayload["truncated"].get<bool>() );
    BOOST_REQUIRE_EQUAL( defaultPayload["items"].size(), 200 );

    AI_CURRENT_BOARD_TOOL_RESULT explicitBounded =
            adapter.QueryCurrentBoardItems(
                    wxS( "{\"type\":\"track_segment\",\"max_items\":3}" ) );
    BOOST_REQUIRE_MESSAGE( explicitBounded.m_Ok,
                           explicitBounded.m_ResultJson.ToStdString() );
    nlohmann::json explicitPayload =
            nlohmann::json::parse( explicitBounded.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( explicitPayload["total_count"].get<size_t>(), 205 );
    BOOST_CHECK_EQUAL( explicitPayload["returned_count"].get<size_t>(), 3 );
    BOOST_CHECK( explicitPayload["truncated"].get<bool>() );
    BOOST_REQUIRE_EQUAL( explicitPayload["items"].size(), 3 );

    AI_CURRENT_BOARD_TOOL_RESULT secondPage =
            adapter.QueryCurrentBoardItems(
                    wxS( "{\"type\":\"track_segment\",\"max_items\":3,\"offset\":2}" ) );
    BOOST_REQUIRE_MESSAGE( secondPage.m_Ok,
                           secondPage.m_ResultJson.ToStdString() );
    nlohmann::json secondPagePayload =
            nlohmann::json::parse( secondPage.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( secondPagePayload["total_count"].get<size_t>(), 205 );
    BOOST_CHECK_EQUAL( secondPagePayload["returned_count"].get<size_t>(), 3 );
    BOOST_CHECK( secondPagePayload["truncated"].get<bool>() );
    BOOST_CHECK_EQUAL( secondPagePayload["offset"].get<size_t>(), 2 );
    BOOST_REQUIRE_EQUAL( secondPagePayload["items"].size(), 3 );
    BOOST_CHECK_EQUAL( secondPagePayload["items"][0]["handle"].dump(),
                       explicitPayload["items"][2]["handle"].dump() );
}


BOOST_AUTO_TEST_CASE( CurrentBoardAtomicDeleteItemsRemovesExistingRoutingItems )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 1000, 2000 ),
                     VECTOR2I( 3000, 2000 ) );
    addVia( board, gnd, VECTOR2I( 2500, 2000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_CURRENT_BOARD_TOOL_RESULT result =
            adapter.RunCurrentBoardAtomicOperation(
                    AI_SESSION_OPERATION_KIND::DeleteItems,
                    wxS( "{\"filter\":{\"type\":\"routing\"}}" ) );

    BOOST_REQUIRE_MESSAGE( result.m_Ok, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( result.m_Executed );
    BOOST_CHECK( board.Tracks().empty() );

    nlohmann::json payload =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( payload["board_mutated"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["current_board_apply"]["status"].get<std::string>(),
                       "applied" );
    BOOST_CHECK_EQUAL( payload["resolved_items"].size(), 2 );
}


BOOST_AUTO_TEST_CASE( CurrentBoardAtomicOperationAppliesThroughItsNativePath )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_CURRENT_BOARD_TOOL_RESULT result =
            adapter.RunCurrentBoardAtomicOperation(
                    AI_SESSION_OPERATION_KIND::CreateVia,
                    wxS( "{\"alias\":\"boundary-via\",\"net\":\"GND\","
                         "\"position\":{\"x\":100,\"y\":200},"
                         "\"diameter\":0.6,\"drill\":0.3}" ) );

    BOOST_REQUIRE_MESSAGE( result.m_Ok, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );
}


BOOST_AUTO_TEST_CASE( CurrentBoardAtomicOperationsApplyIndependently )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );

    AI_CURRENT_BOARD_TOOL_RESULT first = adapter.RunCurrentBoardAtomicOperation(
            AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"request-via-1\",\"net\":\"GND\","
                 "\"position\":{\"x\":100,\"y\":200},"
                 "\"diameter\":0.6,\"drill\":0.3}" ) );
    BOOST_REQUIRE_MESSAGE( first.m_Ok, first.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );

    AI_CURRENT_BOARD_TOOL_RESULT second = adapter.RunCurrentBoardAtomicOperation(
            AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"request-via-2\",\"net\":\"GND\","
                 "\"position\":{\"x\":300,\"y\":200},"
                 "\"diameter\":0.6,\"drill\":0.3}" ) );

    BOOST_REQUIRE_MESSAGE( second.m_Ok, second.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 2 );
}


BOOST_AUTO_TEST_CASE( CurrentBoardAtomicOperationRejectsBusyEditor )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    adapter.SetApiCommandAcceptanceGate(
            []( wxString& aError )
            {
                aError = wxS( "PCB editor is busy with an interactive tool." );
                return false;
            } );

    AI_CURRENT_BOARD_TOOL_RESULT result =
            adapter.RunCurrentBoardAtomicOperation(
                    AI_SESSION_OPERATION_KIND::CreateVia,
                    wxS( "{\"alias\":\"blocked-via\",\"net\":\"GND\","
                         "\"position\":{\"x\":100,\"y\":200},"
                         "\"diameter\":0.6,\"drill\":0.3}" ) );

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK( boardVias( board ).empty() );
}


BOOST_AUTO_TEST_CASE( CurrentBoardUndoRequiresLiveEditorFrame )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_CURRENT_BOARD_TOOL_RESULT result = adapter.UndoCurrentBoard();

    BOOST_CHECK( !result.m_Ok );
    BOOST_CHECK_EQUAL( result.m_ErrorCode,
                       wxString( wxS( "undo_unavailable" ) ) );
    BOOST_CHECK( !result.m_Executed );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptUsesToolOwnedAtomicOperations )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_StepLabel = wxS( "create via" );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::CreateVia, wxS( "{\"alias\":\"executor-via\",\"net\":\"GND\","
                                                         "\"position\":{\"x\":100,\"y\":200},"
                                                         "\"diameter\":0.6,\"drill\":0.3}" ) } );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto                                worker = std::make_unique<SCRIPTED_PCB_PYTHON_WORKER>( workerResult );
    AI_SESSION_TOOL_CALL_HANDLER        handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );
    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ), wxS( "{\"script\":\"session.create_via("
                                                          "position={'x': 100, 'y': 200}, net='GND', "
                                                          "diameter=0.6, drill=0.3, alias='executor-via')\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK( envelope["payload"]["current_board_apply"]["status"]
                         .get<std::string>() == "applied" );
    BOOST_CHECK_GT( envelope["execution_id"].get<uint64_t>(), 0 );
}


BOOST_AUTO_TEST_CASE( ChatExecutorCanDeleteAllCurrentBoardRoutingItems )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 1000, 2000 ),
                     VECTOR2I( 3000, 2000 ) );
    addVia( board, gnd, VECTOR2I( 2500, 2000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_StepLabel = wxS( "delete routing" );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::DeleteItems, wxS( "{\"filter\":{\"type\":\"routing\"}}" ) } );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto                                worker = std::make_unique<SCRIPTED_PCB_PYTHON_WORKER>( workerResult );
    AI_SESSION_TOOL_CALL_HANDLER        handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    AI_PROVIDER_REQUEST request = pcbChatRequest();

    AI_TOOL_INVOCATION_RESULT queryResult = executor.HandleToolCall(
            request, pcbToolCall( wxS( "kisurf_query_items" ),
                                  wxS( "{\"filter\":{\"type\":\"routing\"}}" ) ) );
    BOOST_REQUIRE_MESSAGE( queryResult.m_Allowed,
                           queryResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( queryResult.m_Executed,
                           queryResult.m_ResultJson.ToStdString() );
    nlohmann::json queryEnvelope =
            nlohmann::json::parse( queryResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_EQUAL( queryEnvelope["payload"]["returned_count"].get<size_t>(), 2 );

    AI_TOOL_INVOCATION_RESULT deleteResult = executor.HandleToolCall(
            request, pcbToolCall( wxS( "kisurf_run_script" ), wxS( "{\"script\":\"session.delete_items("
                                                                   "filter={'type': 'routing'})\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( deleteResult.m_Executed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( board.Tracks().empty() );

    nlohmann::json deleteEnvelope =
            nlohmann::json::parse( deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteEnvelope["ok"].get<bool>() );
    BOOST_CHECK( deleteEnvelope["state_changed"].get<bool>() );
    BOOST_CHECK( deleteEnvelope["board_changed"].get<bool>() );
    BOOST_REQUIRE_EQUAL( deleteEnvelope["payload"]["operation_results"].size(), 1 );
    BOOST_CHECK_EQUAL( deleteEnvelope["payload"]["operation_results"][0]["resolved_items"].size(), 2 );
    BOOST_CHECK_EQUAL( deleteEnvelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "applied" );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptAppliesPythonViaArrayToCurrentBoard )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_StepLabel = wxS( "create 3x3 via array" );

    for( int row = 0; row < 3; ++row )
    {
        for( int col = 0; col < 3; ++col )
        {
            nlohmann::json args = {
                { "alias", "via-" + std::to_string( row ) + "-" + std::to_string( col ) },
                { "net", "GND" },
                { "position", { { "x", 1000 + col * 1000 },
                                { "y", 2000 + row * 1000 } } },
                { "diameter", 600000 },
                { "drill", 300000 }
            };

            workerResult.m_Operations.push_back(
                    { AI_SESSION_OPERATION_KIND::CreateVia,
                      wxString::FromUTF8( args.dump().c_str() ) } );
        }
    }

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto worker = std::make_unique<SCRIPTED_PCB_PYTHON_WORKER>( workerResult );
    SCRIPTED_PCB_PYTHON_WORKER* rawWorker = worker.get();
    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );
    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxS( "{\"script\":\"for row in range(3):\\n"
                              "    for col in range(3):\\n"
                              "        pcb.create_via(...)\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( rawWorker->m_RunCount, 1 );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 9 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["status"].get<std::string>(),
                       "script_executed" );
    BOOST_CHECK_EQUAL( envelope["payload"]["script_runtime_backend"]
                               .get<std::string>(),
                       "current_board_operation_loop" );
    BOOST_CHECK_EQUAL( envelope["payload"]["applied_operation_count"].get<size_t>(),
                       9 );
    BOOST_CHECK( !envelope["payload"].contains( "session_journal" ) );
    BOOST_CHECK_EQUAL( envelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "applied" );
    BOOST_CHECK_GT( envelope["execution_id"].get<uint64_t>(), 0 );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptReportsPartialCurrentBoardFailure )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_StepLabel = wxS( "partial failure" );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::CreateVia,
              wxS( "{\"alias\":\"first_via\",\"net\":\"GND\","
                   "\"position\":{\"x\":1000000,\"y\":2000000},"
                   "\"diameter\":600000,\"drill\":300000}" ) } );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::CreateVia,
              wxS( "{" ) } );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto worker = std::make_unique<SCRIPTED_PCB_PYTHON_WORKER>( workerResult );
    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat,
                               activityLog );
    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxS( "{\"script\":\"session.create_via(...); "
                              "session.create_via(...)\"}" ) ) );
    BOOST_CHECK( result.m_Allowed );
    BOOST_CHECK( !result.m_Executed );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["effect"].get<std::string>(),
                       "live_mutation" );
    BOOST_REQUIRE( envelope["payload"].contains( "operation_results" ) );
    BOOST_CHECK_EQUAL( envelope["payload"]["operation_results"].size(), 1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["operation_results"][0]
                               ["status"].get<std::string>(),
                       "atomic_operation_executed" );
    BOOST_CHECK_EQUAL( envelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "partially_applied" );
    BOOST_CHECK( envelope["payload"]["board_mutated"].get<bool>() );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptMoveItemsDoesNotSeedShadowBoard )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    FOOTPRINT* small = addSizedFootprint( board, gnd, wxS( "U_SMALL" ),
                                          VECTOR2I( 1000000, 1000000 ),
                                          VECTOR2I( 200000, 200000 ) );
    FOOTPRINT* medium = addSizedFootprint( board, gnd, wxS( "U_MEDIUM" ),
                                           VECTOR2I( 2000000, 1000000 ),
                                           VECTOR2I( 900000, 900000 ) );
    FOOTPRINT* large = addSizedFootprint( board, gnd, wxS( "U_LARGE" ),
                                          VECTOR2I( 3000000, 1000000 ),
                                          VECTOR2I( 1800000, 1400000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT workerResult;
    workerResult.m_Ok = true;
    workerResult.m_StepLabel = wxS( "move footprints by size" );
    const wxString moveOperationsJson = wxString::Format(
            wxS( "{\"handles\":["
                 "{\"uuid\":\"%s\",\"type\":\"footprint\",\"alias\":\"U_SMALL\"},"
                 "{\"uuid\":\"%s\",\"type\":\"footprint\",\"alias\":\"U_MEDIUM\"},"
                 "{\"uuid\":\"%s\",\"type\":\"footprint\",\"alias\":\"U_LARGE\"}],"
                 "\"target_positions\":["
                 "{\"x\":10000000,\"y\":7000000},"
                 "{\"x\":12000000,\"y\":7000000},"
                 "{\"x\":14000000,\"y\":7000000}]}" ),
            small->m_Uuid.AsString(), medium->m_Uuid.AsString(),
            large->m_Uuid.AsString() );
    workerResult.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::MoveItems,
              moveOperationsJson } );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    FAILING_SHADOW_SEEDER              seeder;
    auto worker = std::make_unique<SCRIPTED_PCB_PYTHON_WORKER>( workerResult );
    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter,
                                          nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxS( "{\"script\":\"session.move_items(...)\"}" ) ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );

    std::set<int> movedXs = { small->GetPosition().x,
                              medium->GetPosition().x,
                              large->GetPosition().x };

    BOOST_CHECK_EQUAL( movedXs.size(), 3 );
    BOOST_CHECK_EQUAL( movedXs.count( 10000000 ), 1 );
    BOOST_CHECK_EQUAL( movedXs.count( 12000000 ), 1 );
    BOOST_CHECK_EQUAL( movedXs.count( 14000000 ), 1 );
    BOOST_CHECK_EQUAL( small->GetPosition().y, 7000000 );
    BOOST_CHECK_EQUAL( medium->GetPosition().y, 7000000 );
    BOOST_CHECK_EQUAL( large->GetPosition().y, 7000000 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "applied" );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptAppliesRealPythonViaArrayToCurrentBoard )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto worker = std::make_unique<AI_PYTHON_LOCAL_WORKER>(
            wxS( "python" ), AI_PYTHON_LOCAL_WORKER::DefaultSdkRootPath() );

    BOOST_REQUIRE_MESSAGE( worker->IsConnected(),
                           worker->SdkRootPath().ToStdString() );

    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    const std::string cellText =
            "with session.step('create real 3x3 via array'):\n"
            "    for row in range(3):\n"
            "        for col in range(3):\n"
            "            session.create_via(\n"
            "                position={'x': 1000000 + col * 1000000,\n"
            "                          'y': 2000000 + row * 1000000},\n"
            "                net='GND', diameter=600000, drill=300000,\n"
            "                alias=f'real_py_via_{row}_{col}')\n";

    nlohmann::json args = { { "script", cellText },
                            { "metadata", { { "script_id", "real-python-via-array" } } } };

    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxString::FromUTF8( args.dump().c_str() ) ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );

    std::vector<PCB_VIA*> vias = boardVias( board );
    BOOST_REQUIRE_EQUAL( vias.size(), 9 );
    BOOST_CHECK( viaAtPosition( board, VECTOR2I( 1000000, 2000000 ) ) );
    BOOST_CHECK( viaAtPosition( board, VECTOR2I( 3000000, 4000000 ) ) );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["applied_operation_count"].get<size_t>(),
                       9 );
    BOOST_REQUIRE( envelope["payload"].contains( "sdk" ) );
    BOOST_CHECK( envelope["payload"]["sdk"]["name"].is_string() );
    BOOST_CHECK( !envelope["payload"]["sdk"]["name"].get<std::string>().empty() );
    BOOST_CHECK( envelope["payload"]["sdk"]["protocol"].is_string() );
    BOOST_CHECK( !envelope["payload"]["sdk"]["protocol"].get<std::string>().empty() );
    BOOST_CHECK_EQUAL( envelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "applied" );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptDeletesRoutingByFilterFromCurrentBoard )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = new NETINFO_ITEM( &board, wxS( "VCC" ), 2 );
    board.Add( gnd );
    board.Add( vcc );

    addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 1000000, 0 ) );
    addTrackSegment( board, vcc, VECTOR2I( 0, 500000 ), VECTOR2I( 1000000, 500000 ) );
    addVia( board, gnd, VECTOR2I( 250000, 250000 ) );

    BOOST_REQUIRE_EQUAL( board.Tracks().size(), 3 );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    auto worker = std::make_unique<AI_PYTHON_LOCAL_WORKER>(
            wxS( "python" ), AI_PYTHON_LOCAL_WORKER::DefaultSdkRootPath() );

    BOOST_REQUIRE_MESSAGE( worker->IsConnected(),
                           worker->SdkRootPath().ToStdString() );

    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter,
                                          nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    const std::string cellText =
            "with session.step('delete routing by filter'):\n"
            "    session.delete_items(filter={'type': 'routing'})\n";

    nlohmann::json args = { { "script", cellText },
                            { "metadata", { { "script_id", "delete-routing-by-filter" } } } };

    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxString::FromUTF8( args.dump().c_str() ) ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );
    BOOST_CHECK_EQUAL( board.Tracks().size(), 0 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_CHECK_EQUAL( envelope["payload"]["applied_operation_count"].get<size_t>(),
                       1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["current_board_apply"]["status"]
                               .get<std::string>(),
                       "applied" );
}


BOOST_AUTO_TEST_CASE( ChatExecutorRunScriptPrefetchesQueriesForFootprintSortingScript )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    FOOTPRINT* small = addSizedFootprint( board, gnd, wxS( "U_SMALL" ),
                                          VECTOR2I( 1000000, 1000000 ),
                                          VECTOR2I( 200000, 200000 ) );
    FOOTPRINT* medium = addSizedFootprint( board, gnd, wxS( "U_MEDIUM" ),
                                           VECTOR2I( 2000000, 1000000 ),
                                           VECTOR2I( 900000, 900000 ) );
    FOOTPRINT* large = addSizedFootprint( board, gnd, wxS( "U_LARGE" ),
                                          VECTOR2I( 3000000, 1000000 ),
                                          VECTOR2I( 1800000, 1400000 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    auto worker = std::make_unique<AI_PYTHON_LOCAL_WORKER>(
            wxS( "python" ), AI_PYTHON_LOCAL_WORKER::DefaultSdkRootPath() );

    BOOST_REQUIRE_MESSAGE( worker->IsConnected(),
                           worker->SdkRootPath().ToStdString() );

    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter,
                                          nullptr, &seeder );
    handler.SetDirectLiveApplyAfterMutation( true );

    AI_TOOL_REGISTRY registry;
    RegisterChatSessionRuntimeTools( registry, handler );

    AI_ACTIVITY_LOG  activityLog( 16 );
    AI_TOOL_EXECUTOR executor( registry, AI_AGENT_PROFILE_KIND::Chat, activityLog );

    const std::string cellText =
            "payload = session.query_items(filter={'type': 'footprint'})\n"
            "items = payload['items']\n"
            "ordered = sorted(items, key=lambda item: item['geometry']['area'])\n"
            "handles = [item['handle'] for item in ordered]\n"
            "targets = [\n"
            "    {'x': 10000000 + index * 2000000, 'y': 7000000}\n"
            "    for index, item in enumerate(ordered)\n"
            "]\n"
            "session.move_items(handles=handles, target_positions=targets)\n";

    nlohmann::json args = {
        { "script", cellText },
        { "metadata", { { "script_id", "sort-footprints-by-size" } } },
        { "queries",
          nlohmann::json::array(
                  { { { "kind", "query.items" },
                      { "filter", { { "type", "footprint" } } } } } ) }
    };

    AI_PROVIDER_REQUEST request = pcbChatRequest();
    AI_TOOL_INVOCATION_RESULT result = executor.HandleToolCall(
            request,
            pcbToolCall( wxS( "kisurf_run_script" ),
                         wxString::FromUTF8( args.dump().c_str() ) ) );

    BOOST_REQUIRE_MESSAGE( result.m_Allowed, result.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_MESSAGE( result.m_Executed, result.m_ResultJson.ToStdString() );
    BOOST_CHECK( !handler.ActiveSession() );

    BOOST_CHECK_EQUAL( small->GetPosition().x, 10000000 );
    BOOST_CHECK_EQUAL( small->GetPosition().y, 7000000 );
    BOOST_CHECK_EQUAL( medium->GetPosition().x, 12000000 );
    BOOST_CHECK_EQUAL( medium->GetPosition().y, 7000000 );
    BOOST_CHECK_EQUAL( large->GetPosition().x, 14000000 );
    BOOST_CHECK_EQUAL( large->GetPosition().y, 7000000 );

    nlohmann::json envelope =
            nlohmann::json::parse( result.m_ResultJson.ToStdString() );
    BOOST_CHECK( envelope["ok"].get<bool>() );
    BOOST_CHECK( envelope["state_changed"].get<bool>() );
    BOOST_CHECK( envelope["board_changed"].get<bool>() );
    BOOST_REQUIRE( envelope["payload"].contains( "prefetched_queries" ) );
    BOOST_REQUIRE_EQUAL( envelope["payload"]["prefetched_queries"].size(), 1 );
    BOOST_CHECK_EQUAL( envelope["payload"]["prefetched_queries"][0]["kind"]
                               .get<std::string>(),
                       "query.items" );
    BOOST_CHECK_EQUAL( envelope["payload"]["prefetched_queries"][0]["returned_count"]
                               .get<size_t>(),
                       3 );
}


BOOST_AUTO_TEST_CASE( ChatDirectHandlerPerformsCurrentBoardCrud )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_PYTHON_SCRIPT_RESULT create;
    create.m_Ok = true;
    create.m_StepLabel = wxS( "create via" );
    create.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::CreateVia, wxS( "{\"alias\":\"crud-via\",\"net\":\"GND\","
                                                         "\"position\":{\"x\":10,\"y\":20},"
                                                         "\"diameter\":0.6,\"drill\":0.3}" ) } );

    AI_PYTHON_SCRIPT_RESULT move;
    move.m_Ok = true;
    move.m_StepLabel = wxS( "move via" );
    move.m_Operations.push_back( { AI_SESSION_OPERATION_KIND::MoveItems, wxS( "{\"handles\":[\"crud-via\"],"
                                                                              "\"delta\":{\"x\":1,\"y\":2}}" ) } );

    AI_PYTHON_SCRIPT_RESULT remove;
    remove.m_Ok = true;
    remove.m_StepLabel = wxS( "delete via" );
    remove.m_Operations.push_back(
            { AI_SESSION_OPERATION_KIND::DeleteItems, wxS( "{\"filter\":{\"type\":\"via\",\"net\":\"GND\"}}" ) } );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    auto                                worker =
            std::make_unique<QUEUED_PCB_PYTHON_WORKER>( std::vector<AI_PYTHON_SCRIPT_RESULT>{ create, move, remove } );
    AI_SESSION_TOOL_CALL_HANDLER handler( std::move( worker ), &adapter );
    handler.SetDirectLiveApplyAfterMutation( true );
    AI_PROVIDER_REQUEST request = pcbChatRequest();

    AI_TOOL_INVOCATION_RESULT createResult =
            handler.HandleToolCall( request, pcbToolCall( wxS( "kisurf_run_script" ),
                                                          wxS( "{\"script\":\"session.create_via("
                                                               "position={'x': 10, 'y': 20}, net='GND', "
                                                               "diameter=0.6, drill=0.3, alias='crud-via')\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( createResult.m_Allowed,
                           createResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( createResult.m_Executed );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );
    const VECTOR2I originalPosition = boardVias( board ).front()->GetPosition();

    AI_TOOL_INVOCATION_RESULT queryResult = handler.HandleToolCall(
            request, pcbToolCall( wxS( "kisurf_query_items" ),
                                  wxS( "{\"filter\":{\"type\":\"via\","
                                       "\"net\":\"GND\"}}" ) ) );
    BOOST_REQUIRE_MESSAGE( queryResult.m_Allowed,
                           queryResult.m_ResultJson.ToStdString() );
    nlohmann::json queryPayload = toolPayload( queryResult );
    BOOST_REQUIRE_EQUAL( queryPayload["returned_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( queryPayload["items"][0]["alias"].get<std::string>(),
                       "crud-via" );

    AI_TOOL_INVOCATION_RESULT moveResult =
            handler.HandleToolCall( request, pcbToolCall( wxS( "kisurf_run_script" ),
                                                          wxS( "{\"script\":\"session.move_items("
                                                               "handles=['crud-via'], delta={'x': 1, 'y': 2})\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( moveResult.m_Allowed,
                           moveResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( moveResult.m_Executed );
    BOOST_REQUIRE_EQUAL( boardVias( board ).size(), 1 );
    BOOST_CHECK( boardVias( board ).front()->GetPosition() != originalPosition );

    AI_TOOL_INVOCATION_RESULT deleteResult = handler.HandleToolCall(
            request, pcbToolCall( wxS( "kisurf_run_script" ), wxS( "{\"script\":\"session.delete_items("
                                                                   "filter={'type': 'via', 'net': 'GND'})\"}" ) ) );
    BOOST_REQUIRE_MESSAGE( deleteResult.m_Allowed,
                           deleteResult.m_ResultJson.ToStdString() );
    BOOST_CHECK( deleteResult.m_Executed );
    BOOST_CHECK( boardVias( board ).empty() );
    BOOST_CHECK( !handler.ActiveSession() );
}


BOOST_AUTO_TEST_CASE( NativeValidationServiceRunsDrcLiteOnBoardDrcEngine )
{
    BOARD board;
    BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
    bds.m_DRCEngine->InitEngine( wxFileName() );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "native validation" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    const wxString args = wxS( "{\"scope\":\"session\",\"level\":\"drc_lite\"}" );
    AI_ATOMIC_EXECUTION_RESULT commonValidation =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::RunValidation, args );
    BOOST_REQUIRE( commonValidation.m_Ok );

    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validationService( board );
    AI_SESSION_VALIDATION_RESULT nativeValidation =
            validationService.RunValidation( session, args,
                                             commonValidation.m_ResultJson );

    BOOST_REQUIRE( nativeValidation.m_Ok );
    nlohmann::json payload =
            nlohmann::json::parse( nativeValidation.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["validation"]["native_backend"].get<std::string>(),
                       "pcbnew.drc_engine" );
    BOOST_CHECK_EQUAL( payload["validation"]["validated_state"].get<std::string>(),
                       "live_board" );
    BOOST_CHECK( payload["validation"]["preview_state_exact"].get<bool>() );
    BOOST_CHECK( payload["validation"]["accept_validation_sufficient"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["validation"]["accept_validation_reason"].get<std::string>(),
                       "native_drc_matches_preview_state" );
    BOOST_CHECK_EQUAL( payload["validation"]["session_mutation_count"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL( payload["validation"]["status"].get<std::string>(),
                       "native_checked" );
    BOOST_CHECK_EQUAL( payload["validation"]["issue_count"].get<size_t>(),
                       payload["validation"]["issues"].size() );
    BOOST_CHECK( payload["validation"]["warnings"].empty() );
}


BOOST_AUTO_TEST_CASE( NativeValidationServiceProviderUsesCurrentBoardAtRunTime )
{
    BOARD firstBoard;
    BOARD secondBoard;
    BOARD* currentBoard = &firstBoard;

    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validationService(
            [&currentBoard]() { return currentBoard; } );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "native validation provider" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    const wxString args = wxS( "{\"scope\":\"session\",\"level\":\"drc_lite\"}" );
    AI_ATOMIC_EXECUTION_RESULT commonValidation =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::RunValidation, args );
    BOOST_REQUIRE( commonValidation.m_Ok );

    currentBoard = &secondBoard;

    AI_SESSION_VALIDATION_RESULT nativeValidation =
            validationService.RunValidation( session, args,
                                             commonValidation.m_ResultJson );

    BOOST_REQUIRE( nativeValidation.m_Ok );
    nlohmann::json payload =
            nlohmann::json::parse( nativeValidation.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["validation"]["native_backend"].get<std::string>(),
                       "pcbnew.drc_engine" );
    BOOST_CHECK_EQUAL( payload["validation"]["status"].get<std::string>(),
                       "native_checked" );
}


BOOST_AUTO_TEST_CASE( NativeValidationServiceProjectsDrcIssueItemBboxes )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    NETINFO_ITEM* vcc = new NETINFO_ITEM( &board, wxS( "VCC" ), 2 );
    board.Add( gnd );
    board.Add( vcc );

    PCB_TRACK* gndTrack =
            addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 1000000, 0 ) );
    PCB_TRACK* vccTrack =
            addTrackSegment( board, vcc, VECTOR2I( 0, 0 ), VECTOR2I( 1000000, 0 ) );

    BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
    bds.m_DRCEngine->InitEngine( wxFileName() );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "native bbox validation" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    const wxString args = wxS( "{\"scope\":\"board\",\"level\":\"full_drc\"}" );
    AI_ATOMIC_EXECUTION_RESULT commonValidation =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::RunValidation, args );
    BOOST_REQUIRE( commonValidation.m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validationService( board );
    AI_SESSION_VALIDATION_RESULT nativeValidation =
            validationService.RunValidation( session, args,
                                             commonValidation.m_ResultJson );

    BOOST_REQUIRE( nativeValidation.m_Ok );
    nlohmann::json payload =
            nlohmann::json::parse( nativeValidation.m_ResultJson.ToStdString() );
    BOOST_REQUIRE_GT( payload["validation"]["issue_count"].get<size_t>(), 0 );

    bool foundItemIssue = false;

    for( const nlohmann::json& issue : payload["validation"]["issues"] )
    {
        if( !issue.contains( "main_item_uuid" ) )
            continue;

        wxUnusedVar( gndTrack );
        wxUnusedVar( vccTrack );

        foundItemIssue = true;
        BOOST_REQUIRE( issue.contains( "main_item_bbox" ) );
        BOOST_CHECK( issue["main_item_bbox"].contains( "x" ) );
        BOOST_CHECK( issue["main_item_bbox"].contains( "y" ) );
        BOOST_CHECK( issue["main_item_bbox"].contains( "width" ) );
        BOOST_CHECK( issue["main_item_bbox"].contains( "height" ) );

        BOOST_REQUIRE( issue.contains( "world_bounds" ) );
        BOOST_CHECK( issue["world_bounds"].contains( "left" ) );
        BOOST_CHECK( issue["world_bounds"].contains( "top" ) );
        BOOST_CHECK( issue["world_bounds"].contains( "right" ) );
        BOOST_CHECK( issue["world_bounds"].contains( "bottom" ) );

        if( issue.contains( "aux_item_uuid" ) )
        {
            BOOST_REQUIRE( issue.contains( "aux_item_bbox" ) );
            BOOST_CHECK( issue["aux_item_bbox"].contains( "x" ) );
            BOOST_CHECK( issue["aux_item_bbox"].contains( "y" ) );
            BOOST_CHECK( issue["aux_item_bbox"].contains( "width" ) );
            BOOST_CHECK( issue["aux_item_bbox"].contains( "height" ) );
        }

        break;
    }

    BOOST_CHECK( foundItemIssue );
}


BOOST_AUTO_TEST_CASE( NativeValidationServiceRunsDrcOnPreviewBoardWhenSessionHasMutations )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    BOARD_DESIGN_SETTINGS& bds = board.GetDesignSettings();
    bds.m_DRCEngine = std::make_shared<DRC_ENGINE>( &board, &bds );
    bds.m_DRCEngine->InitEngine( wxFileName() );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t mutationStep = session.BeginStep( wxS( "session mutation" ) );
    BOOST_REQUIRE_NE( mutationStep, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateVia,
            wxS( "{\"alias\":\"preview-only-via\",\"net\":\"GND\","
                 "\"diameter\":600000,\"drill\":300000,"
                 "\"position\":{\"x\":25,\"y\":50}}" ) )
                           .m_Ok );

    const wxString args = wxS( "{\"scope\":\"session\",\"level\":\"drc_lite\"}" );
    AI_ATOMIC_EXECUTION_RESULT commonValidation =
            AI_ATOMIC_OPERATION_EXECUTOR::Execute(
                    session, AI_SESSION_OPERATION_KIND::RunValidation, args );
    BOOST_REQUIRE( commonValidation.m_Ok );

    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE validationService( board );
    AI_SESSION_VALIDATION_RESULT nativeValidation =
            validationService.RunValidation( session, args,
                                             commonValidation.m_ResultJson );

    BOOST_REQUIRE( nativeValidation.m_Ok );
    nlohmann::json payload =
            nlohmann::json::parse( nativeValidation.m_ResultJson.ToStdString() );
    BOOST_CHECK_EQUAL( payload["validation"]["native_backend"].get<std::string>(),
                       "pcbnew.drc_engine" );
    BOOST_CHECK_EQUAL( payload["validation"]["validated_state"].get<std::string>(),
                       "preview_board" );
    BOOST_CHECK( payload["validation"]["preview_state_exact"].get<bool>() );
    BOOST_CHECK( payload["validation"]["accept_validation_sufficient"].get<bool>() );
    BOOST_CHECK_EQUAL( payload["validation"]["accept_validation_reason"].get<std::string>(),
                       "native_drc_matches_preview_state" );
    BOOST_CHECK_EQUAL( payload["validation"]["session_mutation_count"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( boardVias( board ).size(), 0 );
}


BOOST_AUTO_TEST_CASE( UnavailableFixedRoutingStateCannotPassPreviewBoardValidation )
{
    BOARD board;
    board.Add( new NETINFO_ITEM( &board, wxS( "GND" ), 1 ) );
    AI_EXECUTION_SESSION session = makeSession();
    auto step = session.BeginStep( wxS( "fix path" ) );
    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateTrackSegment,
            wxS( R"({"net":"GND","layer":"F.Cu","width":150000,"start":{"x":0,"y":0},"end":{"x":2000000,"y":0}})" ) ).m_Ok );
    session.EndStep( step );
    bool called = false;
    KISURF_AI_PCB_SESSION_VALIDATION_SERVICE service( [&]() { return &board; },
            [&]( BOARD& copy, wxString& error )
            {
                BOOST_CHECK( &copy != &board );
                called = true;
                error = wxS( "Fixed route state unavailable." );
                return false;
            } );
    auto result = service.RunValidation( session, wxS( R"({"level":"full_drc"})" ), wxS( "{}" ) );
    const auto validation = nlohmann::json::parse( result.m_ResultJson.ToStdString() ).at( "validation" );
    BOOST_CHECK( called );
    BOOST_CHECK( !validation.at( "preview_state_exact" ).get<bool>() );
    BOOST_CHECK( !validation.at( "accept_validation_sufficient" ).get<bool>() );
    BOOST_CHECK( board.Tracks().empty() );
}


BOOST_AUTO_TEST_CASE( ShadowSeederReconstructsLiveBoardItems )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );
    addVia( board, gnd, VECTOR2I( 200, 300 ) );
    addZone( board, gnd );
    addShape( board );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    nlohmann::json summary =
            nlohmann::json::parse( session.ShadowBoard().QueryBoardSummary().ToStdString() );
    BOOST_CHECK_EQUAL( summary["items_total"].get<size_t>(), 4 );
    BOOST_CHECK_EQUAL( summary["vias"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["track_segments"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["zones"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["shapes"].get<size_t>(), 1 );

    std::vector<AI_SHADOW_ITEM> tracks =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_REQUIRE_EQUAL( tracks.size(), 1 );
    BOOST_CHECK( tracks.front().m_Metadata.count( wxS( "live_uuid" ) ) == 1 );
}


BOOST_AUTO_TEST_CASE( ShadowSeederProviderUsesCurrentBoardAtSeedTime )
{
    BOARD firstBoard;
    NETINFO_ITEM* firstGnd = new NETINFO_ITEM( &firstBoard, wxS( "GND" ), 1 );
    firstBoard.Add( firstGnd );
    addTrackSegment( firstBoard, firstGnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );

    BOARD secondBoard;
    NETINFO_ITEM* secondGnd = new NETINFO_ITEM( &secondBoard, wxS( "GND" ), 1 );
    secondBoard.Add( secondGnd );
    addFootprintWithPad( secondBoard, secondGnd );

    BOARD* currentBoard = &firstBoard;
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder(
            [&currentBoard]() { return currentBoard; } );

    AI_EXECUTION_SESSION firstSession = makeSession();
    seeder.Seed( firstSession );
    BOOST_CHECK_EQUAL( firstSession.ShadowBoard().LiveItemCountByType(
                               wxS( "track_segment" ) ),
                       1 );
    BOOST_CHECK_EQUAL( firstSession.ShadowBoard().LiveItemCountByType(
                               wxS( "footprint" ) ),
                       0 );

    currentBoard = &secondBoard;

    AI_EXECUTION_SESSION secondSession = makeSession();
    seeder.Seed( secondSession );
    BOOST_CHECK_EQUAL( secondSession.ShadowBoard().LiveItemCountByType(
                               wxS( "track_segment" ) ),
                       0 );
    BOOST_CHECK_EQUAL( secondSession.ShadowBoard().LiveItemCountByType(
                               wxS( "footprint" ) ),
                       1 );
    BOOST_CHECK_EQUAL( secondSession.ShadowBoard().LiveItemCountByType(
                               wxS( "pad" ) ),
                       1 );
}


BOOST_AUTO_TEST_CASE( ShadowSeederProviderHandlesTemporarilyUnavailableBoard )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );

    BOARD* currentBoard = nullptr;
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder(
            [&currentBoard]() { return currentBoard; } );

    AI_EXECUTION_SESSION unavailableSession = makeSession();
    seeder.Seed( unavailableSession );
    BOOST_CHECK_EQUAL( unavailableSession.ShadowBoard().QueryItems().size(), 0 );

    currentBoard = &board;

    AI_EXECUTION_SESSION restoredSession = makeSession();
    seeder.Seed( restoredSession );
    BOOST_CHECK_EQUAL( restoredSession.ShadowBoard().LiveItemCountByType(
                               wxS( "track_segment" ) ),
                       1 );
}


BOOST_AUTO_TEST_CASE( ShadowSeederCanSkipFootprintsForLiveUiGenericSeed )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );
    addFootprintWithPad( board, gnd );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder(
            [&board]() { return &board; },
            KISURF_AI_PCB_SESSION_SHADOW_SEEDER::SEED_OPTIONS{ false } );
    seeder.Seed( session );

    nlohmann::json summary =
            nlohmann::json::parse( session.ShadowBoard().QueryBoardSummary().ToStdString() );
    BOOST_CHECK_EQUAL( summary["track_segments"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["footprints"].get<size_t>(), 0 );
    BOOST_CHECK_EQUAL( summary["pads"].get<size_t>(), 0 );
}


BOOST_AUTO_TEST_CASE( ShadowSeederMarksSelectedLiveBoardItems )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    PCB_VIA* selectedVia = addVia( board, gnd, VECTOR2I( 200, 300 ) );
    addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );
    selectedVia->SetSelected();

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> selectedItems =
            session.ShadowBoard().QueryItems( wxS( "{\"selection\":true}" ) );

    BOOST_REQUIRE_EQUAL( selectedItems.size(), 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Type, wxString( wxS( "via" ) ) );
    BOOST_REQUIRE( selectedItems.front().m_Metadata.count( wxS( "selected" ) ) == 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Metadata.at( wxS( "selected" ) ),
                       wxString( wxS( "true" ) ) );
}


BOOST_AUTO_TEST_CASE( ShadowSeederReconstructsSelectedPads )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    PAD* selectedPad = addFootprintPad( board, gnd );
    selectedPad->GetParentFootprint()->SetValue( wxS( "MCU" ) );
    selectedPad->SetSelected();

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> selectedItems =
            session.ShadowBoard().QueryItems( wxS( "{\"selection\":true}" ) );

    BOOST_REQUIRE_EQUAL( selectedItems.size(), 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Type, wxString( wxS( "pad" ) ) );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Net, wxString( wxS( "GND" ) ) );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Layer, wxString( wxS( "F.Cu" ) ) );
    BOOST_REQUIRE( selectedItems.front().m_Metadata.count( wxS( "footprint_reference" ) ) == 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Metadata.at( wxS( "footprint_reference" ) ),
                       wxString( wxS( "U1" ) ) );
    BOOST_REQUIRE( selectedItems.front().m_Metadata.count( wxS( "footprint_value" ) ) == 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Metadata.at( wxS( "footprint_value" ) ),
                       wxString( wxS( "MCU" ) ) );
    BOOST_REQUIRE( selectedItems.front().m_Metadata.count( wxS( "pad_number" ) ) == 1 );
    BOOST_CHECK_EQUAL( selectedItems.front().m_Metadata.at( wxS( "pad_number" ) ),
                       wxString( wxS( "1" ) ) );
    BOOST_REQUIRE( selectedItems.front().m_Metadata.count( wxS( "live_uuid" ) ) == 1 );

    std::vector<AI_SHADOW_ITEM> pads =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"pad\",\"net\":\"GND\"}" ) );
    BOOST_REQUIRE_EQUAL( pads.size(), 1 );
    BOOST_CHECK_EQUAL( pads.front().m_Alias, selectedItems.front().m_Alias );

    nlohmann::json summary =
            nlohmann::json::parse( session.ShadowBoard().QueryBoardSummary().ToStdString() );
    BOOST_CHECK_EQUAL( summary["footprints"].get<size_t>(), 1 );
    BOOST_CHECK_EQUAL( summary["pads"].get<size_t>(), 1 );
}


BOOST_AUTO_TEST_CASE( ShadowSeederExposesFootprintIdentityFacts )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    FOOTPRINT* footprint = addFootprintWithPad( board, gnd );
    footprint->SetReference( wxS( "U7" ) );
    footprint->SetValue( wxS( "LDO-3V3" ) );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> footprints =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"footprint\"}" ) );
    BOOST_REQUIRE_EQUAL( footprints.size(), 1 );

    nlohmann::json geometry =
            nlohmann::json::parse( footprints.front().m_GeometryJson.ToStdString() );
    BOOST_CHECK_EQUAL( geometry["reference"].get<std::string>(), "U7" );
    BOOST_CHECK_EQUAL( geometry["value"].get<std::string>(), "LDO-3V3" );

    BOOST_REQUIRE( footprints.front().m_Metadata.count( wxS( "footprint_reference" ) ) == 1 );
    BOOST_REQUIRE( footprints.front().m_Metadata.count( wxS( "footprint_value" ) ) == 1 );
    BOOST_CHECK_EQUAL( footprints.front().m_Metadata.at( wxS( "footprint_reference" ) ),
                       wxString( wxS( "U7" ) ) );
    BOOST_CHECK_EQUAL( footprints.front().m_Metadata.at( wxS( "footprint_value" ) ),
                       wxString( wxS( "LDO-3V3" ) ) );
}


BOOST_AUTO_TEST_CASE( ShadowSeederExposesFootprintPlacementStateFacts )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    FOOTPRINT* placedFootprint = addFootprintWithPad( board, gnd );
    placedFootprint->SetReference( wxS( "U1" ) );
    placedFootprint->SetIsPlaced( true );

    FOOTPRINT* unplacedFootprint = addFootprintWithPad( board, gnd );
    unplacedFootprint->SetReference( wxS( "U2" ) );
    unplacedFootprint->SetIsPlaced( false );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> unplacedFootprints =
            session.ShadowBoard().QueryItems(
                    wxS( "{\"type\":\"footprint\","
                         "\"metadata\":{\"is_placed\":\"false\"}}" ) );

    BOOST_REQUIRE_EQUAL( unplacedFootprints.size(), 1 );
    BOOST_CHECK_EQUAL(
            unplacedFootprints.front().m_Metadata.at( wxS( "footprint_reference" ) ),
            wxString( wxS( "U2" ) ) );
    BOOST_CHECK_EQUAL( unplacedFootprints.front().m_Metadata.at( wxS( "is_placed" ) ),
                       wxString( wxS( "false" ) ) );

    nlohmann::json geometry =
            nlohmann::json::parse( unplacedFootprints.front().m_GeometryJson.ToStdString() );
    BOOST_CHECK_EQUAL( geometry["is_placed"].get<bool>(), false );
}


BOOST_AUTO_TEST_CASE( ShadowSeederExposesPadsWhenParentFootprintIsSelected )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    FOOTPRINT* selectedFootprint = addFootprintWithPad( board, gnd );
    selectedFootprint->SetSelected();

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> selectedItems =
            session.ShadowBoard().QueryItems( wxS( "{\"selection\":true}" ) );

    BOOST_REQUIRE_EQUAL( selectedItems.size(), 2 );

    const AI_SHADOW_ITEM* footprintItem = nullptr;
    const AI_SHADOW_ITEM* padItem = nullptr;

    for( const AI_SHADOW_ITEM& item : selectedItems )
    {
        if( item.m_Type == wxS( "footprint" ) )
            footprintItem = &item;
        else if( item.m_Type == wxS( "pad" ) )
            padItem = &item;
    }

    BOOST_REQUIRE( footprintItem );
    BOOST_REQUIRE( padItem );
    BOOST_CHECK_EQUAL( footprintItem->m_Metadata.at( wxS( "selected" ) ),
                       wxString( wxS( "true" ) ) );
    BOOST_CHECK_EQUAL( padItem->m_Metadata.at( wxS( "selected" ) ),
                       wxString( wxS( "true" ) ) );
    BOOST_REQUIRE( padItem->m_Metadata.count( wxS( "selection_inherited_from" ) ) == 1 );
    BOOST_CHECK_EQUAL( padItem->m_Metadata.at( wxS( "selection_inherited_from" ) ),
                       selectedFootprint->m_Uuid.AsString() );
    BOOST_REQUIRE( padItem->m_Metadata.count( wxS( "selection_inherited_from_type" ) ) == 1 );
    BOOST_CHECK_EQUAL( padItem->m_Metadata.at( wxS( "selection_inherited_from_type" ) ),
                       wxString( wxS( "footprint" ) ) );
    BOOST_CHECK_EQUAL( padItem->m_Metadata.at( wxS( "footprint_reference" ) ),
                       wxString( wxS( "U1" ) ) );
    BOOST_CHECK_EQUAL( padItem->m_Metadata.at( wxS( "pad_number" ) ),
                       wxString( wxS( "1" ) ) );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesGeometryPatchToSeededLiveTrack )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    PCB_TRACK* track = addTrackSegment( board, gnd, VECTOR2I( 0, 0 ), VECTOR2I( 100, 0 ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> tracks =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"track_segment\"}" ) );
    BOOST_REQUIRE_EQUAL( tracks.size(), 1 );

    const uint64_t stepId = session.BeginStep( wxS( "patch seeded track" ) );
    BOOST_REQUIRE_NE( stepId, 0 );
    nlohmann::json handle = {
        { "session_id", tracks.front().m_Handle.m_SessionId },
        { "handle_id", tracks.front().m_Handle.m_HandleId },
        { "generation", tracks.front().m_Handle.m_Generation }
    };
    nlohmann::json args = {
        { "handle", handle },
        { "geometry_patch", { { "end", { { "x", 500 }, { "y", 600 } } },
                              { "width", 150000 } } }
    };
    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
            wxString::FromUTF8( args.dump().c_str() ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK_EQUAL( track->GetEnd().x, 500 );
    BOOST_CHECK_EQUAL( track->GetEnd().y, 600 );
    BOOST_CHECK_EQUAL( track->GetWidth(), 150000 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesOrientationPropertyToSeededLiveFootprint )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    FOOTPRINT* footprint = addFootprintWithPad( board, gnd );
    footprint->SetOrientation( EDA_ANGLE( 0.0, DEGREES_T ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> footprints =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"footprint\"}" ) );
    BOOST_REQUIRE_EQUAL( footprints.size(), 1 );

    const uint64_t stepId = session.BeginStep( wxS( "rotate seeded footprint" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    nlohmann::json handle = {
        { "session_id", footprints.front().m_Handle.m_SessionId },
        { "handle_id", footprints.front().m_Handle.m_HandleId },
        { "generation", footprints.front().m_Handle.m_Generation }
    };
    nlohmann::json args = {
        { "handle", handle },
        { "typed_props", { { "orientation_degrees", 90.0 } } }
    };

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::SetItemProperties,
            wxString::FromUTF8( args.dump().c_str() ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK_CLOSE( footprint->GetOrientation().AsDegrees(), 90.0, 1e-6 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesSidePropertyToSeededLiveFootprint )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    FOOTPRINT* footprint = addFootprintWithPad( board, gnd );
    footprint->SetLayer( F_Cu );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> footprints =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"footprint\"}" ) );
    BOOST_REQUIRE_EQUAL( footprints.size(), 1 );

    const uint64_t stepId = session.BeginStep( wxS( "flip seeded footprint" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    nlohmann::json handle = {
        { "session_id", footprints.front().m_Handle.m_SessionId },
        { "handle_id", footprints.front().m_Handle.m_HandleId },
        { "generation", footprints.front().m_Handle.m_Generation }
    };
    nlohmann::json args = {
        { "handle", handle },
        { "typed_props", { { "side", "B.Cu" } } }
    };

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::SetItemProperties,
            wxString::FromUTF8( args.dump().c_str() ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK_EQUAL( footprint->GetLayer(), B_Cu );
    BOOST_CHECK( footprint->IsFlipped() );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesIdentityPropertiesToSeededLiveFootprint )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );
    FOOTPRINT* footprint = addFootprintWithPad( board, gnd );
    footprint->SetReference( wxS( "U1" ) );
    footprint->SetValue( wxS( "MCU" ) );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    KISURF_AI_PCB_SESSION_SHADOW_SEEDER seeder( board );
    seeder.Seed( session );

    std::vector<AI_SHADOW_ITEM> footprints =
            session.ShadowBoard().QueryItems( wxS( "{\"type\":\"footprint\"}" ) );
    BOOST_REQUIRE_EQUAL( footprints.size(), 1 );

    const uint64_t stepId = session.BeginStep( wxS( "rename seeded footprint" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    nlohmann::json handle = {
        { "session_id", footprints.front().m_Handle.m_SessionId },
        { "handle_id", footprints.front().m_Handle.m_HandleId },
        { "generation", footprints.front().m_Handle.m_Generation }
    };
    nlohmann::json args = {
        { "handle", handle },
        { "typed_props", { { "reference", "U42" }, { "value", "STM32F4" } } }
    };

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::SetItemProperties,
            wxString::FromUTF8( args.dump().c_str() ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK_EQUAL( footprint->GetReference(), wxString( wxS( "U42" ) ) );
    BOOST_CHECK_EQUAL( footprint->GetValue(), wxString( wxS( "STM32F4" ) ) );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesLayerSetToCreatedZone )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "create multilayer zone" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateZone,
            wxS( "{\"alias\":\"gnd-zone\",\"net\":\"GND\",\"layer_set\":[\"F.Cu\"],"
                 "\"outline\":{\"points\":[{\"x\":0,\"y\":0},{\"x\":1000,\"y\":0},"
                 "{\"x\":1000,\"y\":1000},{\"x\":0,\"y\":1000}]}}" ) )
                           .m_Ok );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::SetItemLayer,
            wxS( "{\"handle\":\"gnd-zone\",\"layer_set\":[\"F.Cu\",\"B.Cu\"]}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );

    LSET layers = board.Zones().front()->GetLayerSet();
    BOOST_CHECK( layers.test( F_Cu ) );
    BOOST_CHECK( layers.test( B_Cu ) );
}


BOOST_AUTO_TEST_CASE( AcceptReplayCreatesCircleShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "create circle shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"keepout-marker\",\"shape_type\":\"circle\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,"
                 "\"geometry\":{\"center\":{\"x\":1000,\"y\":2000},"
                 "\"radius\":350000}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::CIRCLE );
    BOOST_CHECK_EQUAL( shape->GetCenter().x, 1000 );
    BOOST_CHECK_EQUAL( shape->GetCenter().y, 2000 );
    BOOST_CHECK_EQUAL( shape->GetRadius(), 350000 );
    BOOST_CHECK_EQUAL( shape->GetWidth(), 50000 );
    BOOST_CHECK_EQUAL( shape->GetLayer(), F_SilkS );
}


BOOST_AUTO_TEST_CASE( AcceptReplayCreatesArcShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "create arc shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"arc-marker\",\"shape_type\":\"arc\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,"
                 "\"geometry\":{\"start\":{\"x\":0,\"y\":0},"
                 "\"mid\":{\"x\":50,\"y\":100},"
                 "\"end\":{\"x\":100,\"y\":0}}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::ARC );
    BOOST_CHECK( shape->EndsSwapped() );
    BOOST_CHECK_EQUAL( shape->GetStart().x, 100 );
    BOOST_CHECK_EQUAL( shape->GetStart().y, 0 );
    BOOST_CHECK_EQUAL( shape->GetArcMid().x, 50 );
    BOOST_CHECK_LE( std::abs( shape->GetArcMid().y - 100 ), 1 );
    BOOST_CHECK_EQUAL( shape->GetEnd().x, 0 );
    BOOST_CHECK_EQUAL( shape->GetEnd().y, 0 );
    BOOST_CHECK_EQUAL( shape->GetWidth(), 50000 );
    BOOST_CHECK_EQUAL( shape->GetLayer(), F_SilkS );
}


BOOST_AUTO_TEST_CASE( AcceptReplayCreatesPolygonShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "create polygon shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"poly-marker\",\"shape_type\":\"polygon\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,\"fill\":true,"
                 "\"geometry\":{\"points\":[{\"x\":0,\"y\":0},"
                 "{\"x\":100,\"y\":0},{\"x\":100,\"y\":100},"
                 "{\"x\":0,\"y\":100}]}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::POLY );
    BOOST_CHECK_EQUAL( shape->GetWidth(), 50000 );
    BOOST_CHECK_EQUAL( shape->GetLayer(), F_SilkS );
    BOOST_CHECK( shape->IsSolidFill() );
    BOOST_REQUIRE_EQUAL( shape->GetPolyShape().OutlineCount(), 1 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).PointCount(), 4 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).CPoint( 2 ).x, 100 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).CPoint( 2 ).y, 100 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesGeometryPatchToCreatedCircleShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "reshape circle shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"circle-marker\",\"shape_type\":\"circle\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,"
                 "\"geometry\":{\"center\":{\"x\":10,\"y\":20},\"radius\":30}}" ) )
                           .m_Ok );
    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
            wxS( "{\"handle\":\"circle-marker\","
                 "\"geometry_patch\":{\"center\":{\"x\":40,\"y\":50},\"radius\":60}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::CIRCLE );
    BOOST_CHECK_EQUAL( shape->GetStart().x, 40 );
    BOOST_CHECK_EQUAL( shape->GetStart().y, 50 );
    BOOST_CHECK_EQUAL( shape->GetEnd().x, 100 );
    BOOST_CHECK_EQUAL( shape->GetEnd().y, 50 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesGeometryPatchToCreatedArcShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "reshape arc shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"arc-marker\",\"shape_type\":\"arc\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,"
                 "\"geometry\":{\"start\":{\"x\":0,\"y\":0},"
                 "\"mid\":{\"x\":50,\"y\":100},\"end\":{\"x\":100,\"y\":0}}}" ) )
                           .m_Ok );
    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
            wxS( "{\"handle\":\"arc-marker\","
                 "\"geometry_patch\":{\"start\":{\"x\":10,\"y\":0},"
                 "\"mid\":{\"x\":60,\"y\":120},\"end\":{\"x\":110,\"y\":0}}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::ARC );
    BOOST_CHECK( shape->EndsSwapped() );
    BOOST_CHECK_EQUAL( shape->GetStart().x, 110 );
    BOOST_CHECK_EQUAL( shape->GetStart().y, 0 );
    BOOST_CHECK_EQUAL( shape->GetArcMid().x, 60 );
    BOOST_CHECK_LE( std::abs( shape->GetArcMid().y - 120 ), 1 );
    BOOST_CHECK_EQUAL( shape->GetEnd().x, 10 );
    BOOST_CHECK_EQUAL( shape->GetEnd().y, 0 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesGeometryPatchToCreatedPolygonShape )
{
    BOARD board;
    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "reshape polygon shape" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateShape,
            wxS( "{\"alias\":\"poly-marker\",\"shape_type\":\"polygon\","
                 "\"layer\":\"F.SilkS\",\"width\":50000,\"fill\":true,"
                 "\"geometry\":{\"points\":[{\"x\":0,\"y\":0},"
                 "{\"x\":100,\"y\":0},{\"x\":100,\"y\":100},"
                 "{\"x\":0,\"y\":100}]}}" ) )
                           .m_Ok );
    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
            wxS( "{\"handle\":\"poly-marker\","
                 "\"geometry_patch\":{\"points\":[{\"x\":0,\"y\":0},"
                 "{\"x\":200,\"y\":0},{\"x\":200,\"y\":150},"
                 "{\"x\":0,\"y\":150}]}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Drawings().size(), 1 );

    PCB_SHAPE* shape = dynamic_cast<PCB_SHAPE*>( board.Drawings().front() );
    BOOST_REQUIRE( shape );
    BOOST_CHECK( shape->GetShape() == SHAPE_T::POLY );
    BOOST_REQUIRE_EQUAL( shape->GetPolyShape().OutlineCount(), 1 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).PointCount(), 4 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).CPoint( 2 ).x, 200 );
    BOOST_CHECK_EQUAL( shape->GetPolyShape().Outline( 0 ).CPoint( 2 ).y, 150 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesGeometryPatchToCreatedZoneOutline )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "reshape zone" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    AI_ATOMIC_EXECUTION_RESULT zone = AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateZone,
            wxS( "{\"alias\":\"reshaped-zone\",\"net\":\"GND\",\"layer_set\":[\"F.Cu\"],"
                 "\"outline\":{\"points\":[{\"x\":0,\"y\":0},{\"x\":1000,\"y\":0},"
                 "{\"x\":1000,\"y\":1000},{\"x\":0,\"y\":1000}]}}" ) );
    BOOST_REQUIRE( zone.m_Ok );

    AI_ATOMIC_EXECUTION_RESULT patch = AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::UpdateItemGeometry,
            wxS( "{\"handle\":\"reshaped-zone\","
                 "\"geometry_patch\":{\"points\":[{\"x\":0,\"y\":0},"
                 "{\"x\":3000,\"y\":0},{\"x\":3000,\"y\":1000},"
                 "{\"x\":0,\"y\":1000}]}}" ) );
    BOOST_REQUIRE( patch.m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );
    BOOST_REQUIRE( board.Zones().front()->Outline() );
    BOOST_REQUIRE_EQUAL( board.Zones().front()->Outline()->OutlineCount(), 1 );
    BOOST_CHECK_EQUAL( board.Zones().front()->Outline()->COutline( 0 ).CPoint( 1 ).x,
                       3000 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesZonePriorityClearanceAndFillMode )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "create configured zone" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateZone,
            wxS( "{\"alias\":\"configured-zone\",\"net\":\"GND\","
                 "\"layer_set\":[\"F.Cu\"],\"clearance\":250000,"
                 "\"priority\":7,\"fill_mode\":\"hatch_pattern\","
                 "\"outline\":{\"points\":[{\"x\":0,\"y\":0},{\"x\":2000,\"y\":0},"
                 "{\"x\":2000,\"y\":2000},{\"x\":0,\"y\":2000}]}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );

    ZONE* zone = board.Zones().front();
    BOOST_CHECK_EQUAL( zone->GetAssignedPriority(), 7u );
    BOOST_CHECK( zone->GetFillMode() == ZONE_FILL_MODE::HATCH_PATTERN );
    BOOST_REQUIRE( zone->GetLocalClearance().has_value() );
    BOOST_CHECK_EQUAL( *zone->GetLocalClearance(), 250000 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayAppliesSetItemPropertiesToCreatedZone )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "configure zone properties" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::CreateZone,
            wxS( "{\"alias\":\"props-zone\",\"net\":\"GND\",\"layer_set\":[\"F.Cu\"],"
                 "\"outline\":{\"points\":[{\"x\":0,\"y\":0},{\"x\":2000,\"y\":0},"
                 "{\"x\":2000,\"y\":2000},{\"x\":0,\"y\":2000}]}}" ) )
                           .m_Ok );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::SetItemProperties,
            wxS( "{\"handle\":\"props-zone\",\"typed_props\":{\"clearance\":125000,"
                 "\"priority\":4,\"fill_mode\":\"copper_thieving\"}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_REQUIRE_EQUAL( board.Zones().size(), 1 );

    ZONE* zone = board.Zones().front();
    BOOST_CHECK_EQUAL( zone->GetAssignedPriority(), 4u );
    BOOST_CHECK( zone->GetFillMode() == ZONE_FILL_MODE::COPPER_THIEVING );
    BOOST_REQUIRE( zone->GetLocalClearance().has_value() );
    BOOST_CHECK_EQUAL( *zone->GetLocalClearance(), 125000 );
}


BOOST_AUTO_TEST_CASE( AcceptReplayRefillsOnlyZonesIntersectingAffectedArea )
{
    BOARD board;
    NETINFO_ITEM* gnd = new NETINFO_ITEM( &board, wxS( "GND" ), 1 );
    board.Add( gnd );

    ZONE* nearZone = addZone( board, gnd, VECTOR2I( 0, 0 ) );
    ZONE* farZone = addZone( board, gnd, VECTOR2I( 100000, 100000 ) );
    nearZone->SetIsFilled( false );
    farZone->SetIsFilled( false );

    TOOL_MANAGER toolManager;
    toolManager.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );

    AI_EXECUTION_SESSION session = makeSession();
    const uint64_t stepId = session.BeginStep( wxS( "refill affected area" ) );
    BOOST_REQUIRE_NE( stepId, 0 );

    BOOST_REQUIRE( AI_ATOMIC_OPERATION_EXECUTOR::Execute(
            session, AI_SESSION_OPERATION_KIND::RefillZones,
            wxS( "{\"affected_area\":{\"x\":-100,\"y\":-100,"
                 "\"width\":2000,\"height\":2000}}" ) )
                           .m_Ok );
    session.EndStep( stepId );

    KISURF_AI_PCB_SESSION_APPLY_ADAPTER adapter( board, toolManager );
    AI_ACCEPT_APPLY_RESULT result =
            AI_ACCEPT_APPLIER::Apply( session, wxS( "board-hash-a" ),
                                      session.ContextVersion(), adapter );

    BOOST_REQUIRE( result.m_Ok );
    BOOST_CHECK( result.m_BoardMutated );
    BOOST_CHECK( nearZone->IsFilled() );
    BOOST_CHECK( !farZone->IsFilled() );
}


BOOST_AUTO_TEST_SUITE_END()
