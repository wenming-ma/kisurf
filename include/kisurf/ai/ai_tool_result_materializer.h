#pragma once

#include <kicommon.h>

#include <cstddef>
#include <functional>

#include <wx/string.h>

class AI_ARTIFACT_STORE;
class AI_TOOL_REGISTRY;
struct AI_PROVIDER_REQUEST;
struct AI_TOOL_CALL_RECORD;


inline constexpr size_t AI_MODEL_VISIBLE_TOOL_RESULT_MAX_BYTES = 50 * 1024;
inline constexpr size_t AI_ARTIFACT_READ_MAX_BYTES = 16 * 1024;


struct KICOMMON_API AI_TOOL_RESULT_MATERIALIZATION
{
    wxString m_ModelVisibleResultJson;
    bool     m_Truncated = false;
    bool     m_ArtifactStored = false;
    wxString m_ArtifactUri;
    wxString m_ArtifactHash;
    wxString m_ArchiveError;
    size_t   m_OriginalBytes = 0;
    size_t   m_ModelVisibleBytes = 0;
};


KICOMMON_API AI_TOOL_RESULT_MATERIALIZATION AiMaterializeToolResultForModel(
        AI_ARTIFACT_STORE* aStore, const AI_PROVIDER_REQUEST& aRequest, const AI_TOOL_CALL_RECORD& aToolCall,
        const wxString& aAgentKind, size_t aMaxModelBytes = AI_MODEL_VISIBLE_TOOL_RESULT_MAX_BYTES );


KICOMMON_API void RegisterArtifactReadTool( AI_TOOL_REGISTRY&                   aRegistry,
                                            std::function<AI_ARTIFACT_STORE*()> aStoreProvider );
