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

#include <kicommon.h>
#include <kisurf/ai/ai_execution_session.h>

#include <nlohmann/json.hpp>
#include <wx/string.h>

struct KICOMMON_API AI_SCRIPT_OPERATION_BATCH_OPTIONS
{
    wxString m_ToolName = wxS( "kisurf_run_script" );
    wxString m_CheckpointName = wxS( "before_script_plan" );
    wxString m_StepLabel = wxS( "script operation batch" );
    wxString m_FailureStatus = wxS( "script_operation_failed" );
    bool     m_RollbackOnFailure = true;
    bool     m_DefaultSurfaceWritePolicyFillEmpty = true;
};

struct KICOMMON_API AI_SCRIPT_OPERATION_BATCH_RESULT
{
    bool           m_Ok = false;
    wxString       m_ErrorCode;
    wxString       m_Message;
    uint64_t       m_CheckpointId = 0;
    uint64_t       m_StepId = 0;
    size_t         m_OperationCountBefore = 0;
    size_t         m_OperationCountAfter = 0;
    size_t         m_MergedOperationCount = 0;
    bool           m_RolledBackFailedPlan = false;
    nlohmann::json m_LoweredOperations = nlohmann::json::array();
    nlohmann::json m_SessionJournal = nlohmann::json::object();
};

class KICOMMON_API AI_SCRIPT_OPERATION_RUNTIME
{
public:
    static AI_SESSION_OPERATION_KIND OperationKindFromId(
            const std::string& aKind );

    static AI_SCRIPT_OPERATION_BATCH_RESULT ExecuteOperationBatch(
            AI_EXECUTION_SESSION& aSession,
            const nlohmann::json& aOperations,
            const AI_SCRIPT_OPERATION_BATCH_OPTIONS& aOptions );
};
