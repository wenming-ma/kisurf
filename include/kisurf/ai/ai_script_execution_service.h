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
#include <kisurf/ai/ai_python_worker.h>

#include <cstdint>
#include <optional>

#include <nlohmann/json.hpp>
#include <wx/string.h>


struct KICOMMON_API AI_SCRIPT_RUN_ARGUMENT_POLICY
{
    bool     m_AllowQueries = false;
    uint64_t m_DefaultMaxOperationCount = 32;
    uint64_t m_MaxOperationCountCap = 32;
    wxString m_OperationLimitExceededErrorCode = wxS( "malformed_arguments" );
    wxString m_OperationLimitExceededMessage;
};


struct KICOMMON_API AI_SCRIPT_RUN_ARGUMENTS
{
    wxString       m_Script;
    wxString       m_CellId;
    nlohmann::json m_PreloadedFacts = nlohmann::json::object();
    nlohmann::json m_Queries = nlohmann::json::array();
    uint64_t       m_MaxOperationCount = 32;
};


struct KICOMMON_API AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT
{
    bool           m_Ok = false;
    wxString       m_ErrorCode;
    wxString       m_Message;
    wxString       m_ExpectedArgument;
    wxString       m_ExpectedLanguage;
    wxString       m_UnsupportedArgument;
    uint64_t       m_MaxOperationCount = 0;
    uint64_t       m_RuntimeCap = 0;
    nlohmann::json m_AcceptedParameters = nlohmann::json::array();
    AI_SCRIPT_RUN_ARGUMENTS m_Arguments;
};


struct KICOMMON_API AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS
{
    wxString m_ToolName = wxS( "kisurf_run_script" );
    wxString m_Status;
    wxString m_Mode;
    wxString m_ExecutionTarget;
    wxString m_CellId;
    wxString m_PythonWorker;
    wxString m_ScriptRuntimeBackend;
    wxString m_ErrorCode;
    wxString m_Message;
    wxString m_Stdout;
    wxString m_Stderr;

    std::optional<uint64_t> m_OperationCount;
    std::optional<uint64_t> m_MaxOperationCount;
    std::optional<uint64_t> m_AppliedOperationCount;
    std::optional<uint64_t> m_JournaledOperationCount;

    std::optional<bool> m_ScriptArgumentRecognized;
    std::optional<bool> m_RawBoardAccess;
    std::optional<bool> m_DirectPublish;
    std::optional<bool> m_MutationApplied;
    std::optional<bool> m_CheckpointFirst;
    std::optional<bool> m_JournalFirst;
    std::optional<bool> m_BoardMutated;

    nlohmann::json m_Sdk = nullptr;
    nlohmann::json m_OperationResults = nullptr;
    nlohmann::json m_PreloadedQueries = nullptr;
    nlohmann::json m_Events = nullptr;
    nlohmann::json m_RecordedEvents = nullptr;
    nlohmann::json m_CurrentBoardApply = nullptr;
    nlohmann::json m_ExtraFields = nlohmann::json::object();
};


struct KICOMMON_API AI_SCRIPT_OPERATION_BUDGET_OPTIONS
{
    wxString m_ToolName = wxS( "kisurf_run_script" );
    wxString m_ErrorCode;
    wxString m_Message;
    wxString m_ExecutionTarget;
    uint64_t m_OperationCount = 0;
    uint64_t m_MaxOperationCount = 0;
    std::optional<bool> m_BoardMutated;
    std::optional<bool> m_MutationApplied;
};


struct KICOMMON_API AI_SCRIPT_OPERATION_BUDGET_RESULT
{
    bool           m_Ok = true;
    wxString       m_ErrorCode;
    wxString       m_Message;
    nlohmann::json m_Payload = nlohmann::json::object();
};


struct KICOMMON_API AI_SCRIPT_RUN_INVOCATION_RESULT
{
    AI_PYTHON_SCRIPT_REQUEST m_Request;
    AI_PYTHON_SCRIPT_RESULT  m_Result;
};


struct KICOMMON_API AI_SCRIPT_CELL_TARGET_VALIDATION_RESULT
{
    bool     m_Ok = true;
    wxString m_ErrorCode;
    wxString m_Message;
};


class KICOMMON_API AI_SCRIPT_EXECUTION_SERVICE
{
public:
    static AI_SCRIPT_RUN_ARGUMENT_POLICY ChatRunScriptArgumentPolicy();
    static AI_SCRIPT_RUN_ARGUMENT_POLICY NextActionRunScriptArgumentPolicy();

    static nlohmann::json AcceptedRunScriptArgumentNamesJson(
            const AI_SCRIPT_RUN_ARGUMENT_POLICY& aPolicy );

    static AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT ValidateRunScriptArguments(
            const nlohmann::json& aArguments,
            const AI_SCRIPT_RUN_ARGUMENT_POLICY& aPolicy );

    static nlohmann::json ValidationFailurePayload(
            const wxString& aToolName,
            const AI_SCRIPT_RUN_ARGUMENT_VALIDATION_RESULT& aResult );

    static nlohmann::json RunScriptResultPayload(
            const AI_SCRIPT_RUN_RESULT_PAYLOAD_OPTIONS& aOptions );

    static AI_SCRIPT_OPERATION_BUDGET_RESULT CheckOperationBudget(
            const AI_SCRIPT_OPERATION_BUDGET_OPTIONS& aOptions );

    static AI_PYTHON_SCRIPT_REQUEST BuildRunScriptRequest(
            const AI_EXECUTION_SESSION& aSession,
            const AI_SCRIPT_RUN_ARGUMENTS& aArguments );

    static AI_SCRIPT_RUN_INVOCATION_RESULT RunPythonScript(
            AI_PYTHON_WORKER& aWorker,
            const AI_EXECUTION_SESSION& aSession,
            const AI_SCRIPT_RUN_ARGUMENTS& aArguments );

    static AI_SCRIPT_CELL_TARGET_VALIDATION_RESULT
    ValidatePythonScriptResultTarget( const AI_PYTHON_SCRIPT_REQUEST& aRequest,
                                    const AI_PYTHON_SCRIPT_RESULT& aResult );
};
