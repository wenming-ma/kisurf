#pragma once

#include <kicommon.h>
#include <kisurf/ai/ai_types.h>

class KICOMMON_API AI_OPENAI_COMPAT_CONTEXT_ADAPTER
{
public:
    static wxString BuildRequestBody( const AI_PROVIDER_CONTEXT& aContext, const wxString& aModel, bool aStream );
};
