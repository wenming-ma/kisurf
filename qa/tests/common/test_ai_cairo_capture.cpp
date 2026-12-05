#include <boost/test/unit_test.hpp>
#include <gal/cairo/cairo_gal.h>
#include <gal/gal_display_options.h>
#include <wx/frame.h>
#include <wx/image.h>

BOOST_AUTO_TEST_CASE( CairoCaptureReadsCompletedFramesAndOwnsItsPixels )
{
    wxImage first;
    {
        wxFrame frame( nullptr, wxID_ANY, "Software canvas" );
        KIGFX::GAL_DISPLAY_OPTIONS options;
        KIGFX::CAIRO_GAL gal( options, &frame );
        gal.ResizeScreen( 64, 48 );
        gal.SetCursorEnabled( false );

        wxImage current( 1, 1 );
        BOOST_CHECK( !gal.GetScreenshot( current ) );
        BOOST_CHECK( !current.IsOk() );

        auto paint = [&]( const KIGFX::COLOR4D& color )
        {
            gal.BeginDrawing();
            BOOST_CHECK( !gal.GetScreenshot( current ) );
            gal.SetClearColor( color );
            gal.ClearScreen();
            gal.EndDrawing();
        };

        paint( { 1.0, 0.0, 0.0, 1.0 } );
        BOOST_REQUIRE( gal.GetScreenshot( first ) );
        BOOST_CHECK_EQUAL( first.GetWidth(), 64 );
        BOOST_CHECK_EQUAL( first.GetHeight(), 48 );
        BOOST_CHECK_EQUAL( +first.GetRed( 8, 9 ), 255 );
        BOOST_CHECK_EQUAL( +first.GetGreen( 8, 9 ), 0 );

        gal.ResizeScreen( 96, 72 );
        BOOST_CHECK( !gal.GetScreenshot( current ) );
        paint( { 0.0, 1.0, 0.0, 1.0 } );
        BOOST_REQUIRE( gal.GetScreenshot( current ) );
        BOOST_CHECK_EQUAL( current.GetWidth(), 96 );
        BOOST_CHECK_EQUAL( current.GetHeight(), 72 );
        BOOST_CHECK_EQUAL( +current.GetRed( 8, 9 ), 0 );
        BOOST_CHECK_EQUAL( +current.GetGreen( 8, 9 ), 255 );
    }
    BOOST_CHECK_EQUAL( +first.GetRed( 8, 9 ), 255 );
    BOOST_CHECK_EQUAL( +first.GetGreen( 8, 9 ), 0 );
}
