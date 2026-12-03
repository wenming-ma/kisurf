#pragma once

#include <kiid.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/utils.h>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

namespace KI_TEST
{
class SCOPED_AI_DATA_HOME
{
public:
    SCOPED_AI_DATA_HOME()
    {
        m_HadPrevious = wxGetEnv( "KISURF_AI_DATA_HOME", &m_Previous );
        m_Home = wxFileName( wxFileName::GetTempDir(), "kisurf-qa-" + KIID().AsString() ).GetFullPath();
        if( !wxFileName::DirName( m_Home ).IsAbsolute() || !wxMkdir( m_Home, 0700 ) )
            throw std::runtime_error( "Could not create a private AI QA directory" );
        if( !wxSetEnv( "KISURF_AI_DATA_HOME", m_Home ) )
        {
            wxRmdir( m_Home );
            throw std::runtime_error( "Could not isolate AI QA storage" );
        }
    }

    SCOPED_AI_DATA_HOME( const SCOPED_AI_DATA_HOME& ) = delete;
    SCOPED_AI_DATA_HOME& operator=( const SCOPED_AI_DATA_HOME& ) = delete;

    ~SCOPED_AI_DATA_HOME()
    {
        if( m_HadPrevious )
            wxSetEnv( "KISURF_AI_DATA_HOME", m_Previous );
        else
            wxUnsetEnv( "KISURF_AI_DATA_HOME" );

        // Remove only the directory this instance created, never an inherited home.
        std::error_code error;
        std::filesystem::remove_all( std::filesystem::u8path( m_Home.utf8_str().data() ), error );
        if( error )
            std::fprintf( stderr, "Could not clean up private AI QA storage: %s\n", error.message().c_str() );
    }

private:
    wxString m_Home;
    wxString m_Previous;
    bool m_HadPrevious = false;
};
}
