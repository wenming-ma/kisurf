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

#include <kisurf/ai/ai_accept_applier.h>
#include <kisurf/ai/ai_tool_execution.h>
#include <layer_ids.h>
#include <nlohmann/json_fwd.hpp>

#include <map>
#include <functional>
#include <memory>
#include <utility>

class BOARD_COMMIT;
class BOARD_ITEM;
class BOARD;
class PCB_EDIT_FRAME;
class PCB_VIA;
class TOOL_MANAGER;

template<typename T>
class KISURF_AI_PLACEMENT_APPLY_ADAPTER final : public AI_ACCEPT_APPLY_ADAPTER
{
public:
    using PLACE = std::function<bool( std::unique_ptr<T>, wxString& )>;
    KISURF_AI_PLACEMENT_APPLY_ADAPTER( BOARD& aBoard, PLACE aPlace );
    ~KISURF_AI_PLACEMENT_APPLY_ADAPTER() override;
    bool BeginTransaction( const AI_EXECUTION_SESSION&, wxString& ) override;
    bool ApplyOperation( const AI_SESSION_OPERATION_RECORD&, wxString& ) override;
    bool CommitTransaction( wxString& ) override;
    void AbortTransaction() override;

private:
    BOARD&             m_board;
    PLACE              m_place;
    std::unique_ptr<T> m_item;
};

// Validate the full journal before placing the attached instance at its absolute landing point.
class KISURF_AI_FOOTPRINT_LANDING_ADAPTER final : public AI_ACCEPT_APPLY_ADAPTER
{
public:
    using LAND = std::function<bool( const wxString&, const VECTOR2I&, wxString& )>;
    explicit KISURF_AI_FOOTPRINT_LANDING_ADAPTER( LAND aLand ) : m_land( std::move( aLand ) ) {}
    bool BeginTransaction( const AI_EXECUTION_SESSION&, wxString& ) override;
    bool ApplyOperation( const AI_SESSION_OPERATION_RECORD&, wxString& ) override;
    bool CommitTransaction( wxString& ) override;
    void AbortTransaction() override { m_session = nullptr; m_landing.reset(); }

private:
    LAND m_land;
    const AI_EXECUTION_SESSION* m_session = nullptr;
    std::optional<VECTOR2I> m_landing;
};

// Stages a reviewed journal as one native router gesture. Never writes to BOARD.
class KISURF_AI_ROUTING_APPLY_ADAPTER : public AI_ACCEPT_APPLY_ADAPTER
{
public:
    using FIX_PATH = std::function<bool( const std::vector<VECTOR2I>&, int, PCB_LAYER_ID, int,
                                         wxString& )>;
    KISURF_AI_ROUTING_APPLY_ADAPTER( BOARD& aBoard, FIX_PATH aFix ) :
            m_board( aBoard ), m_fix( std::move( aFix ) ) {}

    bool BeginTransaction( const AI_EXECUTION_SESSION&, wxString& ) override;
    bool ApplyOperation( const AI_SESSION_OPERATION_RECORD&, wxString& ) override;
    bool CommitTransaction( wxString& ) override;
    void AbortTransaction() override { m_points.clear(); }
    bool HasBoardChanges() const override { return false; } // PNS owns the eventual board commit.

private:
    BOARD&                m_board;
    FIX_PATH              m_fix;
    std::vector<VECTOR2I> m_points;
    int                   m_netCode = -1;
    PCB_LAYER_ID          m_layer = UNDEFINED_LAYER;
    int                   m_width = 0;
};

class KISURF_AI_PCB_SESSION_APPLY_ADAPTER : public AI_ACCEPT_APPLY_ADAPTER,
                                             public AI_CURRENT_BOARD_TOOL_ADAPTER
{
public:
    explicit KISURF_AI_PCB_SESSION_APPLY_ADAPTER( PCB_EDIT_FRAME& aFrame );
    KISURF_AI_PCB_SESSION_APPLY_ADAPTER( BOARD& aBoard, TOOL_MANAGER& aToolManager );
    explicit KISURF_AI_PCB_SESSION_APPLY_ADAPTER( BOARD& aPreviewBoard );
    ~KISURF_AI_PCB_SESSION_APPLY_ADAPTER() override;

    bool BeginTransaction( const AI_EXECUTION_SESSION& aSession,
                           wxString& aError ) override;
    bool ApplyOperation( const AI_SESSION_OPERATION_RECORD& aOperation,
                         wxString& aError ) override;
    bool CommitTransaction( wxString& aError ) override;
    bool HasBoardChanges() const override;
    void AbortTransaction() override;

    AI_CURRENT_BOARD_TOOL_RESULT QueryCurrentBoardSummary() override;
    AI_CURRENT_BOARD_TOOL_RESULT QueryCurrentBoardItems(
            const wxString& aFilterJson ) override;
    AI_CURRENT_BOARD_TOOL_RESULT QueryCurrentBoardNets() override;
    AI_CURRENT_BOARD_TOOL_RESULT UndoCurrentBoard() override;
    AI_CURRENT_BOARD_TOOL_RESULT RunCurrentBoardAtomicOperation(
            AI_SESSION_OPERATION_KIND aKind, const wxString& aArgumentsJson ) override;
    void SetApiCommandAcceptanceGate(
            std::function<bool( wxString& aError )> aGate );

private:
    using HANDLE_KEY = std::pair<uint64_t, uint64_t>;

    static HANDLE_KEY keyForHandle( const AI_SESSION_HANDLE& aHandle );
    void seedLiveItemHandleMap( const AI_EXECUTION_SESSION& aSession );
    void seedOperationLiveItemHandleMap(
            const AI_SESSION_OPERATION_RECORD& aOperation );
    bool beginCurrentBoardToolTransaction( wxString& aError );
    bool commitCurrentBoardToolTransaction( wxString& aError );
    void abortCurrentBoardToolTransaction();
    bool canOpenLiveBoardTransaction( wxString& aError ) const;
    void stageModify( BOARD_ITEM* aItem );
    void addCreatedItem( BOARD_ITEM* aItem );
    void removeItems( const std::vector<BOARD_ITEM*>& aItems, nlohmann::json* aReceipt = nullptr );

    PCB_EDIT_FRAME*                   m_Frame = nullptr;
    BOARD*                            m_Board = nullptr;
    TOOL_MANAGER*                     m_ToolManager = nullptr;
    std::unique_ptr<BOARD_COMMIT>     m_Commit;
    std::map<HANDLE_KEY, BOARD_ITEM*> m_ItemsByHandle;
    bool                              m_DirectBoardApply = false;
    bool                              m_DirectBoardMutated = false;
    std::function<bool( wxString& )>  m_ApiCommandAcceptanceGate;
};
