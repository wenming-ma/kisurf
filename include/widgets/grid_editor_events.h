// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <kicommon.h>
#include <wx/grid.h>

// GRID_TRICKS has selected the cell for editing on mouse-up, before wxGrid
// can show the editor. This notification does not open or veto the editor.
wxDECLARE_EXPORTED_EVENT( KICOMMON_API, EDA_EVT_GRID_EDIT_ON_RELEASE, wxGridEvent );
