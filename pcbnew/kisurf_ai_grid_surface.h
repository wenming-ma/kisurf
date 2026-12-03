// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <functional>
#include <memory>
#include <vector>
#include <wx/event.h>
#include <wx/weakref.h>
#include <wx/grid.h>

class AI_AGENT_PANEL_MODEL;
struct AI_NEXT_ACTION_CONTEXT_VERSION;
struct AI_PANEL_STATE_RECORD;
class AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO;
class PCB_EDIT_FRAME;

class KISURF_AI_GRID_SURFACE : public wxEvtHandler
{
public:
    struct PAGE
    {
        wxWindow* root = nullptr;
        wxString id, title, tablePrefix, tableTitle;
    };

    KISURF_AI_GRID_SURFACE( PCB_EDIT_FRAME&, wxWindow&, std::function<PAGE()> );
    ~KISURF_AI_GRID_SURFACE() override;
    bool IsShown() const;
    bool HasCommittedCellEvent() const;
    void ObservePage( wxWindow& aRoot );
    AI_PANEL_STATE_RECORD SemanticPanelStateRecord() const;
    bool PreviewAiSuggestion( AI_AGENT_PANEL_MODEL&, uint64_t );
    bool AcceptAiSuggestion( AI_AGENT_PANEL_MODEL&, uint64_t, const AI_NEXT_ACTION_CONTEXT_VERSION&, wxString& );
    void ClearPreview();

private:
    void onSelect( wxGridEvent& );
    void onChange( wxGridEvent& );
    void onKey( wxKeyEvent& );
    void notify( wxGrid&, const wxString& );
    PCB_EDIT_FRAME& m_frame;
    wxWindow& m_dialog;
    std::function<PAGE()> m_page;
    uint64_t m_instance;
    wxWeakRef<wxWindow> m_eventRoot;
    wxString m_eventState;
    uint64_t m_previewId = 0;
    uint64_t m_suggestionId = 0;
    wxWeakRef<wxWindow> m_previewRoot;
    wxString m_reviewedState;
    bool m_writing = false;
    std::vector<wxWeakRef<wxGrid>> m_observed;
    std::vector<std::unique_ptr<AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO>> m_io;
};
