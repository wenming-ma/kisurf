#include <boost/test/unit_test.hpp>
#include <kisurf/ai/ai_model_settings_dialog_base.h>

#include <type_traits>
#include <wx/dialog.h>

BOOST_AUTO_TEST_SUITE( AiModelSettingsDialog )


template <typename T, typename = void>
struct HAS_RESEARCH_FOLDER_CONTROL : std::false_type
{
};


template <typename T>
struct HAS_RESEARCH_FOLDER_CONTROL<T, std::void_t<decltype( &T::m_ResearchFolder )>> : std::true_type
{
};


template <typename T, typename = void>
struct HAS_RESEARCH_FOLDER_BROWSE_BUTTON : std::false_type
{
};


template <typename T>
struct HAS_RESEARCH_FOLDER_BROWSE_BUTTON<T, std::void_t<decltype( &T::m_ResearchFolderBrowse )>> : std::true_type
{
};


class AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST : public AI_MODEL_SETTINGS_DIALOG_BASE
{
public:
    explicit AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST( wxWindow* aParent ) :
            AI_MODEL_SETTINGS_DIALOG_BASE( aParent )
    {
    }

    static constexpr bool HasProviderChoice()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_ProviderChoice )>;
    }

    static constexpr bool HasProfileChoice()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_ProfileChoice )>;
    }

    static constexpr bool HasBaseUrl()
    {
        return std::is_member_object_pointer_v<decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_BaseUrl )>;
    }

    static constexpr bool HasModel()
    {
        return std::is_member_object_pointer_v<decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_Model )>;
    }

    static constexpr bool HasApiKey()
    {
        return std::is_member_object_pointer_v<decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_ApiKey )>;
    }

    static constexpr bool HasContextLength()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_ContextLength )>;
    }

    static constexpr bool HasNewProfileButton()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_NewProfileButton )>;
    }

    static constexpr bool HasDeleteProfileButton()
    {
        return std::is_member_object_pointer_v<
                decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_DeleteProfileButton )>;
    }

    static constexpr bool HasResearchFolder()
    {
        return HAS_RESEARCH_FOLDER_CONTROL<AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST>::value;
    }

    static constexpr bool HasResearchFolderBrowseButton()
    {
        return HAS_RESEARCH_FOLDER_BROWSE_BUTTON<AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST>::value;
    }

    static constexpr bool HasHelpText()
    {
        return std::is_member_object_pointer_v<decltype( &AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::m_HelpText )>;
    }
};


BOOST_AUTO_TEST_CASE( DialogBaseExposesGeneratedSettingsSurface )
{
    BOOST_CHECK( (std::is_base_of_v<wxDialog, AI_MODEL_SETTINGS_DIALOG_BASE>) );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasProfileChoice() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasProviderChoice() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasBaseUrl() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasModel() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasApiKey() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasContextLength() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasNewProfileButton() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasDeleteProfileButton() );
    BOOST_CHECK( !AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasResearchFolder() );
    BOOST_CHECK( !AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasResearchFolderBrowseButton() );
    BOOST_CHECK( AI_MODEL_SETTINGS_DIALOG_BASE_SURFACE_TEST::HasHelpText() );
}


BOOST_AUTO_TEST_SUITE_END()
