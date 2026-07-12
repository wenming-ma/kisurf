#pragma once

#include <kicommon.h>
#include <oauth/secure_token_store.h>

#include <memory>
#include <vector>
#include <wx/string.h>

enum class AI_MODEL_PROVIDER_KIND
{
    OpenAiCompatible,
    AnthropicCompatible
};

struct KICOMMON_API AI_MODEL_PROFILE
{
    wxString               m_Id;
    wxString               m_Name;
    AI_MODEL_PROVIDER_KIND m_ProviderKind = AI_MODEL_PROVIDER_KIND::OpenAiCompatible;
    wxString               m_BaseUrl;
    wxString               m_Model;
    wxString               m_ApiKey;
    size_t                 m_ContextLengthTokens = 0;

    void Normalize();
};

struct KICOMMON_API AI_MODEL_CONFIG
{
    wxString                      m_ActiveProfileId;
    std::vector<AI_MODEL_PROFILE> m_Profiles;

    void Normalize();

    AI_MODEL_PROFILE*       ActiveProfile();
    const AI_MODEL_PROFILE* ActiveProfile() const;
};

KICOMMON_API wxString               AiModelProviderKindToken( AI_MODEL_PROVIDER_KIND aKind );
KICOMMON_API wxString               AiModelProviderKindLabel( AI_MODEL_PROVIDER_KIND aKind );
KICOMMON_API AI_MODEL_PROVIDER_KIND AiModelProviderKindFromToken( const wxString& aToken );
KICOMMON_API wxString               AiCreateModelProfileId();
KICOMMON_API AI_MODEL_PROFILE       AiDefaultModelProfile();

class KICOMMON_API AI_MODEL_CONFIG_STORE
{
public:
    AI_MODEL_CONFIG_STORE();
    AI_MODEL_CONFIG_STORE( wxString aPath, std::unique_ptr<OAUTH_SECRET_BACKEND> aSecretBackend =
                                                   std::make_unique<PLATFORM_SECRET_BACKEND>() );

    bool Load( AI_MODEL_CONFIG& aConfig, wxString* aError = nullptr ) const;
    bool Save( const AI_MODEL_CONFIG& aConfig, wxString* aError = nullptr ) const;

    const wxString& Path() const { return m_Path; }

    static wxString         DefaultConfigPath();
    static AI_MODEL_CONFIG  LoadUserConfig( wxString* aError = nullptr );
    static AI_MODEL_PROFILE LoadActiveUserProfile( wxString* aError = nullptr );
    static wxString         SecretServiceName();
    static wxString         SecretKeyForProfile( const wxString& aProfileId );

private:
    wxString                              m_Path;
    std::unique_ptr<OAUTH_SECRET_BACKEND> m_SecretBackend;
};
