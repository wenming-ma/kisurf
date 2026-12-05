#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_next_action_runtime.h>
#include <kisurf/ai/ai_panel_state_wx_adapter.h>
#include <kisurf/ai/ai_structured_surface_preview_adapter.h>
#include <kisurf/ai/ai_structured_surface_apply_adapter.h>

#include <cstring>
#include <grid_tricks.h>
#include <pgm_base.h>
#include <widgets/grid_editor_events.h>
#include <nlohmann/json.hpp>
#include <wx/app.h>
#include <wx/dcmemory.h>
#include <wx/frame.h>
#include <wx/image.h>

wxIMPLEMENT_APP_NO_MAIN( wxApp );

int main( int argc, char** argv )
{
    wxInitializer wx;
    if( !wx.IsOk() )
        return 1;

    struct GRID_TEST_PROGRAM : PGM_BASE
    {
        void MacOpenFile( const wxString& ) override {}
    } program;
    SetPgm( &program );
    const int result = boost::unit_test::unit_test_main( +[] { return true; }, argc, argv );
    SetPgm( nullptr );
    return result;
}

BOOST_AUTO_TEST_CASE( OnlyLatestCommittedNativeCellReadsThePageAndReturnsItsExactSnapshot )
{
    wxFrame frame( nullptr, wxID_ANY, "Cell boundary" );
    wxGrid grid( &frame, wxID_ANY ), other( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 3, 2 ) && other.CreateGrid( 1, 1 ) );
    frame.Show();
    grid.SetFocus();
    wxYield();
    AI_GRID_CELL_BOUNDARY boundary;
    int reads = 0;
    auto read = [&]()
    {
        ++reads;
        return AiPanelStateRecordFromWxWindowGrids( grid, "table", "Table", "contents", "Contents", 1 );
    };
    BOOST_CHECK( !boundary.Capture( &grid, read ) );
    boundary.Set( grid, grid, 2, 1 ); // The cursor never reached this destination.
    BOOST_CHECK( !boundary.Capture( &grid, read ) );
    BOOST_CHECK_EQUAL( reads, 0 );

    boundary.Set( grid, grid, 0, 1 );
    grid.SetGridCursor( 0, 1 );
    boundary.Set( grid, grid, 1, 1 );
    grid.SetGridCursor( 1, 1 );
    auto record = boundary.Capture( &grid, read );
    BOOST_REQUIRE( record );
    BOOST_CHECK_EQUAL( record->m_FocusedControlId, wxString( "contents.grid.r1.c1" ) );
    BOOST_CHECK_EQUAL( reads, 1 );

    grid.SetCellValue( 0, 0, "changed without a native event" );
    BOOST_CHECK( !boundary.Capture( &grid, read ) );
    BOOST_CHECK_EQUAL( reads, 2 );
    grid.SetCellValue( 0, 0, "" );
    BOOST_CHECK( !boundary.Capture( &grid, read ) );
    boundary.Set( grid, grid, 1, 1 );
    BOOST_CHECK( !boundary.Capture( &other, read ) );
    boundary.Set( grid, grid, 1, 1 );
    other.SetFocus();
    wxYield();
    BOOST_CHECK( !boundary.Capture( &grid, read ) );
    BOOST_CHECK_EQUAL( reads, 2 );
}

BOOST_AUTO_TEST_CASE( SingleClickEditIntentFollowsSelectionBeforeTheCellEditorOpens )
{
    wxFrame frame( nullptr, wxID_ANY, "Deferred editor" );
    WX_GRID grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 1, 3 ) );
    GRID_TRICKS tricks( &grid );
    wxString events;
    grid.Bind( wxEVT_GRID_SELECT_CELL, [&]( wxGridEvent& event )
    {
        events += "select;";
        event.Skip();
    } );
    grid.Bind( EDA_EVT_GRID_EDIT_ON_RELEASE, [&]( wxGridEvent& event )
    {
        BOOST_CHECK_EQUAL( event.GetRow(), grid.GetGridCursorRow() );
        BOOST_CHECK_EQUAL( event.GetCol(), grid.GetGridCursorCol() );
        BOOST_CHECK( !grid.IsCellEditControlShown() );
        events += "edit;";
        event.Skip();
    } );
    auto click = [&]( int col )
    {
        wxGridEvent mouse( grid.GetId(), wxEVT_GRID_CELL_LEFT_CLICK, &grid, 0, col );
        grid.GetEventHandler()->ProcessEvent( mouse );
    };
    click( 1 );
    BOOST_CHECK_EQUAL( events, wxString( "select;edit;" ) );
    grid.CancelShowEditorOnMouseUp();
    events.clear();
    grid.SetReadOnly( 0, 2 );
    click( 2 );
    BOOST_CHECK_EQUAL( events, wxString( "select;" ) );
    events.clear();
    grid.SetGridCursor( 0, 1 );
    BOOST_CHECK_EQUAL( events, wxString( "select;" ) );
}

BOOST_AUTO_TEST_CASE( InlineEditingDiscardsPendingAndInFlightCellBoundariesWithoutReadingThePage )
{
    wxFrame frame( nullptr, wxID_ANY, "Edit boundary" );
    wxGrid grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 1, 2 ) );
    frame.Show();
    grid.SetFocus();
    wxYield();
    AI_GRID_CELL_BOUNDARY boundary;
    int reads = 0;
    auto capture = [&]()
    {
        return boundary.Capture( &grid, [&]()
        {
            ++reads;
            return AiPanelStateRecordFromWxWindowGrids( grid, "table", "Table", "contents", "Contents" );
        } );
    };

    for( bool alreadyDispatched : { false, true } )
    {
        boundary.Set( grid, grid, 0, 1 );
        grid.SetGridCursor( 0, 1 );
        if( alreadyDispatched )
            BOOST_REQUIRE( capture() );
        const int readsBeforeEdit = reads;
        grid.EnableCellEditControl();
        wxYield();
        BOOST_REQUIRE( grid.IsCellEditControlShown() );
        BOOST_REQUIRE( !capture() );
        grid.DisableCellEditControl();
        grid.SetFocus();
        wxYield();
        // Closing the editor alone must not resurrect a cancelled suggestion.
        BOOST_CHECK( !capture() );
        BOOST_CHECK_EQUAL( reads, readsBeforeEdit );
    }

    grid.SetCellValue( 0, 1, "committed" );
    boundary.Set( grid, grid, 0, 1 );
    const auto committed = capture();
    BOOST_REQUIRE( committed );
    BOOST_CHECK( committed->m_StateJson.Contains( "committed" ) );
    grid.SetGridCursor( 0, 0 );
    boundary.Set( grid, grid, 0, 0 );
    const auto moved = capture();
    BOOST_REQUIRE( moved );
    BOOST_CHECK_EQUAL( moved->m_FocusedControlId, wxString( "contents.grid.r0.c0" ) );
}

BOOST_AUTO_TEST_CASE( OnlyFocusedGridOwnsCellTransitionsAndReviewedValueDependency )
{
    wxFrame frame( nullptr, wxID_ANY, "Focus" );
    wxGrid first( &frame, wxID_ANY ), second( &frame, wxID_ANY );
    BOOST_REQUIRE( first.CreateGrid( 2, 2 ) && second.CreateGrid( 2, 2 ) );
    frame.Show();
    frame.Raise();
    wxYield();
    first.SelectBlock( 0, 0, 1, 1 );
    second.SetGridCursor( 0, 0 );
    second.SetFocus();
    wxYield();
    BOOST_REQUIRE( second.IsDescendant( wxWindow::FindFocus() ) );
    auto read = [&]()
    {
        return AiPanelStateRecordFromWxWindowGrids( frame, "board_setup.defaults", "Board Setup",
                                                    "defaults", "Defaults" );
    };
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_PanelStates = { read() };
    BOOST_REQUIRE_EQUAL( snapshot.m_PanelStates.front().m_FocusedControlId, wxString( "defaults.grid1.r0.c0" ) );
    auto version = [&]() { return AiNextActionContextVersionFromSnapshot( snapshot, 1 ).m_UiFocusVersion; };
    const auto original = version();
    second.SetGridCursor( 1, 1 );
    snapshot.m_PanelStates = { read() };
    BOOST_REQUIRE_EQUAL( snapshot.m_PanelStates.front().m_FocusedControlId, wxString( "defaults.grid1.r1.c1" ) );
    BOOST_CHECK_NE( original, version() );
    const auto sameCell = version();
    second.SetCellValue( 1, 1, "edited" );
    snapshot.m_PanelStates = { read() };
    BOOST_CHECK_NE( sameCell, version() );
    const auto edited = version();
    AI_PANEL_STATE_RECORD chat;
    chat.m_Id = "agent.panel";
    chat.m_FocusedControlId = "input";
    snapshot.m_PanelStates.insert( snapshot.m_PanelStates.begin(), chat );
    BOOST_CHECK_EQUAL( edited, version() );
}

BOOST_AUTO_TEST_CASE( ReopeningIdenticalPcbTableInvalidatesTheOldReview )
{
    wxFrame frame( nullptr, wxID_ANY, "Table Properties" );
    wxGrid grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 2, 2 ) );
    grid.SetCellValue( 0, 0, "A" );
    grid.SetGridCursor( 0, 0 );
    frame.Show();
    grid.SetFocus();
    wxYield();

    auto capture = [&]( uint64_t instance )
    {
        AI_CONTEXT_SNAPSHOT snapshot;
        snapshot.m_PanelStates.push_back( AiPanelStateRecordFromWxWindowGrids(
                grid, "pcb_table.table-uuid", "Table Properties", "contents", "Contents", instance ) );
        BOOST_REQUIRE_EQUAL( snapshot.m_PanelStates.front().m_FocusedControlId,
                             wxString( "contents.grid.r0.c0" ) );
        return AiNextActionContextVersionFromSnapshot( snapshot, 1 ).m_UiFocusVersion;
    };

    const auto first = capture( 1 );
    BOOST_CHECK_EQUAL( capture( 1 ), first );
    BOOST_CHECK_NE( capture( 2 ), first );
    BOOST_CHECK_EQUAL( grid.GetCellValue( 0, 0 ), wxString( "A" ) );
}

BOOST_AUTO_TEST_CASE( ValidateCellEditsAgainstCapturedGridWithoutMutatingItOrRunningBoardDrc )
{
    wxFrame frame( nullptr, wxID_ANY, "Table" );
    wxGrid grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 1, 2 ) );
    grid.SetCellValue( 0, 0, "existing" );
    frame.Show();
    grid.SetFocus();
    wxYield();
    AI_CONTEXT_SNAPSHOT snapshot;
    snapshot.m_PanelStates.push_back( AiPanelStateRecordFromWxWindowGrids(
            grid, "pcb_table.uuid", "Table Properties", "contents", "Contents", 1 ) );
    AI_SUGGESTION_RECORD candidate;
    candidate.m_ContextKind = "panel";
    AI_NEXT_ACTION_TOOL_REGISTRY tools;
    auto validate = [&]( const char* col, bool mixed )
    {
        AI_EXECUTION_SESSION session( AI_EXECUTION_SESSION::OPEN_OPTIONS{} );
        session.BeginStep( "fill" );
        AI_SESSION_OPERATION_RECORD op;
        op.m_Kind = AI_SESSION_OPERATION_KIND::ApplySurfacePatch;
        nlohmann::json args = { { "surface_id", "pcb_table.uuid" }, { "table_id", "contents.grid" },
                { "write_policy", "fill_empty_only" }, { "patch", { { "operations", { {
                        { "op", "set_cell" }, { "row_id", "r0" }, { "column_id", col }, { "value", "D" } } } } } } };
        op.m_ArgumentsJson = wxString::FromUTF8( args.dump() );
        session.AppendOperation( op );
        op.m_Kind = AI_SESSION_OPERATION_KIND::RunValidation;
        session.AppendOperation( op );
        if( mixed )
        {
            op.m_Kind = AI_SESSION_OPERATION_KIND::CreateVia;
            session.AppendOperation( op );
        }
        const auto result = nlohmann::json::parse(
                tools.ValidateAttempt( session, candidate, "{}", &snapshot ).ToStdString() );
        BOOST_CHECK_EQUAL( result.at( "validation" ).at( "backend" ).get<std::string>(),
                           "native_grid_draft_replay" );
        if( col == std::string( "c1" ) && !mixed )
        {
            const auto& evidence = result.at( "grid_observation" );
            BOOST_CHECK( evidence.at( "hidden" ) == true );
            BOOST_CHECK( evidence.at( "mode" ) == "native_grid_diff" );
            BOOST_CHECK( evidence.at( "attempt_id" ) == session.SessionId() );
            BOOST_CHECK( !evidence.contains( "image" ) );
            const auto& patches = evidence.at( "surface_patch_previews" );
            BOOST_REQUIRE_EQUAL( patches.size(), 1 );
            const auto& cells = patches.front().at( "surface_patch_diff_entries" );
            BOOST_REQUIRE_EQUAL( cells.size(), 1 );
            const auto& cell = cells.front();
            BOOST_CHECK( cell.at( "previous_value_known" ) == true );
            BOOST_CHECK( cell.at( "previous_value" ) == "" );
            BOOST_CHECK( cell.at( "proposed_value" ) == "D" );
            BOOST_CHECK( cell.at( "surface_id" ) == "pcb_table.uuid" );
            BOOST_CHECK( cell.at( "table_id" ) == "contents.grid" );
            BOOST_CHECK( cell.at( "row_id" ) == "r0" && cell.at( "column_id" ) == col );
        }
        else
            BOOST_CHECK( !result.contains( "grid_observation" ) );
        return result.at( "status" ).get<std::string>();
    };
    BOOST_CHECK_EQUAL( validate( "c1", false ), "validated" );
    BOOST_CHECK_EQUAL( validate( "c0", false ), "validation_failed" );
    BOOST_CHECK_EQUAL( validate( "c2", false ), "validation_failed" );
    BOOST_CHECK_EQUAL( validate( "c1", true ), "validation_failed" );
    BOOST_CHECK_EQUAL( grid.GetCellValue( 0, 0 ), wxString( "existing" ) );
    BOOST_CHECK( grid.GetCellValue( 0, 1 ).empty() );
}

BOOST_AUTO_TEST_CASE( ReplayMustExactlyMatchReviewedCellsAcrossTablesBeforeAnyNativeWrite )
{
    wxFrame frame( nullptr, wxID_ANY, "Review" );
    wxGrid left( &frame, wxID_ANY ), right( &frame, wxID_ANY );
    BOOST_REQUIRE( left.CreateGrid( 1, 1 ) && right.CreateGrid( 1, 1 ) );
    AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO first( left ), second( right );
    AI_STRUCTURED_SURFACE_PREVIEW_TARGET target;
    target.m_PreviewId = 7;
    target.m_SurfaceId = "page";
    target.m_TableId = "left";
    target.m_RowId = "r0";
    target.m_ColumnId = "c0";
    target.m_HasPreviousValue = true;
    target.m_ProposedValue = "10";
    target.m_ProposedJson = "10";
    wxString error;
    BOOST_REQUIRE( first.ShowCellPreview( target, error ) );
    target.m_TableId = "right";
    target.m_ProposedValue = "Power";
    target.m_ProposedJson = "\"Power\"";
    BOOST_REQUIRE( second.ShowCellPreview( target, error ) );
    AI_REVIEWED_GRID_PAGE_BACKEND page( [&]( auto& cells, wxString& err )
    {
        return first.CollectReviewedCells( 7, cells, err ) && second.CollectReviewedCells( 7, cells, err );
    } );
    AI_STRUCTURED_SURFACE_APPLY_ADAPTER replay( page );
    AI_EXECUTION_SESSION::OPEN_OPTIONS opts;
    opts.m_SessionId = 3;
    opts.m_BoardId = "board";
    opts.m_BaseHash = "base";
    AI_EXECUTION_SESSION session( opts );
    AI_SESSION_OPERATION_RECORD patch;
    patch.m_Kind = AI_SESSION_OPERATION_KIND::ApplySurfacePatch;
    const wxString args = R"({"surface_id":"page","patch":{"operations":[{"op":"set_cell","table_id":"left","row_id":"r0","column_id":"c0","value":10},{"op":"set_cell","table_id":"right","row_id":"r0","column_id":"c0","value":"Power"}]}})";
    auto stage = [&]( wxString arguments )
    {
        BOOST_REQUIRE( replay.BeginTransaction( session, error ) );
        patch.m_ArgumentsJson = arguments;
        BOOST_REQUIRE( replay.ApplyOperation( patch, error ) );
    };
    wxString altered = args;
    altered.Replace( "Power", "Signal" );
    stage( altered );
    BOOST_CHECK( !replay.CommitTransaction( error ) );
    replay.AbortTransaction();
    BOOST_CHECK( left.GetCellValue( 0, 0 ).empty() && right.GetCellValue( 0, 0 ).empty() );

    stage( args );
    right.SetCellValue( 0, 0, "engineer" );
    BOOST_CHECK( !replay.CommitTransaction( error ) );
    BOOST_CHECK_EQUAL( right.GetCellValue( 0, 0 ), wxString( "engineer" ) );
    replay.AbortTransaction();
    right.SetCellValue( 0, 0, "" );
    bool veto = true;
    right.Bind( wxEVT_GRID_CELL_CHANGING, [&]( wxGridEvent& event )
    {
        if( veto )
            event.Veto();
    } );
    stage( args );
    BOOST_CHECK( !replay.CommitTransaction( error ) );
    replay.AbortTransaction();
    BOOST_CHECK( left.GetCellValue( 0, 0 ).empty() && right.GetCellValue( 0, 0 ).empty() );
    veto = false;
    stage( args );
    BOOST_REQUIRE( replay.CommitTransaction( error ) );
    BOOST_CHECK_EQUAL( left.GetCellValue( 0, 0 ), wxString( "10" ) );
    BOOST_CHECK_EQUAL( right.GetCellValue( 0, 0 ), wxString( "Power" ) );
    first.ClearPreview( 7 );
    second.ClearPreview( 7 );
}

BOOST_AUTO_TEST_CASE( EditingOneCellDoesNotPreventPaintingAnother )
{
    wxFrame frame( nullptr, wxID_ANY, "Edit and review" );
    wxGrid grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 1, 2 ) );
    frame.Show();
    grid.SetFocus();
    grid.SetGridCursor( 0, 1 );
    grid.EnableCellEditControl();
    wxYield();
    BOOST_REQUIRE( grid.IsCellEditControlShown() );
    AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO io( grid );
    AI_STRUCTURED_SURFACE_PREVIEW_TARGET target;
    target.m_PreviewId = 1;
    target.m_RowId = "r0";
    target.m_ColumnId = "c1";
    target.m_HasPreviousValue = true;
    target.m_ProposedValue = "Reviewed";
    wxString error;
    BOOST_CHECK( !io.ShowCellPreview( target, error ) );
    target.m_ColumnId = "c0";
    BOOST_REQUIRE( io.ShowCellPreview( target, error ) );
    BOOST_CHECK( grid.IsCellEditControlShown() );
    BOOST_CHECK( grid.GetCellValue( 0, 0 ).empty() );
    std::vector<AI_REVIEWED_GRID_CELL> reviewed;
    BOOST_CHECK( !io.CollectReviewedCells( 1, reviewed, error ) );
    grid.DisableCellEditControl();
    BOOST_CHECK( io.CollectReviewedCells( 1, reviewed, error ) );
    io.ClearPreview( 1 );
}

BOOST_AUTO_TEST_CASE( NativeGridPaintsProposedTextWithoutChangingTableOrLeakingAttributes )
{
    wxFrame frame( nullptr, wxID_ANY, "Grid preview" );
    wxGrid grid( &frame, wxID_ANY );
    BOOST_REQUIRE( grid.CreateGrid( 2, 1 ) );
    grid.SetCellValue( 0, 0, "old" );
    grid.SetCellTextColour( 0, 0, *wxBLUE );
    const auto initial = grid.GetTable()->GetAttrPtr( 0, 0, wxGridCellAttr::Cell );
    AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO io( grid );
    AI_STRUCTURED_SURFACE_PREVIEW_TARGET target;
    target.m_PreviewId = 1;
    target.m_RowId = "r0";
    target.m_ColumnId = "c0";
    target.m_HasPreviousValue = true;
    target.m_PreviousValue = "old";

    wxString error;
    auto render = [&]( const wxString& value )
    {
        target.m_ProposedValue = value;
        BOOST_REQUIRE( io.ShowCellPreview( target, error ) );
        BOOST_CHECK_EQUAL( grid.GetCellValue( 0, 0 ), wxString( "old" ) );
        wxBitmap bitmap( 180, 35 );
        wxMemoryDC dc( bitmap );
        wxGridCellRendererPtr renderer( grid.GetCellRenderer( 0, 0 ) );
        auto attr = grid.GetOrCreateCellAttrPtr( 0, 0 );
        renderer->Draw( grid, *attr, dc, wxRect( bitmap.GetSize() ), 0, 0, false );
        dc.SelectObject( wxNullBitmap );
        return bitmap.ConvertToImage();
    };
    const wxImage first = render( "0.25 mm" );
    io.ClearPreview( 1 );
    BOOST_CHECK( grid.GetTable()->GetAttrPtr( 0, 0, wxGridCellAttr::Cell ) == initial );
    const wxImage second = render( "Wide power trace" );
    BOOST_REQUIRE( first.IsOk() && second.IsOk() && first.GetSize() == second.GetSize() );
    BOOST_CHECK_NE( std::memcmp( first.GetData(), second.GetData(),
                                 3 * first.GetWidth() * first.GetHeight() ), 0 );
    BOOST_CHECK( !io.ShowCellPreview( target, error ) );

    BOOST_REQUIRE( grid.InsertRows( 0, 1 ) );
    io.ClearPreview( 1 );
    BOOST_CHECK( grid.GetTable()->GetAttrPtr( 1, 0, wxGridCellAttr::Cell ) == initial );
    BOOST_CHECK_EQUAL( grid.GetCellValue( 1, 0 ), wxString( "old" ) );
    BOOST_CHECK( !io.ShowCellPreview( target, error ) );
    target.m_RowId = "r1";
    grid.SetReadOnly( 1, 0 );
    BOOST_CHECK( !io.ShowCellPreview( target, error ) );
}
