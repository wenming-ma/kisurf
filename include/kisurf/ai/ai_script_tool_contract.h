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

#include <nlohmann/json_fwd.hpp>
#include <wx/string.h>

namespace KISURF_AI_SCRIPT_TOOL_CONTRACT
{

KICOMMON_API nlohmann::json AtomicOperationEntriesJson();
KICOMMON_API nlohmann::json OperationContractsJson();
KICOMMON_API nlohmann::json CurrentBoardQueryItemTypeFilterEnumJson();
KICOMMON_API nlohmann::json CurrentBoardQueryFilterSchemaJson();
KICOMMON_API bool ValidateDeleteFilter( const nlohmann::json& aFilter, wxString& aError );
KICOMMON_API bool ValidateTrackArcGeometryPatch( const nlohmann::json& aPatch, wxString& aError );
KICOMMON_API bool ValidateTypedProperties( const wxString& aItemType, const nlohmann::json& aPatch,
                                           wxString& aError );
KICOMMON_API nlohmann::json RuntimeContractJson(
        const char* aExecutionTarget,
        bool        aAllowQueryPrefetch );
KICOMMON_API nlohmann::json PythonSdkContractJson(
        const char* aExecutionTarget,
        bool        aAllowQueryPrefetch );
KICOMMON_API nlohmann::json RunScriptParametersJson(
        const char* aExecutionTarget,
        bool        aAllowQueryPrefetch,
        uint64_t    aMaxOperationCount );

}
