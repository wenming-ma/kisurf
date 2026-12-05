// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <kiplatform/io.h>
#include <nlohmann/json.hpp>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/log.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fcntl.h>

inline uint64_t AiSessionIdHint( uint64_t aMinimumId = 1 )
{
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch() ).count();
    return std::max( aMinimumId, now > 0 ? static_cast<uint64_t>( now ) : uint64_t{ 1 } );
}

inline bool AiEnsureSessionDirectory( const wxString& aDirectory, wxString& aError )
{
    if( wxDirExists( aDirectory ) )
        return true;

    wxLogNull noModal;
    if( wxFileName::Mkdir( aDirectory, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL )
        || wxDirExists( aDirectory ) )
        return true;
    aError = wxS( "Cannot create session directory: " ) + aDirectory;
    return false;
}

template<typename Store>
uint64_t AiCreateSessionFile( const Store& aStore, uint64_t aMinimumId,
                              nlohmann::json aPayload, wxString& aError )
{
    aError.clear();
    if( !AiEnsureSessionDirectory( aStore.Directory(), aError ) )
        return 0;

    // A panel can open long before its first message. Only exclusive creation,
    // not an earlier existence check, grants ownership across editor processes.
    for( uint64_t id = std::max<uint64_t>( 1, aMinimumId ); id != 0; ++id )
    {
        const wxString path = aStore.SessionPath( id );
        const int fd = wxOpen( path, O_WRONLY | O_CREAT | O_EXCL | wxO_BINARY,
                               wxS_IRUSR | wxS_IWUSR );
        if( fd == -1 )
        {
            if( errno == EEXIST )
                continue;
            aError = wxS( "Cannot create session file: " ) + path;
            return 0;
        }

        wxFile file( fd );
        aPayload["conversation_id"] = id;
        const std::string bytes = aPayload.dump( 2 );
        if( file.Write( bytes.data(), bytes.size() ) == bytes.size() && file.Close() )
            return id;

        aError = wxS( "Cannot write new session file: " ) + path;
        return 0;
    }

    aError = wxS( "No free session ID." );
    return 0;
}

template<typename Store>
bool AiSaveSessionFile( const Store& aStore, uint64_t aId, const nlohmann::json& aPayload,
                        wxString& aError )
{
    aError.clear();
    if( !aId )
    {
        aError = wxS( "Session ID must be non-zero." );
        return false;
    }
    if( !AiEnsureSessionDirectory( aStore.Directory(), aError ) )
        return false;
    const std::string bytes = aPayload.dump( 2 );
    return KIPLATFORM::IO::AtomicWriteFile( aStore.SessionPath( aId ), bytes.data(), bytes.size(), &aError );
}
