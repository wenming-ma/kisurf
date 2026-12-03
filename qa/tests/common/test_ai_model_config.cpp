#include <boost/test/unit_test.hpp>
#include <json_common.h>
#include <kisurf/ai/ai_model_config.h>
#include <kisurf/ai/ai_provider.h>
#include <oauth/secure_token_store.h>

#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <wx/filename.h>

namespace
{
class MEMORY_SECRET_BACKEND : public OAUTH_SECRET_BACKEND
{
public:
    using SECRET_MAP = std::map<std::string, wxString>;

    explicit MEMORY_SECRET_BACKEND( std::shared_ptr<SECRET_MAP> aSecrets ) :
            m_Secrets( std::move( aSecrets ) )
    {
    }

    bool StoreSecret( const wxString& aService, const wxString& aKey, const wxString& aSecret ) override
    {
        ( *m_Secrets )[keyFor( aService, aKey )] = aSecret;
        return true;
    }

    bool GetSecret( const wxString& aService, const wxString& aKey, wxString& aSecret ) const override
    {
        auto it = m_Secrets->find( keyFor( aService, aKey ) );

        if( it == m_Secrets->end() )
            return false;

        aSecret = it->second;
        return true;
    }

    bool DeleteSecret( const wxString& aService, const wxString& aKey ) override
    {
        m_Secrets->erase( keyFor( aService, aKey ) );
        return true;
    }

    static std::string keyFor( const wxString& aService, const wxString& aKey )
    {
        return aService.ToStdString() + "|" + aKey.ToStdString();
    }

private:
    std::shared_ptr<SECRET_MAP> m_Secrets;
};


wxString tempConfigPath()
{
    wxString path = wxFileName::CreateTempFileName( wxS( "kisurf_ai_model" ) );
    wxRemoveFile( path );
    return path;
}


std::string readFile( const wxString& aPath )
{
    std::ifstream stream( aPath.ToStdString(), std::ios::binary );
    return std::string( std::istreambuf_iterator<char>( stream ), std::istreambuf_iterator<char>() );
}


AI_MODEL_PROFILE makeProfile( const wxString& aId, const wxString& aName, const wxString& aBaseUrl,
                              const wxString& aModel, const wxString& aApiKey )
{
    AI_MODEL_PROFILE profile;
    profile.m_Id = aId;
    profile.m_Name = aName;
    profile.m_ProviderKind = AI_MODEL_PROVIDER_KIND::OpenAiCompatible;
    profile.m_BaseUrl = aBaseUrl;
    profile.m_Model = aModel;
    profile.m_ApiKey = aApiKey;
    profile.m_ContextLengthTokens = 128000;
    profile.Normalize();
    return profile;
}
} // namespace

BOOST_AUTO_TEST_SUITE( AiModelConfig )


BOOST_AUTO_TEST_CASE( DefaultsCreateOneActiveOpenAiProfile )
{
    AI_MODEL_CONFIG config;
    config.Normalize();

    BOOST_REQUIRE_EQUAL( config.m_Profiles.size(), 1 );
    const AI_MODEL_PROFILE* profile = config.ActiveProfile();
    BOOST_REQUIRE( profile );
    BOOST_CHECK_EQUAL( profile->m_Id, wxString( wxS( "default" ) ) );
    BOOST_CHECK_EQUAL( profile->m_Name, wxString( wxS( "Default" ) ) );
    BOOST_CHECK( profile->m_ProviderKind == AI_MODEL_PROVIDER_KIND::OpenAiCompatible );
    BOOST_CHECK_EQUAL( profile->m_BaseUrl, wxString( wxS( "https://sub2api.wenming-dev.org/v1" ) ) );
    BOOST_CHECK_EQUAL( profile->m_Model, AI_PROVIDER_SETTINGS::DefaultModel() );
    BOOST_CHECK_EQUAL( profile->m_ContextLengthTokens, 0u );
    BOOST_CHECK( profile->m_ApiKey.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( NewProfileIdsAreStableShapeAndUnique )
{
    const wxString first = AiCreateModelProfileId();
    const wxString second = AiCreateModelProfileId();

    BOOST_CHECK( first.StartsWith( wxS( "profile-" ) ) );
    BOOST_CHECK( second.StartsWith( wxS( "profile-" ) ) );
    BOOST_CHECK_NE( first, second );
}


BOOST_AUTO_TEST_CASE( DefaultContextLengthUsesEightyPercentOutputTokenLimit )
{
    BOOST_CHECK_EQUAL( AI_PROVIDER_SETTINGS::DefaultContextLengthTokens(), static_cast<size_t>( 200000 ) );
    BOOST_CHECK_EQUAL( AI_PROVIDER_SETTINGS::OutputTokenLimitForContextLength( 0 ), static_cast<size_t>( 160000 ) );
    BOOST_CHECK_EQUAL( AI_PROVIDER_SETTINGS::OutputTokenLimitForContextLength( 128000 ),
                       static_cast<size_t>( 102400 ) );
}


BOOST_AUTO_TEST_CASE( StorePersistsMultipleProfilesAndIndependentSecrets )
{
    wxString path = tempConfigPath();
    auto     secrets = std::make_shared<MEMORY_SECRET_BACKEND::SECRET_MAP>();

    AI_MODEL_CONFIG config;
    config.m_Profiles = { makeProfile( wxS( "official" ), wxS( "OpenAI" ), wxS( "https://api.openai.com/v1/" ),
                                       wxS( "official-model" ), wxS( "official-key" ) ),
                          makeProfile( wxS( "router" ), wxS( "OpenRouter" ), wxS( "https://openrouter.ai/api/v1/" ),
                                       wxS( "router-model" ), wxS( "router-key" ) ) };
    config.m_ActiveProfileId = wxS( "router" );
    config.m_Profiles[1].m_ContextLengthTokens = 0;

    wxString              error;
    AI_MODEL_CONFIG_STORE saveStore( path, std::make_unique<MEMORY_SECRET_BACKEND>( secrets ) );

    BOOST_REQUIRE_MESSAGE( saveStore.Save( config, &error ), error.ToStdString() );

    std::string payload = readFile( path );
    BOOST_CHECK( payload.find( "official-key" ) == std::string::npos );
    BOOST_CHECK( payload.find( "router-key" ) == std::string::npos );
    BOOST_CHECK( payload.find( "\"schema_version\": 1" ) != std::string::npos );
    BOOST_CHECK( payload.find( "\"active_profile_id\": \"router\"" ) != std::string::npos );
    BOOST_CHECK( payload.find( "OpenAI" ) != std::string::npos );
    BOOST_CHECK( payload.find( "OpenRouter" ) != std::string::npos );

    AI_MODEL_CONFIG       loaded;
    AI_MODEL_CONFIG_STORE loadStore( path, std::make_unique<MEMORY_SECRET_BACKEND>( secrets ) );

    BOOST_REQUIRE_MESSAGE( loadStore.Load( loaded, &error ), error.ToStdString() );
    BOOST_REQUIRE_EQUAL( loaded.m_Profiles.size(), 2 );
    BOOST_REQUIRE( loaded.ActiveProfile() );
    BOOST_CHECK_EQUAL( loaded.ActiveProfile()->m_Name, wxString( wxS( "OpenRouter" ) ) );
    BOOST_CHECK_EQUAL( loaded.m_Profiles[0].m_ContextLengthTokens, 128000u );
    BOOST_CHECK_EQUAL( loaded.ActiveProfile()->m_ContextLengthTokens, 0u );
    BOOST_CHECK_EQUAL( loaded.m_Profiles.at( 0 ).m_ApiKey, wxString( wxS( "official-key" ) ) );
    BOOST_CHECK_EQUAL( loaded.m_Profiles.at( 1 ).m_ApiKey, wxString( wxS( "router-key" ) ) );
    BOOST_CHECK_EQUAL( loaded.m_Profiles.at( 1 ).m_BaseUrl, wxString( wxS( "https://openrouter.ai/api/v1" ) ) );
}


BOOST_AUTO_TEST_CASE( RemovingProfileDeletesItsSecret )
{
    wxString              path = tempConfigPath();
    auto                  secrets = std::make_shared<MEMORY_SECRET_BACKEND::SECRET_MAP>();
    AI_MODEL_CONFIG_STORE store( path, std::make_unique<MEMORY_SECRET_BACKEND>( secrets ) );

    AI_MODEL_CONFIG config;
    config.m_Profiles = { makeProfile( wxS( "keep" ), wxS( "Keep" ), wxS( "https://keep.example/v1" ),
                                       wxS( "keep-model" ), wxS( "keep-key" ) ),
                          makeProfile( wxS( "remove" ), wxS( "Remove" ), wxS( "https://remove.example/v1" ),
                                       wxS( "remove-model" ), wxS( "remove-key" ) ) };
    config.m_ActiveProfileId = wxS( "keep" );

    wxString error;
    BOOST_REQUIRE_MESSAGE( store.Save( config, &error ), error.ToStdString() );

    const std::string removedSecretKey = MEMORY_SECRET_BACKEND::keyFor(
            AI_MODEL_CONFIG_STORE::SecretServiceName(), AI_MODEL_CONFIG_STORE::SecretKeyForProfile( wxS( "remove" ) ) );
    BOOST_CHECK( secrets->contains( removedSecretKey ) );

    config.m_Profiles.erase( config.m_Profiles.begin() + 1 );
    BOOST_REQUIRE_MESSAGE( store.Save( config, &error ), error.ToStdString() );
    BOOST_CHECK( !secrets->contains( removedSecretKey ) );
}


BOOST_AUTO_TEST_CASE( MissingSettingsFileDoesNotLoadOrphanSecret )
{
    wxString path = tempConfigPath();
    auto     secrets = std::make_shared<MEMORY_SECRET_BACKEND::SECRET_MAP>();

    ( *secrets )[MEMORY_SECRET_BACKEND::keyFor( AI_MODEL_CONFIG_STORE::SecretServiceName(),
                                                AI_MODEL_CONFIG_STORE::SecretKeyForProfile( wxS( "default" ) ) )] =
            wxS( "orphan-key" );

    AI_MODEL_CONFIG       loaded;
    wxString              error;
    AI_MODEL_CONFIG_STORE store( path, std::make_unique<MEMORY_SECRET_BACKEND>( secrets ) );

    BOOST_REQUIRE_MESSAGE( store.Load( loaded, &error ), error.ToStdString() );
    BOOST_REQUIRE( loaded.ActiveProfile() );
    BOOST_CHECK( loaded.ActiveProfile()->m_ApiKey.IsEmpty() );
}


BOOST_AUTO_TEST_CASE( LegacySingleConfigSchemaIsRejected )
{
    const wxString    path = tempConfigPath();
    const std::string legacy = R"({"provider":"openai-compatible","base_url":"https://old.example/v1","model":"old"})";
    {
        std::ofstream stream( path.ToStdString(), std::ios::binary );
        stream << legacy;
    }

    AI_MODEL_CONFIG       loaded;
    wxString              error;
    AI_MODEL_CONFIG_STORE store(
            path, std::make_unique<MEMORY_SECRET_BACKEND>( std::make_shared<MEMORY_SECRET_BACKEND::SECRET_MAP>() ) );

    BOOST_CHECK( !store.Load( loaded, &error ) );
    BOOST_CHECK( error.Contains( wxS( "current model profile schema" ) ) );
}


BOOST_AUTO_TEST_CASE( OpenAiFactoryUsesSelectedProfile )
{
    AI_MODEL_PROFILE profile = makeProfile( wxS( "unit" ), wxS( "Unit" ), wxS( "https://unit.example.test/v1" ),
                                            wxS( "unit-model" ), wxS( "unit-test-key" ) );

    bool                         handlerCalled = false;
    std::unique_ptr<AI_PROVIDER> provider = MakeAiProviderFromProfile(
            profile,
            [&]( const AI_HTTP_REQUEST& aRequest, AI_HTTP_RESPONSE& aResponse, wxString& aError )
            {
                wxUnusedVar( aError );
                handlerCalled = true;

                BOOST_CHECK_EQUAL( aRequest.m_Url, wxString( wxS( "https://unit.example.test/v1/chat/completions" ) ) );
                BOOST_CHECK_EQUAL( aRequest.HeaderValue( wxS( "Authorization" ) ),
                                   wxString( wxS( "Bearer unit-test-key" ) ) );

                nlohmann::json body = nlohmann::json::parse( aRequest.m_Body.ToStdString() );
                BOOST_CHECK_EQUAL( body["model"].get<std::string>(), "unit-model" );

                aResponse.m_StatusCode = 200;
                aResponse.m_Body = wxS( "{\"choices\":[{\"message\":{\"content\":\"configured\"}}]}" );
                return true;
            } );

    AI_PROVIDER_REQUEST request;
    request.m_UserText = wxS( "hello configured model" );

    AI_PROVIDER_RESPONSE response = provider->Generate( request );

    BOOST_CHECK( handlerCalled );
    BOOST_CHECK_EQUAL( response.m_Body, wxString( wxS( "configured" ) ) );
}


BOOST_AUTO_TEST_CASE( AnthropicCompatibleProfileReportsUnsupportedRuntime )
{
    AI_MODEL_PROFILE profile;
    profile.m_Id = wxS( "anthropic" );
    profile.m_Name = wxS( "Anthropic" );
    profile.m_ProviderKind = AI_MODEL_PROVIDER_KIND::AnthropicCompatible;
    profile.m_BaseUrl = wxS( "https://anthropic.example.test/v1" );
    profile.m_Model = wxS( "claude-test" );
    profile.m_ApiKey = wxS( "unit-test-key" );

    std::unique_ptr<AI_PROVIDER> provider = MakeAiProviderFromProfile( profile );

    AI_PROVIDER_REQUEST request;
    request.m_RequestId = 9;
    request.m_UserText = wxS( "try anthropic" );

    AI_PROVIDER_RESPONSE response = provider->Generate( request );

    BOOST_CHECK_EQUAL( response.m_RequestId, 9 );
    BOOST_CHECK( response.m_Body.Contains( wxS( "Anthropic-compatible" ) ) );
    BOOST_CHECK( response.m_Body.Contains( wxS( "not implemented" ) ) );
}


BOOST_AUTO_TEST_SUITE_END()
