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

#include <cstdint>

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
};
