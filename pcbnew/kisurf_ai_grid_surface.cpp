// SPDX-License-Identifier: GPL-2.0-or-later
#include "kisurf_ai_grid_surface.h"

#include <pcb_edit_frame.h>
#include <kisurf_ai_pcb_suggestion_review.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_panel_state_wx_adapter.h>
#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf/ai/ai_structured_surface_apply_adapter.h>
#include <kisurf/ai/ai_structured_surface_preview_adapter.h>
#include <wx/scopeguard.h>
#include <algorithm>

KISURF_AI_GRID_SURFACE::KISURF_AI_GRID_SURFACE( PCB_EDIT_FRAME& frame, wxWindow& dialog,
                                                std::function<PAGE()> page ) :
        m_frame( frame ), m_dialog( dialog ), m_page( std::move( page ) )
{
    static uint64_t instance = 0; // Dialogs are created on the editor thread.
    m_instance = ++instance;
    m_frame.m_aiGridSurfaces.push_back( this );
    dialog.Bind( wxEVT_CHAR_HOOK, &KISURF_AI_GRID_SURFACE::onKey, this );
}

KISURF_AI_GRID_SURFACE::~KISURF_AI_GRID_SURFACE()
{
    ClearPreview();
    std::erase( m_frame.m_aiGridSurfaces, this );
}

bool KISURF_AI_GRID_SURFACE::IsShown() const
{
    return m_dialog.IsShownOnScreen();
}

bool KISURF_AI_GRID_SURFACE::HasCommittedCellEvent() const
{
    return m_eventRoot && m_eventRoot.get() == m_page().root
           && SemanticPanelStateRecord().m_StateJson == m_eventState;
}

AI_PANEL_STATE_RECORD KISURF_AI_GRID_SURFACE::SemanticPanelStateRecord() const
{
    const PAGE page = m_page();
    if( !page.root )
        return {};
    return AiPanelStateRecordFromWxWindowGrids( *page.root, page.id, page.title,
                                               page.tablePrefix, page.tableTitle, m_instance );
}

void KISURF_AI_GRID_SURFACE::ObservePage( wxWindow& root )
{
    m_eventRoot = nullptr;
    m_eventState.clear();
    for( wxGrid* grid : AiPageGrids( root ) )
    {
        if( std::any_of( m_observed.begin(), m_observed.end(),
                         [grid]( const auto& w ) { return w.get() == grid; } ) )
            continue;
        m_observed.emplace_back( grid );
        grid->Bind( wxEVT_GRID_SELECT_CELL, &KISURF_AI_GRID_SURFACE::onSelect, this );
        grid->Bind( wxEVT_GRID_CELL_CHANGED, &KISURF_AI_GRID_SURFACE::onChange, this );
    }
}

void KISURF_AI_GRID_SURFACE::onSelect( wxGridEvent& event )
{
    auto* grid = dynamic_cast<wxGrid*>( event.GetEventObject() );
    if( grid && grid->GetGridCursorRow() >= 0 && grid->GetGridCursorCol() >= 0
        && ( grid->GetGridCursorRow() != event.GetRow() || grid->GetGridCursorCol() != event.GetCol() ) )
        notify( *grid, wxS( "grid_cell_left" ) );
    event.Skip();
}

void KISURF_AI_GRID_SURFACE::onChange( wxGridEvent& event )
{
    if( auto* grid = dynamic_cast<wxGrid*>( event.GetEventObject() ) )
        notify( *grid, wxS( "grid_changed" ) );
    event.Skip();
}

void KISURF_AI_GRID_SURFACE::notify( wxGrid& grid, const wxString& reason )
{
    if( m_writing || !IsShown() )
        return;
    ClearPreview();
    const PAGE page = m_page();
    if( !page.root || ( page.root != &grid && !page.root->IsDescendant( &grid ) ) )
        return;
    // SELECT_CELL runs before wxGrid updates its cursor. Authorize only the
    // resulting native slot, never a canvas notification delivered on dialog open.
    CallAfter( [this, root = wxWeakRef<wxWindow>( page.root ), reason]()
    {
        if( !root || !IsShown() || m_page().root != root.get() )
            return;
        m_eventRoot = root;
        m_eventState = SemanticPanelStateRecord().m_StateJson;
        m_frame.NotifyAiPanelSemanticStateChanged( reason );
    } );
}

void KISURF_AI_GRID_SURFACE::onKey( wxKeyEvent& event )
{
    const int key = event.GetKeyCode();
    if( m_suggestionId && event.GetModifiers() == wxMOD_NONE && ( key == WXK_TAB || key == WXK_ESCAPE ) )
    {
        for( auto* w = wxWindow::FindFocus(); w && w != &m_dialog; w = w->GetParent() )
        {
            if( auto* grid = dynamic_cast<wxGrid*>( w ) )
            {
                if( !grid->IsCellEditControlShown() && m_frame.HandleAiTableSuggestionKey( m_suggestionId, key ) )
                    return;
                break;
            }
        }
    }
    event.Skip();
}

bool KISURF_AI_GRID_SURFACE::PreviewAiSuggestion( AI_AGENT_PANEL_MODEL& model, uint64_t id )
{
    ClearPreview();
    const PAGE page = m_page();
    if( !page.root || !IsShown() )
        return false;

    AI_COMPOSITE_PREVIEW_ADAPTER composite;
    std::vector<std::unique_ptr<AI_STRUCTURED_SURFACE_PREVIEW_ADAPTER>> adapters;
    const auto grids = AiPageGrids( *page.root );
    for( size_t i = 0; i < grids.size(); ++i )
    {
        m_io.push_back( std::make_unique<AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO>( *grids[i] ) );
        adapters.push_back( std::make_unique<AI_STRUCTURED_SURFACE_PREVIEW_ADAPTER>(
                *m_io.back(), page.id, AiGridTableId( page.tablePrefix, grids.size(), i ) ) );
        composite.AddAdapter( *adapters.back() );
    }
    if( adapters.empty() )
        return false;
    AI_PREVIEW_MANAGER preview( composite );
    const bool ok = model.PreviewSuggestion( id, preview );
    m_previewId = preview.CurrentPreviewId();
    const auto& overlays = preview.CurrentPreviewOverlays();
    const size_t expected = std::count_if( overlays.begin(), overlays.end(), []( const auto& overlay )
    {
        return overlay.m_OverlayKind == wxS( "structured_surface_patch" );
    } );
    size_t shown = 0;
    for( const auto& a : adapters )
        shown += a->ShownTargetCount();
    if( ok && expected && expected == shown )
    {
        m_suggestionId = id;
        m_previewRoot = page.root;
        m_reviewedState = SemanticPanelStateRecord().m_StateJson;
        return true;
    }
    preview.ClearPreview();
    ClearPreview();
    return false;
}

bool KISURF_AI_GRID_SURFACE::AcceptAiSuggestion( AI_AGENT_PANEL_MODEL& model, uint64_t id,
        const AI_NEXT_ACTION_CONTEXT_VERSION& context, wxString& failure )
{
    AI_REVIEWED_GRID_PAGE_BACKEND backend( [&]( std::vector<AI_REVIEWED_GRID_CELL>& cells, wxString& error )
    {
        if( !m_previewId || !m_previewRoot || id != m_suggestionId || !IsShown()
            || m_page().root != m_previewRoot.get() || SemanticPanelStateRecord().m_StateJson != m_reviewedState )
        {
            error = _( "The displayed table or its contents have changed." );
            return false;
        }
        for( const auto& io : m_io )
            if( !io->CollectReviewedCells( m_previewId, cells, error ) )
                return false;
        return true;
    } );
    wxON_BLOCK_EXIT_SET( m_writing, false );
    m_writing = true;
    const bool ok = AcceptAiGridSuggestion( model, id, backend, context, failure );
    ClearPreview();
    return ok;
}

void KISURF_AI_GRID_SURFACE::ClearPreview()
{
    if( m_previewId )
        for( const auto& io : m_io )
            io->ClearPreview( m_previewId );
    m_previewId = m_suggestionId = 0;
    m_previewRoot = nullptr;
    m_reviewedState.clear();
    m_io.clear();
}
