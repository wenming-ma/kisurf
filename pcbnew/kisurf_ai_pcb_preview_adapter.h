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

#include <kisurf/ai/ai_preview_manager.h>
#include <kisurf_ai_pcb_object_resolver.h>
#include <math/vector2d.h>
#include <view/view_group.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

class BOARD_ITEM;

struct KISURF_AI_PREVIEW_ITEM_DELETER
{
    void operator()( BOARD_ITEM* aItem ) const;
};

namespace KIGFX
{
class VIEW;
}

class KISURF_AI_PCB_PREVIEW_ADAPTER : public AI_PREVIEW_ADAPTER
{
public:
    KISURF_AI_PCB_PREVIEW_ADAPTER( KISURF_AI_PCB_OBJECT_RESOLVER aResolver,
                                   KIGFX::VIEW& aView,
                                   std::optional<VECTOR2I> aMoveDelta = std::nullopt );
    ~KISURF_AI_PCB_PREVIEW_ADAPTER() override;

    void BeginPreview( uint64_t aPreviewId ) override;
    void ShowObject( uint64_t aPreviewId, const AI_OBJECT_REF& aObject ) override;
    void ShowOperation( uint64_t aPreviewId,
                        const AI_SUGGESTION_OPERATION& aOperation ) override;
    void ShowOverlay( uint64_t aPreviewId,
                      const AI_PREVIEW_ITEM_OVERLAY& aOverlay ) override;
    void ClearPreview( uint64_t aPreviewId ) override;

    uint64_t ActivePreviewId() const { return m_ActivePreviewId; }
    const std::vector<BOARD_ITEM*>& PreviewedItems() const { return m_PreviewedItems; }

private:
    void addOwned( BOARD_ITEM* aItem );
    void clearGroup();

    KISURF_AI_PCB_OBJECT_RESOLVER  m_Resolver;
    KIGFX::VIEW&                   m_View;
    std::vector<std::unique_ptr<BOARD_ITEM, KISURF_AI_PREVIEW_ITEM_DELETER>> m_Owned;
    KIGFX::VIEW_GROUP              m_Group;
    std::optional<VECTOR2I>         m_MoveDelta;
    uint64_t                       m_ActivePreviewId = 0;
    std::vector<BOARD_ITEM*>       m_PreviewedItems;
    std::vector<wxString>          m_PreviewedItemLabels;
};
