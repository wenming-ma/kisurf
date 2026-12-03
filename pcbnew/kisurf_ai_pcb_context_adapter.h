/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later version.
 */

#pragma once

#include <kisurf/ai/ai_context_index.h>
#include <optional>

class BOARD;
class SELECTION;

class KISURF_AI_PCB_CONTEXT_ADAPTER
{
public:
    explicit KISURF_AI_PCB_CONTEXT_ADAPTER( BOARD& aBoard );

    AI_CONTEXT_INDEX BuildIndex() const;
    AI_CONTEXT_SNAPSHOT BuildCanvasEventSnapshot( const SELECTION* aSelection ) const;
    AI_CONTEXT_SNAPSHOT BuildWorkspaceSnapshot(
            std::optional<AI_PANEL_STATE_RECORD> aFocusedSurface = std::nullopt ) const;

private:
    void stampDocument( AI_CONTEXT_SNAPSHOT& aSnapshot ) const;
    BOARD& m_Board;
};
