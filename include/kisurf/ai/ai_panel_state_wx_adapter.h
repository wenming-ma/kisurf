/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 */

#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_types.h>
#include <functional>
#include <optional>
#include <wx/weakref.h>
#include <wx/window.h>

class AI_STRUCTURED_SURFACE_GRID_READER;
class wxWindow;
class wxGrid;

// wxGrid notifies before a cursor change is committed. Hold only the native
// destination until the editor's queued semantic event samples the page.
class KICOMMON_API AI_GRID_CELL_BOUNDARY
{
public:
    void Set( wxWindow& aPage, wxGrid& aGrid, int aRow, int aColumn );
    void Reset();
    std::optional<AI_PANEL_STATE_RECORD> Capture( wxWindow* aCurrentPage,
            const std::function<AI_PANEL_STATE_RECORD()>& aReadPage );

private:
    wxWeakRef<wxWindow> m_Page, m_Grid;
    int m_Row = -1, m_Column = -1;
    std::optional<wxString> m_CommittedState;
};

KICOMMON_API std::vector<wxGrid*> AiPageGrids( const wxWindow& aRoot );
KICOMMON_API wxString AiGridTableId( const wxString& aPrefix, size_t aCount, size_t aIndex );

KICOMMON_API AI_PANEL_STATE_RECORD AiPanelStateRecordFromGridIo(
        const wxString& aPanelId, const wxString& aPanelTitle,
        const wxString& aTableId, const wxString& aTableTitle,
        const AI_STRUCTURED_SURFACE_GRID_READER& aGridIo );

KICOMMON_API AI_PANEL_STATE_RECORD AiPanelStateRecordFromWxWindowGrids(
        const wxWindow& aRoot, const wxString& aPanelId,
        const wxString& aPanelTitle, const wxString& aTableIdPrefix,
        const wxString& aTableTitlePrefix, uint64_t aInstance = 0 );
