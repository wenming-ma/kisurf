#pragma once

#include <wx/filename.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

inline wxFileName AiRuntimeStorageDir()
{
    wxString home;
    if( !wxGetEnv( wxS( "KISURF_AI_DATA_HOME" ), &home ) || !wxFileName::DirName( home ).IsAbsolute() )
        home = wxStandardPaths::Get().GetUserLocalDataDir();

    if( home.IsEmpty() )
        home = wxStandardPaths::Get().GetUserDataDir();
    if( home.IsEmpty() )
        home = wxStandardPaths::Get().GetTempDir();

    wxFileName dir = wxFileName::DirName( home );
    dir.AppendDir( wxS( "ai" ) );
    return dir;
}
