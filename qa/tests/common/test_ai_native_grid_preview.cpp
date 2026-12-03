#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_structured_surface_preview_adapter.h>

#include <cstring>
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

    return boost::unit_test::unit_test_main( +[] { return true; }, argc, argv );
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
