/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <pcb_edit_frame.h>
#include <panel_setup_layers.h>
#include <panel_setup_defaults.h>
#include <panel_setup_constraints.h>
#include <panel_setup_tracks_and_vias.h>
#include <panel_setup_mask_and_paste.h>
#include <../board_stackup_manager/panel_board_stackup.h>
#include <../board_stackup_manager/panel_board_finish.h>
#include <confirm.h>
#include <board_design_settings.h>
#include <widgets/wx_infobar.h>
#include <kiface_base.h>
#include <drc/drc_item.h>
#include <dialog_import_settings.h>
#include <pcb_io/pcb_io.h>
#include <pcb_io/pcb_io_mgr.h>
#include <panel_embedded_files.h>
#include <dialogs/panel_setup_severities.h>
#include <kisurf/ai/ai_agent_panel_model.h>
#include <kisurf/ai/ai_panel_state_wx_adapter.h>
#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf/ai/ai_structured_surface_apply_adapter.h>
#include <kisurf/ai/ai_structured_surface_preview_adapter.h>
#include <kisurf_ai_pcb_suggestion_review.h>
#include <wx/scopeguard.h>
#include <dialogs/panel_setup_rules.h>
#include <dialogs/panel_setup_teardrops.h>
#include <dialogs/panel_setup_zones.h>
#include <dialogs/panel_setup_tuning_patterns.h>
#include <dialogs/panel_setup_netclasses.h>
#include <dialogs/panel_assign_component_classes.h>
#include <dialogs/panel_setup_tuning_profiles.h>
#include <panel_text_variables.h>
#include <project.h>
#include <project/project_file.h>
#include <settings/settings_manager.h>
#include <widgets/resettable_panel.h>
#include <widgets/wx_progress_reporters.h>
#include <wildcards_and_files_ext.h>

#include "dialog_board_setup.h"

#include <advanced_config.h>
#include <dialog_board_setup.h>
#include <footprint.h>

#include <algorithm>
#include <cctype>
#include <memory>
#include <vector>
#include <wx/grid.h>


#define RESOLVE_PAGE( T, pageIndex ) static_cast<T*>( m_treebook->ResolvePage( pageIndex ) )

namespace
{
wxString aiPageSlug( const wxString& aText )
{
    wxString slug;
    bool     previousWasSeparator = false;

    for( wxUniChar ch : aText )
    {
        const char c = static_cast<char>( ch.GetValue() );

        if( c >= 'A' && c <= 'Z' )
        {
            slug << static_cast<wxChar>( std::tolower( c ) );
            previousWasSeparator = false;
        }
        else if( c >= 'a' && c <= 'z' )
        {
            slug << static_cast<wxChar>( c );
            previousWasSeparator = false;
        }
        else if( c >= '0' && c <= '9' )
        {
            slug << static_cast<wxChar>( c );
            previousWasSeparator = false;
        }
        else if( !previousWasSeparator && !slug.IsEmpty() )
        {
            slug << wxS( "_" );
            previousWasSeparator = true;
        }
    }

    while( slug.EndsWith( wxS( "_" ) ) )
        slug.RemoveLast();

    if( slug.IsEmpty() )
        slug = wxS( "page" );

    return slug;
}


void collectAiPreviewGrids( wxWindow& aRoot, std::vector<wxGrid*>& aGrids )
{
    if( wxGrid* grid = dynamic_cast<wxGrid*>( &aRoot ) )
        aGrids.push_back( grid );

    const wxWindowList& children = aRoot.GetChildren();

    for( wxWindowList::compatibility_iterator node = children.GetFirst();
         node; node = node->GetNext() )
    {
        if( wxWindow* child = node->GetData() )
            collectAiPreviewGrids( *child, aGrids );
    }
}


wxString aiBoardSetupGridTableId( const wxString& aPageSlug, size_t aGridCount,
                                  size_t aGridIndex )
{
    wxString tableId = aPageSlug;

    if( tableId.IsEmpty() )
        tableId = wxS( "grid" );

    tableId << wxS( ".grid" );

    if( aGridCount > 1 )
        tableId << aGridIndex;

    return tableId;
}
} // namespace

DIALOG_BOARD_SETUP::DIALOG_BOARD_SETUP( PCB_EDIT_FRAME* aFrame, wxWindow* aParentWindow ) :
        PAGED_DIALOG( aParentWindow ? aParentWindow : aFrame, _( "Board Setup" ), false, false,
                      _( "Import Settings from Another Board..." ), wxSize( 980, 600 ) ),
        m_frame( aFrame ),
        m_layers( nullptr ),
        m_boardFinish( nullptr ),
        m_physicalStackup( nullptr ),
        m_zones( nullptr ),
        m_tuningProfiles( nullptr ),
        m_netClasses( nullptr ),
        m_currentPage( 0 ),
        m_layersPage( 0 ),
        m_physicalStackupPage( 0 ),
        m_boardFinishPage( 0 ),
        m_defaultsPage( 0 ),
        m_formattingPage( 0 ),
        m_maskAndPastePage( 0 ),
        m_constraintsPage( 0 ),
        m_tracksAndViasPage( 0 ),
        m_teardropsPage( 0 ),
        m_tuningPatternsPage( 0 ),
        m_netclassesPage( 0 ),
        m_customRulesPage( 0 ),
        m_severitiesPage( 0 ),
        m_tuningProfilesPage( 0 )
{
    SetEvtHandlerEnabled( false );

    /*
     * WARNING: If you change page names you MUST update calls to ShowBoardSetupDialog().
     */

    m_treebook->AddPage( new wxPanel( GetTreebook() ), _( "Board Stackup" ) );

    /*
     * WARNING: Code currently relies on the layers setup coming before the physical stackup panel,
     * and thus transferring data to the board first.  See comment in
     * PANEL_SETUP_BOARD_STACKUP::TransferDataFromWindow and rework this logic if it is determined
     * that the order of these pages should be changed.
     */
    m_layersPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_LAYERS( aParent, m_frame );
            },  _( "Board Editor Layers" ) );

    m_physicalStackupPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                m_layers = RESOLVE_PAGE( PANEL_SETUP_LAYERS, m_layersPage );
                m_boardFinish = RESOLVE_PAGE( PANEL_SETUP_BOARD_FINISH, m_boardFinishPage );
                return new PANEL_SETUP_BOARD_STACKUP( aParent, m_frame, m_layers, m_boardFinish );
            },  _( "Physical Stackup" ) );

    m_boardFinishPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_BOARD_FINISH( aParent, m_frame );
            }, _( "Board Finish" ) );

    m_maskAndPastePage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_MASK_AND_PASTE( aParent, m_frame );
            }, _( "Solder Mask/Paste" ) );

    m_treebook->AddPage( new wxPanel( GetTreebook() ), _( "Text & Graphics" ) );

    m_defaultsPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_DEFAULTS( aParent, m_frame );
            }, _( "Defaults" ) );

    m_formattingPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_FORMATTING( aParent, m_frame );
            }, _( "Formatting" ) );

    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_TEXT_VARIABLES( aParent, &Prj() );
            }, _( "Text Variables" ) );

    m_treebook->AddPage( new wxPanel( GetTreebook() ), _( "Design Rules" ) );

    m_constraintsPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_CONSTRAINTS( aParent, m_frame );
            }, _( "Constraints" ) );

    m_tracksAndViasPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_TRACKS_AND_VIAS( aParent, m_frame );
            },  _( "Pre-defined Sizes" ) );

    m_zonesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_ZONES( aParent, m_frame, m_frame->GetBoard()->GetDesignSettings() );
            },
            _( "Zones" ) );

    m_teardropsPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_TEARDROPS( aParent, m_frame );
            }, _( "Teardrops" ) );

    m_tuningPatternsPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                BOARD_DESIGN_SETTINGS& bds = m_frame->GetBoard()->GetDesignSettings();

                return new PANEL_SETUP_TUNING_PATTERNS( aParent, m_frame,
                                                        bds.m_SingleTrackMeanderSettings,
                                                        bds.m_DiffPairMeanderSettings,
                                                        bds.m_SkewMeanderSettings );
            }, _( "Length-tuning Patterns" ) );

    m_tuningProfilesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                BOARD* board = m_frame->GetBoard();
                return new PANEL_SETUP_TUNING_PROFILES( aParent, m_frame, board,
                                                        m_frame->Prj().GetProjectFile().TuningProfileParameters() );
            },
            _( "Tuning Profiles" ) );

    m_netclassesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                BOARD* board = m_frame->GetBoard();
                return new PANEL_SETUP_NETCLASSES( aParent, m_frame,
                                                   m_frame->Prj().GetProjectFile().NetSettings(),
                                                   board->GetNetClassAssignmentCandidates(),
                                                   false );
            }, _( "Net Classes" ) );

    m_componentClassesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                // Construct the panel
                return new PANEL_ASSIGN_COMPONENT_CLASSES(
                        aParent, m_frame, m_frame->Prj().GetProjectFile().ComponentClassSettings(),
                        this );
            },
            _( "Component Classes" ) );

    m_customRulesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                return new PANEL_SETUP_RULES( aParent, m_frame );
            },
            _( "Custom Rules" ) );

    m_severitiesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                BOARD* board = m_frame->GetBoard();
                return new PANEL_SETUP_SEVERITIES( aParent, DRC_ITEM::GetItemsWithSeverities(),
                                                   board->GetDesignSettings().m_DRCSeverities );
            },
            _( "Violation Severity" ) );

    m_treebook->AddPage( new wxPanel( GetTreebook() ), _( "Board Data" ) );
    m_embeddedFilesPage = m_treebook->GetPageCount();
    m_treebook->AddLazySubPage(
            [this]( wxWindow* aParent ) -> wxWindow*
            {
                BOARD* board = m_frame->GetBoard();

                std::vector<const EMBEDDED_FILES*> inheritedFiles;

                for( FOOTPRINT* fp : board->Footprints() )
                    inheritedFiles.push_back( fp->GetEmbeddedFiles() );

                return new PANEL_EMBEDDED_FILES( aParent, board, NO_MARGINS, inheritedFiles );
            },
            _( "Embedded Files" ) );

    for( size_t i = 0; i < m_treebook->GetPageCount(); ++i )
        m_treebook->ExpandNode( i );

    SetEvtHandlerEnabled( true );

    finishDialogSettings();

    if( Prj().IsReadOnly() )
    {
        m_infoBar->ShowMessage( _( "Project is missing or read-only. Some settings will not be editable." ),
                                wxICON_WARNING );
    }

    Bind( wxEVT_CHAR_HOOK, [this]( wxKeyEvent& event )
    {
        const int key = event.GetKeyCode();
        if( m_aiSuggestionId && event.GetModifiers() == wxMOD_NONE
            && ( key == WXK_TAB || key == WXK_ESCAPE ) )
        {
            for( wxWindow* w = wxWindow::FindFocus(); w && w != this; w = w->GetParent() )
            {
                if( wxGrid* grid = dynamic_cast<wxGrid*>( w ) )
                {
                    if( !grid->IsCellEditControlShown()
                        && m_frame->HandleAiTableSuggestionKey( m_aiSuggestionId, key ) )
                        return;
                    break;
                }
            }
        }
        event.Skip();
    } );

    wxBookCtrlEvent evt( wxEVT_TREEBOOK_PAGE_CHANGED, wxID_ANY, 0 );

    wxQueueEvent( m_treebook, evt.Clone() );
}


DIALOG_BOARD_SETUP::~DIALOG_BOARD_SETUP()
{
    ClearAiSuggestionPreview();
}


AI_PANEL_STATE_RECORD DIALOG_BOARD_SETUP::SemanticPanelStateRecord()
{
    if( !m_treebook )
        return AI_PANEL_STATE_RECORD();

    const int selection = m_treebook->GetSelection();

    if( selection < 0 )
        return AI_PANEL_STATE_RECORD();

    wxWindow* page = m_treebook->ResolvePage( static_cast<size_t>( selection ) );

    if( !page )
        return AI_PANEL_STATE_RECORD();

    const wxString pageTitle = m_treebook->GetPageText( static_cast<size_t>( selection ) );
    const wxString pageSlug = aiPageSlug( pageTitle );

    return AiPanelStateRecordFromWxWindowGrids(
            *page, wxS( "board_setup." ) + pageSlug, _( "Board Setup" ),
            pageSlug, pageTitle );
}


void DIALOG_BOARD_SETUP::notifyAiSemanticStateChanged( const wxString& aReason )
{
    if( m_aiWritingCells )
        return;

    ClearAiSuggestionPreview();

    if( m_frame )
        m_frame->NotifyAiPanelSemanticStateChanged( aReason );
}


void DIALOG_BOARD_SETUP::installAiSemanticEventHandlers( wxWindow& aRoot )
{
    if( std::find( m_aiSemanticObservedWindows.begin(), m_aiSemanticObservedWindows.end(),
                   &aRoot ) == m_aiSemanticObservedWindows.end() )
    {
        m_aiSemanticObservedWindows.push_back( &aRoot );

        if( wxGrid* grid = dynamic_cast<wxGrid*>( &aRoot ) )
        {
            grid->Bind( wxEVT_GRID_SELECT_CELL,
                    [this, grid]( wxGridEvent& aEvent )
                    {
                        const int previousRow = grid->GetGridCursorRow();
                        const int previousColumn = grid->GetGridCursorCol();

                        if( previousRow >= 0 && previousColumn >= 0
                            && ( previousRow != aEvent.GetRow()
                                 || previousColumn != aEvent.GetCol() ) )
                        {
                            notifyAiSemanticStateChanged(
                                    wxS( "board_setup.grid_cell_left" ) );
                        }

                        aEvent.Skip();
                    } );

            grid->Bind( wxEVT_GRID_CELL_CHANGED,
                    [this]( wxGridEvent& aEvent )
                    {
                        notifyAiSemanticStateChanged( wxS( "board_setup.grid_changed" ) );
                        aEvent.Skip();
                    } );
        }
    }

    for( wxWindow* child : aRoot.GetChildren() )
    {
        if( child )
            installAiSemanticEventHandlers( *child );
    }
}


bool DIALOG_BOARD_SETUP::PreviewAiSuggestion(
        AI_AGENT_PANEL_MODEL& aModel, uint64_t aSuggestionId )
{
    ClearAiSuggestionPreview();

    if( !m_treebook )
        return false;

    const int selection = m_treebook->GetSelection();

    if( selection < 0 )
        return false;

    wxWindow* page = m_treebook->ResolvePage( static_cast<size_t>( selection ) );

    if( !page )
        return false;

    std::vector<wxGrid*> grids;
    collectAiPreviewGrids( *page, grids );

    AI_COMPOSITE_PREVIEW_ADAPTER composite;

    const wxString pageSlug =
            aiPageSlug( m_treebook->GetPageText( static_cast<size_t>( selection ) ) );
    const wxString surfaceId = wxS( "board_setup." ) + pageSlug;

    std::vector<std::unique_ptr<AI_STRUCTURED_SURFACE_PREVIEW_ADAPTER>>
            structuredAdapters;

    m_aiGridPreviewOverlayIos.reserve( grids.size() );
    structuredAdapters.reserve( grids.size() );

    for( size_t ii = 0; ii < grids.size(); ++ii )
    {
        auto overlayIo =
                std::make_unique<AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO>(
                        *grids[ii] );
        AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO& overlayIoRef =
                *overlayIo;
        m_aiGridPreviewOverlayIos.push_back( std::move( overlayIo ) );

        auto adapter = std::make_unique<AI_STRUCTURED_SURFACE_PREVIEW_ADAPTER>(
                overlayIoRef, surfaceId,
                aiBoardSetupGridTableId( pageSlug, grids.size(), ii ) );
        composite.AddAdapter( *adapter );
        structuredAdapters.push_back( std::move( adapter ) );
    }

    if( composite.AdapterCount() == 0 )
        return false;

    AI_PREVIEW_MANAGER preview( composite );
    const bool previewed = aModel.PreviewSuggestion( aSuggestionId, preview );

    m_aiActivePreviewId = preview.CurrentPreviewId();
    const auto& overlays = preview.CurrentPreviewOverlays();
    const size_t expected = std::count_if( overlays.begin(), overlays.end(),
            []( const AI_PREVIEW_ITEM_OVERLAY& overlay )
            { return overlay.m_OverlayKind == wxS( "structured_surface_patch" ); } );
    size_t shown = 0;
    for( const auto& adapter : structuredAdapters )
        shown += adapter->ShownTargetCount();

    if( previewed && expected > 0 && shown == expected )
    {
        m_aiSuggestionId = aSuggestionId;
        m_aiPreviewPage = selection;
        m_aiPreviewPageState = SemanticPanelStateRecord().m_StateJson;
        return true;
    }

    preview.ClearPreview();
    ClearAiSuggestionPreview();
    return false;
}


bool DIALOG_BOARD_SETUP::AcceptAiSuggestion( AI_AGENT_PANEL_MODEL& aModel, uint64_t aId,
        const AI_NEXT_ACTION_CONTEXT_VERSION& aContext, wxString& aFailure )
{
    AI_REVIEWED_GRID_PAGE_BACKEND backend( [&]( std::vector<AI_REVIEWED_GRID_CELL>& cells, wxString& error )
    {
        if( !m_aiActivePreviewId || m_aiSuggestionId != aId || !IsShown() || !m_treebook
            || m_treebook->GetSelection() != m_aiPreviewPage
            || SemanticPanelStateRecord().m_StateJson != m_aiPreviewPageState )
        {
            error = _( "The displayed table or its contents have changed." );
            return false;
        }
        for( const auto& io : m_aiGridPreviewOverlayIos )
        {
            if( !io->CollectReviewedCells( m_aiActivePreviewId, cells, error ) )
                return false;
        }
        return true;
    } );

    wxON_BLOCK_EXIT_SET( m_aiWritingCells, false );
    m_aiWritingCells = true;
    const bool accepted = AcceptAiGridSuggestion( aModel, aId, backend, aContext, aFailure );
    ClearAiSuggestionPreview();
    return accepted;
}


void DIALOG_BOARD_SETUP::ClearAiSuggestionPreview()
{
    if( m_aiActivePreviewId != 0 )
    {
        for( const std::unique_ptr<AI_STRUCTURED_SURFACE_WX_GRID_PREVIEW_OVERLAY_IO>& io :
             m_aiGridPreviewOverlayIos )
        {
            if( io )
                io->ClearPreview( m_aiActivePreviewId );
        }
    }

    m_aiActivePreviewId = 0;
    m_aiSuggestionId = 0;
    m_aiPreviewPage = wxNOT_FOUND;
    m_aiPreviewPageState.clear();
    m_aiGridPreviewOverlayIos.clear();
}


void DIALOG_BOARD_SETUP::onPageChanged( wxBookCtrlEvent& aEvent )
{
    ClearAiSuggestionPreview();

    PAGED_DIALOG::onPageChanged( aEvent );

    size_t page = aEvent.GetSelection();

    if( m_physicalStackupPage > 0 )     // Don't run this during initialization
    {
        if( m_currentPage == m_physicalStackupPage || page == m_physicalStackupPage || page == m_netclassesPage
            || page == m_tuningProfilesPage || page == m_zonesPage )
        {
            m_layers = RESOLVE_PAGE( PANEL_SETUP_LAYERS, m_layersPage );
            m_physicalStackup = RESOLVE_PAGE( PANEL_SETUP_BOARD_STACKUP, m_physicalStackupPage );
            m_tuningProfiles = RESOLVE_PAGE( PANEL_SETUP_TUNING_PROFILES, m_tuningProfilesPage );
            m_netClasses = RESOLVE_PAGE( PANEL_SETUP_NETCLASSES, m_netclassesPage );
            m_zones = RESOLVE_PAGE( PANEL_SETUP_ZONES, m_zonesPage );
        }

        // Ensure layer page always gets updated even if we aren't moving towards it
        if( m_currentPage == m_physicalStackupPage )
        {
            m_layers->SyncCopperLayers( m_physicalStackup->GetCopperLayerCount() );

            // Avoid calling SyncCopperLayers twice if moving from stackup to tuning profiles directly
            m_tuningProfiles->SyncCopperLayers( m_physicalStackup->GetCopperLayerCount() );
        }

        if( page == m_physicalStackupPage )
        {
            m_physicalStackup->OnLayersOptionsChanged( m_layers->GetUILayerMask() );
        }
        else if( page == m_netclassesPage || m_currentPage == m_tuningProfilesPage )
        {
            m_netClasses->UpdateDelayProfileNames( m_tuningProfiles->GetDelayProfileNames() );
        }
        else if( page == m_tuningProfilesPage )
        {
            m_tuningProfiles->SyncCopperLayers( m_physicalStackup->GetCopperLayerCount() );
        }
        else if( page == m_zonesPage )
        {
            m_zones->SyncCopperLayers( m_physicalStackup->GetCopperLayerCount() );
        }

        if( Prj().IsReadOnly() )
        {
            KIUI::Disable( m_treebook->GetPage( page ) );
        }
    }

    m_currentPage = page;

    if( wxWindow* selectedPage = m_treebook->ResolvePage( page ) )
        installAiSemanticEventHandlers( *selectedPage );

}


void DIALOG_BOARD_SETUP::onAuxiliaryAction( wxCommandEvent& aEvent )
{
    DIALOG_IMPORT_SETTINGS importDlg( this, m_frame );

    if( importDlg.ShowModal() == wxID_CANCEL )
        return;

    wxFileName boardFn( importDlg.GetFilePath() );
    wxFileName projectFn( boardFn );

    projectFn.SetExt( FILEEXT::ProjectFileExtension );

    if( !m_frame->GetSettingsManager()->LoadProject( projectFn.GetFullPath(), false ) )
    {
        wxString msg = wxString::Format( _( "Error importing settings from board:\n"
                                            "Associated project file %s could not be loaded" ),
                                         projectFn.GetFullPath() );
        DisplayErrorMessage( this, msg );

        return;
    }

    m_layers = RESOLVE_PAGE( PANEL_SETUP_LAYERS, m_layersPage );
    m_physicalStackup = RESOLVE_PAGE( PANEL_SETUP_BOARD_STACKUP, m_physicalStackupPage );
    m_boardFinish = RESOLVE_PAGE( PANEL_SETUP_BOARD_FINISH, m_boardFinishPage );

    // Flag so user can stop work if it will result in deleted inner copper layers
    // and still clean up this function properly.
    bool okToProceed = true;

    PROJECT* otherPrj = m_frame->GetSettingsManager()->GetProject( projectFn.GetFullPath() );

    IO_RELEASER<PCB_IO> pi( PCB_IO_MGR::FindPlugin( PCB_IO_MGR::KICAD_SEXP ) );
    BOARD*              otherBoard = nullptr;

    try
    {
        WX_PROGRESS_REPORTER progressReporter( this, _( "Load PCB" ), 1, PR_CAN_ABORT );

        pi->SetProgressReporter( &progressReporter );

        otherBoard = pi->LoadBoard( boardFn.GetFullPath(), nullptr );

        if( importDlg.m_LayersOpt->GetValue() )
        {
            BOARD* loadedBoard = m_frame->GetBoard();

            // Check if "Import Settings" board has more layers than the current board.
            okToProceed = m_layers->CheckCopperLayerCount( loadedBoard, otherBoard );
        }
    }
    catch( const IO_ERROR& ioe )
    {
        // You wouldn't think boardFn.GetFullPath() would throw, but we get a stack buffer
        // underflow from ASAN.  While it's probably an ASAN error, a second try/catch doesn't
        // cost us much.
        try
        {
            if( ioe.Problem() != wxT( "CANCEL" ) )
            {
                wxString msg = wxString::Format( _( "Error loading board file:\n%s" ), boardFn.GetFullPath() );
                DisplayErrorMessage( this, msg, ioe.What() );
            }

            if( otherPrj != &m_frame->Prj() )
                m_frame->GetSettingsManager()->UnloadProject( otherPrj, false );
        }
        catch(...)
        {
            // That was already our best-efforts
        }

        return;
    }

    if( okToProceed )
    {
        otherBoard->SetProject( otherPrj );

        // If layers options are imported, import also the stackup
        // layers options and stackup are linked, so they cannot be imported
        // separately, and stackup can be imported only after layers options
        if( importDlg.m_LayersOpt->GetValue() )
        {
            m_physicalStackup->ImportSettingsFrom( otherBoard );
            m_layers->ImportSettingsFrom( otherBoard );
            m_boardFinish->ImportSettingsFrom( otherBoard );
        }

        if( importDlg.m_TextAndGraphicsOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_DEFAULTS, m_defaultsPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_FormattingOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_FORMATTING, m_formattingPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_ConstraintsOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_CONSTRAINTS, m_constraintsPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_NetclassesOpt->GetValue() )
        {
            PROJECT_FILE& otherProjectFile = otherPrj->GetProjectFile();

            RESOLVE_PAGE( PANEL_SETUP_NETCLASSES,
                          m_netclassesPage )->ImportSettingsFrom( otherProjectFile.m_NetSettings );
        }

        if( importDlg.m_ComponentClassesOpt->GetValue() )
        {
            PROJECT_FILE& otherProjectFile = otherPrj->GetProjectFile();

            RESOLVE_PAGE( PANEL_ASSIGN_COMPONENT_CLASSES,
                          m_componentClassesPage )->ImportSettingsFrom( otherProjectFile.m_ComponentClassSettings );
        }

        if( importDlg.m_TracksAndViasOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_TRACKS_AND_VIAS, m_tracksAndViasPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_ZonesOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_ZONES, m_zonesPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_TeardropsOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_TEARDROPS, m_teardropsPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_TuningPatternsOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_TUNING_PATTERNS, m_tuningPatternsPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_MaskAndPasteOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_MASK_AND_PASTE, m_maskAndPastePage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_ZoneHatchingOffsetsOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_ZONES, m_zonesPage )->ImportHatchOffsetsFrom( otherBoard );

        if( importDlg.m_CustomRulesOpt->GetValue() )
            RESOLVE_PAGE( PANEL_SETUP_RULES, m_customRulesPage )->ImportSettingsFrom( otherBoard );

        if( importDlg.m_SeveritiesOpt->GetValue() )
        {
            BOARD_DESIGN_SETTINGS& otherSettings = otherBoard->GetDesignSettings();

            RESOLVE_PAGE( PANEL_SETUP_SEVERITIES,
                          m_severitiesPage )->ImportSettingsFrom( otherSettings.m_DRCSeverities );
        }

        if( importDlg.m_TuningProfilesOpt->GetValue() )
        {
            PROJECT_FILE& otherProjectFile = otherPrj->GetProjectFile();

            RESOLVE_PAGE( PANEL_SETUP_TUNING_PROFILES,
                          m_tuningProfilesPage )->ImportSettingsFrom( otherProjectFile.TuningProfileParameters() );
        }

        if( otherPrj != &m_frame->Prj() )
            otherBoard->ClearProject();
    }

    // Clean up and free memory before leaving
    if( otherPrj != &m_frame->Prj() )
        m_frame->GetSettingsManager()->UnloadProject( otherPrj, false );

    delete otherBoard;
}
