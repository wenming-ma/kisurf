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

namespace KISURF_AI_SCRIPT_TOOL_CONTRACT
{

KICOMMON_API nlohmann::json AtomicOperationEntriesJson();
KICOMMON_API nlohmann::json OperationContractsJson();
KICOMMON_API nlohmann::json AtomicOperationParametersJson();
KICOMMON_API nlohmann::json CurrentBoardQueryItemTypeFilterEnumJson();
KICOMMON_API nlohmann::json CurrentBoardQueryFilterSchemaJson();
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
