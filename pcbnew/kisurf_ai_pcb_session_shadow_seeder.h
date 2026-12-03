#pragma once

#include <kisurf/ai/ai_session_tool_call_handler.h>

#include <functional>
#include <wx/string.h>

class BOARD;
class BOARD_ITEM;
class FOOTPRINT;

void KisurfAiPcbRecordLiveItemAlias( BOARD& aBoard, const BOARD_ITEM& aItem,
                                     const wxString& aAlias );
wxString KisurfAiPcbLiveItemAlias( const BOARD& aBoard,
                                   const BOARD_ITEM& aItem );
void KisurfAiPcbForgetLiveItemAlias( BOARD& aBoard, const BOARD_ITEM& aItem );

class KISURF_AI_PCB_SESSION_SHADOW_SEEDER : public AI_SESSION_SHADOW_BOARD_SEEDER
{
public:
    using BOARD_PROVIDER = std::function<BOARD*()>;

    struct SEED_OPTIONS
    {
        bool m_IncludeFootprints = true;
    };

    explicit KISURF_AI_PCB_SESSION_SHADOW_SEEDER( BOARD& aBoard,
                                                  SEED_OPTIONS aOptions = {} );
    explicit KISURF_AI_PCB_SESSION_SHADOW_SEEDER( BOARD_PROVIDER aBoardProvider,
                                                  SEED_OPTIONS aOptions = {},
                                                  std::function<FOOTPRINT*()> aAttached = {} );

    void Seed( AI_EXECUTION_SESSION& aSession ) override;

private:
    BOARD_PROVIDER m_BoardProvider;
    SEED_OPTIONS   m_Options;
    std::function<FOOTPRINT*()> m_attached;
};
