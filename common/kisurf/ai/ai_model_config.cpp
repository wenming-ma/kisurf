#include <kisurf/ai/ai_model_config.h>
#include <kisurf/ai/ai_provider.h>

#include <kiplatform/io.h>
#include <nlohmann/json.hpp>
#include <paths.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <set>
#include <sstream>
#include <utility>
#include <wx/filename.h>
#include <wx/stdstream.h>
#include <wx/utils.h>
#include <wx/wfstream.h>

namespace
{
constexpr int MODEL_PROFILE_SCHEMA_VERSION = 1;

std::atomic<uint64_t> s_ProfileIdSequence{ 1 };


wxString normalizedUrl( const wxString& aUrl )
{
    wxString url = aUrl;
    url.Trim( true ).Trim( false );

    while( url.EndsWith( wxS( "/" ) ) )
        url.RemoveLast();

    return url;
}


std::string toUtf8String( const wxString& aText )
{
    wxScopedCharBuffer buffer = aText.ToUTF8();
    return buffer.data() ? std::string( buffer.data(), buffer.length() ) : std::string();
}


wxString fromUtf8String( const std::string& aText )
{
    return wxString::FromUTF8( aText.c_str() );
}


bool jsonString( const nlohmann::json& aJson, const char* aKey, wxString& aOut )
{
    if( !aJson.contains( aKey ) || !aJson[aKey].is_string() )
        return false;

    aOut = fromUtf8String( aJson[aKey].get<std::string>() );
    return true;
}


bool jsonSize( const nlohmann::json& aJson, const char* aKey, size_t& aOut )
{
    if( !aJson.contains( aKey ) )
        return false;

    const nlohmann::json& value = aJson[aKey];

    if( value.is_number_unsigned() )
    {
        aOut = value.get<size_t>();
        return true;
    }

    if( value.is_number_integer() )
    {
        const int64_t parsed = value.get<int64_t>();

        if( parsed > 0 )
        {
            aOut = static_cast<size_t>( parsed );
            return true;
        }
    }

    return false;
}


bool ensureParentDirectory( const wxString& aPath, wxString* aError )
{
    wxFileName     fileName( aPath );
    const wxString dir = fileName.GetPath();

    if( dir.IsEmpty() || wxFileName::DirExists( dir ) )
        return true;

    if( wxFileName::Mkdir( dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL ) )
        return true;

    if( aError )
        *aError = wxString::Format( wxS( "Unable to create settings directory '%s'." ), dir );

    return false;
}


wxString defaultBaseUrl( AI_MODEL_PROVIDER_KIND aKind )
{
    if( aKind == AI_MODEL_PROVIDER_KIND::AnthropicCompatible )
        return wxS( "https://api.anthropic.com/v1" );

    return AI_PROVIDER_SETTINGS::DefaultBaseUrl();
}


wxString defaultModel( AI_MODEL_PROVIDER_KIND aKind )
{
    if( aKind == AI_MODEL_PROVIDER_KIND::AnthropicCompatible )
        return wxS( "claude-sonnet-4-5" );

    return AI_PROVIDER_SETTINGS::DefaultModel();
}


std::set<wxString> persistedProfileIds( const wxString& aPath )
{
    std::set<wxString> ids;

    if( aPath.IsEmpty() || !wxFileName::FileExists( aPath ) )
        return ids;

    try
    {
        wxFFileInputStream fp( aPath, wxS( "rt" ) );
        wxStdInputStream   stream( fp );

        if( !fp.IsOk() )
            return ids;

        nlohmann::json parsed = nlohmann::json::parse( stream, nullptr, true, true );

        if( !parsed.is_object() || !parsed.contains( "profiles" ) || !parsed["profiles"].is_array() )
        {
            return ids;
        }

        for( const nlohmann::json& profileJson : parsed["profiles"] )
        {
            wxString id;

            if( profileJson.is_object() && jsonString( profileJson, "id", id ) && !id.IsEmpty() )
            {
                ids.insert( id );
            }
        }
    }
    catch( const std::exception& )
    {
    }

    return ids;
}
} // namespace


wxString AiCreateModelProfileId()
{
    const uint64_t timestamp = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>( std::chrono::system_clock::now().time_since_epoch() )
                    .count() );
    const uint64_t sequence = s_ProfileIdSequence.fetch_add( 1 );

    return wxString::Format( wxS( "profile-%016llx-%08llx" ), static_cast<unsigned long long>( timestamp ),
                             static_cast<unsigned long long>( sequence ) );
}


AI_MODEL_PROFILE AiDefaultModelProfile()
{
    AI_MODEL_PROFILE profile;
    profile.m_Id = wxS( "default" );
    profile.m_Name = wxS( "Default" );
    profile.m_ProviderKind = AI_MODEL_PROVIDER_KIND::OpenAiCompatible;
    profile.m_BaseUrl = AI_PROVIDER_SETTINGS::DefaultBaseUrl();
    profile.m_Model = AI_PROVIDER_SETTINGS::DefaultModel();
    profile.m_ContextLengthTokens = AI_PROVIDER_SETTINGS::DefaultContextLengthTokens();
    return profile;
}


void AI_MODEL_PROFILE::Normalize()
{
    m_Id.Trim( true ).Trim( false );

    if( m_Id.IsEmpty() )
        m_Id = AiCreateModelProfileId();

    m_Name.Trim( true ).Trim( false );

    if( m_Name.IsEmpty() )
        m_Name = wxS( "Profile" );

    m_BaseUrl = normalizedUrl( m_BaseUrl );

    if( m_BaseUrl.IsEmpty() )
        m_BaseUrl = defaultBaseUrl( m_ProviderKind );

    m_Model.Trim( true ).Trim( false );

    if( m_Model.IsEmpty() )
        m_Model = defaultModel( m_ProviderKind );

    if( m_ContextLengthTokens == 0 )
        m_ContextLengthTokens = AI_PROVIDER_SETTINGS::DefaultContextLengthTokens();

    m_ApiKey.Trim( true ).Trim( false );
}


void AI_MODEL_CONFIG::Normalize()
{
    if( m_Profiles.empty() )
        m_Profiles.push_back( AiDefaultModelProfile() );

    std::set<wxString> profileIds;
    std::set<wxString> profileNames;

    for( AI_MODEL_PROFILE& profile : m_Profiles )
    {
        profile.Normalize();

        while( profileIds.contains( profile.m_Id ) )
            profile.m_Id = AiCreateModelProfileId();

        profileIds.insert( profile.m_Id );

        const wxString baseName = profile.m_Name;
        wxString       normalizedName = baseName.Lower();
        size_t         suffix = 2;

        while( profileNames.contains( normalizedName ) )
        {
            profile.m_Name = wxString::Format( wxS( "%s %zu" ), baseName, suffix++ );
            normalizedName = profile.m_Name.Lower();
        }

        profileNames.insert( normalizedName );
    }

    m_ActiveProfileId.Trim( true ).Trim( false );

    if( !profileIds.contains( m_ActiveProfileId ) )
        m_ActiveProfileId = m_Profiles.front().m_Id;
}


AI_MODEL_PROFILE* AI_MODEL_CONFIG::ActiveProfile()
{
    auto it = std::find_if( m_Profiles.begin(), m_Profiles.end(),
                            [&]( const AI_MODEL_PROFILE& aProfile )
                            {
                                return aProfile.m_Id == m_ActiveProfileId;
                            } );

    return it == m_Profiles.end() ? nullptr : &*it;
}


const AI_MODEL_PROFILE* AI_MODEL_CONFIG::ActiveProfile() const
{
    auto it = std::find_if( m_Profiles.begin(), m_Profiles.end(),
                            [&]( const AI_MODEL_PROFILE& aProfile )
                            {
                                return aProfile.m_Id == m_ActiveProfileId;
                            } );

    return it == m_Profiles.end() ? nullptr : &*it;
}


wxString AiModelProviderKindToken( AI_MODEL_PROVIDER_KIND aKind )
{
    switch( aKind )
    {
    case AI_MODEL_PROVIDER_KIND::OpenAiCompatible: return wxS( "openai-compatible" );

    case AI_MODEL_PROVIDER_KIND::AnthropicCompatible: return wxS( "anthropic-compatible" );
    }

    return wxS( "openai-compatible" );
}


wxString AiModelProviderKindLabel( AI_MODEL_PROVIDER_KIND aKind )
{
    switch( aKind )
    {
    case AI_MODEL_PROVIDER_KIND::OpenAiCompatible: return wxS( "OpenAI-compatible" );

    case AI_MODEL_PROVIDER_KIND::AnthropicCompatible: return wxS( "Anthropic-compatible" );
    }

    return wxS( "OpenAI-compatible" );
}


AI_MODEL_PROVIDER_KIND AiModelProviderKindFromToken( const wxString& aToken )
{
    wxString token = aToken;
    token.Trim( true ).Trim( false );

    if( token.CmpNoCase( wxS( "anthropic-compatible" ) ) == 0 || token.CmpNoCase( wxS( "anthropic" ) ) == 0 )
    {
        return AI_MODEL_PROVIDER_KIND::AnthropicCompatible;
    }

    return AI_MODEL_PROVIDER_KIND::OpenAiCompatible;
}


AI_MODEL_CONFIG_STORE::AI_MODEL_CONFIG_STORE() :
        AI_MODEL_CONFIG_STORE( DefaultConfigPath() )
{
}


AI_MODEL_CONFIG_STORE::AI_MODEL_CONFIG_STORE( wxString aPath, std::unique_ptr<OAUTH_SECRET_BACKEND> aSecretBackend ) :
        m_Path( std::move( aPath ) ),
        m_SecretBackend( std::move( aSecretBackend ) )
{
}


bool AI_MODEL_CONFIG_STORE::Load( AI_MODEL_CONFIG& aConfig, wxString* aError ) const
{
    aConfig = AI_MODEL_CONFIG();

    if( m_Path.IsEmpty() || !wxFileName::FileExists( m_Path ) )
    {
        aConfig.Normalize();
        return true;
    }

    try
    {
        wxFFileInputStream fp( m_Path, wxS( "rt" ) );
        wxStdInputStream   stream( fp );

        if( !fp.IsOk() )
        {
            if( aError )
                *aError = wxString::Format( wxS( "Unable to open '%s'." ), m_Path );

            return false;
        }

        nlohmann::json parsed = nlohmann::json::parse( stream, nullptr, true, true );

        if( !parsed.is_object() || !parsed.contains( "profiles" ) || !parsed["profiles"].is_array() )
        {
            if( aError )
            {
                *aError = wxString::Format( wxS( "'%s' does not use the current model profile schema." ), m_Path );
            }

            return false;
        }

        if( parsed.value( "schema_version", 0 ) != MODEL_PROFILE_SCHEMA_VERSION )
        {
            if( aError )
            {
                *aError = wxString::Format( wxS( "'%s' has an unsupported model profile schema version." ), m_Path );
            }

            return false;
        }

        jsonString( parsed, "active_profile_id", aConfig.m_ActiveProfileId );

        for( const nlohmann::json& profileJson : parsed["profiles"] )
        {
            if( !profileJson.is_object() )
            {
                if( aError )
                    *aError = wxS( "A model profile entry is not a JSON object." );

                return false;
            }

            AI_MODEL_PROFILE profile;
            wxString         providerToken;

            jsonString( profileJson, "id", profile.m_Id );
            jsonString( profileJson, "name", profile.m_Name );

            if( jsonString( profileJson, "provider", providerToken ) )
                profile.m_ProviderKind = AiModelProviderKindFromToken( providerToken );

            jsonString( profileJson, "base_url", profile.m_BaseUrl );
            jsonString( profileJson, "model", profile.m_Model );
            jsonSize( profileJson, "context_length_tokens", profile.m_ContextLengthTokens );
            profile.Normalize();

            if( m_SecretBackend )
            {
                wxString apiKey;

                if( m_SecretBackend->GetSecret( SecretServiceName(), SecretKeyForProfile( profile.m_Id ), apiKey ) )
                {
                    profile.m_ApiKey = apiKey;
                }
            }

            aConfig.m_Profiles.push_back( std::move( profile ) );
        }
    }
    catch( const std::exception& e )
    {
        if( aError )
        {
            *aError = wxString::Format( wxS( "Unable to load '%s': %s" ), m_Path, wxString::FromUTF8( e.what() ) );
        }

        return false;
    }

    aConfig.Normalize();
    return true;
}


bool AI_MODEL_CONFIG_STORE::Save( const AI_MODEL_CONFIG& aConfig, wxString* aError ) const
{
    AI_MODEL_CONFIG config = aConfig;
    config.Normalize();

    if( m_Path.IsEmpty() )
    {
        if( aError )
            *aError = wxS( "AI model settings path is empty." );

        return false;
    }

    if( !ensureParentDirectory( m_Path, aError ) )
        return false;

    const std::set<wxString> oldProfileIds = persistedProfileIds( m_Path );
    std::set<wxString>       currentProfileIds;
    nlohmann::json           profiles = nlohmann::json::array();

    for( const AI_MODEL_PROFILE& profile : config.m_Profiles )
    {
        currentProfileIds.insert( profile.m_Id );
        profiles.push_back( { { "id", toUtf8String( profile.m_Id ) },
                              { "name", toUtf8String( profile.m_Name ) },
                              { "provider", toUtf8String( AiModelProviderKindToken( profile.m_ProviderKind ) ) },
                              { "base_url", toUtf8String( profile.m_BaseUrl ) },
                              { "model", toUtf8String( profile.m_Model ) },
                              { "context_length_tokens", profile.m_ContextLengthTokens },
                              { "api_key_ref", toUtf8String( SecretKeyForProfile( profile.m_Id ) ) } } );
    }

    nlohmann::json payload = { { "schema_version", MODEL_PROFILE_SCHEMA_VERSION },
                               { "active_profile_id", toUtf8String( config.m_ActiveProfileId ) },
                               { "profiles", std::move( profiles ) } };

    std::stringstream buffer;
    buffer << std::setw( 2 ) << payload << std::endl;
    const std::string text = buffer.str();

    wxString writeError;

    if( !KIPLATFORM::IO::AtomicWriteFile( m_Path, text.data(), text.size(), &writeError ) )
    {
        if( aError )
            *aError = writeError;

        return false;
    }

    if( !m_SecretBackend )
        return true;

    for( const AI_MODEL_PROFILE& profile : config.m_Profiles )
    {
        const wxString secretKey = SecretKeyForProfile( profile.m_Id );

        if( profile.m_ApiKey.IsEmpty() )
        {
            m_SecretBackend->DeleteSecret( SecretServiceName(), secretKey );
            continue;
        }

        if( !m_SecretBackend->StoreSecret( SecretServiceName(), secretKey, profile.m_ApiKey ) )
        {
            if( aError )
                *aError = wxS( "Unable to save an AI model API key to the local secret store." );

            return false;
        }
    }

    for( const wxString& oldProfileId : oldProfileIds )
    {
        if( !currentProfileIds.contains( oldProfileId ) )
        {
            m_SecretBackend->DeleteSecret( SecretServiceName(), SecretKeyForProfile( oldProfileId ) );
        }
    }

    return true;
}


wxString AI_MODEL_CONFIG_STORE::DefaultConfigPath()
{
    wxString overridePath;

    if( wxGetEnv( wxS( "KISURF_AI_MODEL_CONFIG_PATH" ), &overridePath ) )
    {
        overridePath.Trim( true ).Trim( false );

        if( !overridePath.IsEmpty() )
            return overridePath;
    }

    wxFileName path( PATHS::GetUserSettingsPath(), wxS( "kisurf_ai_model" ) );
    path.SetExt( wxS( "json" ) );
    return path.GetFullPath();
}


AI_MODEL_CONFIG AI_MODEL_CONFIG_STORE::LoadUserConfig( wxString* aError )
{
    AI_MODEL_CONFIG       config;
    AI_MODEL_CONFIG_STORE store;
    store.Load( config, aError );
    config.Normalize();
    return config;
}


AI_MODEL_PROFILE AI_MODEL_CONFIG_STORE::LoadActiveUserProfile( wxString* aError )
{
    AI_MODEL_CONFIG config = LoadUserConfig( aError );

    if( const AI_MODEL_PROFILE* activeProfile = config.ActiveProfile() )
        return *activeProfile;

    return AiDefaultModelProfile();
}


wxString AI_MODEL_CONFIG_STORE::SecretServiceName()
{
    return wxS( "org.kicad.kisurf.ai_model" );
}


wxString AI_MODEL_CONFIG_STORE::SecretKeyForProfile( const wxString& aProfileId )
{
    wxString profileId = aProfileId;
    profileId.Trim( true ).Trim( false );

    if( profileId.IsEmpty() )
        profileId = wxS( "invalid" );

    return wxS( "profile." ) + profileId + wxS( ".api_key" );
}
