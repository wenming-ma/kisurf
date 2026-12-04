#include <boost/test/unit_test.hpp>

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>

namespace
{

std::filesystem::path repoRoot()
{
    return std::filesystem::absolute( std::filesystem::path( __FILE__ ) )
            .parent_path()
            .parent_path()
            .parent_path()
            .parent_path();
}


std::string readRepoFile( std::initializer_list<const char*> aParts )
{
    std::filesystem::path path = repoRoot();

    for( const char* part : aParts )
        path /= part;

    std::ifstream input( path, std::ios::binary );
    BOOST_REQUIRE_MESSAGE( input.is_open(), "Could not open " << path.string() );

    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

} // namespace


BOOST_AUTO_TEST_SUITE( AiArchitectureDocs )

BOOST_AUTO_TEST_CASE( SemanticToolHandlerDoesNotExposeLegacyDispatcher )
{
    const std::string header = readRepoFile(
            { "include", "kisurf", "ai", "ai_semantic_tool_call_handler.h" } );
    const std::string source = readRepoFile(
            { "common", "kisurf", "ai", "ai_semantic_tool_call_handler.cpp" } );

    BOOST_CHECK_EQUAL( header.find( "AI_TOOL_CALL_DISPATCHER" ), std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "AI_TOOL_CALL_DISPATCHER::" ), std::string::npos );
    BOOST_CHECK_EQUAL( source.find( "handler->HandleToolCall" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( ModelFacingRuntimeUsesOneScriptMutationTool )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_tool_execution.h" },
        { "include", "kisurf", "ai", "ai_semantic_tool_call_handler.h" },
        { "include", "kisurf", "ai", "ai_session_tool_call_handler.h" },
        { "include", "kisurf", "ai", "ai_next_action_runtime.h" },
        { "common", "kisurf", "ai", "ai_tool_execution.cpp" },
        { "common", "kisurf", "ai", "ai_semantic_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_session_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" },
        { "common", "kisurf", "ai", "ai_provider_input_compiler.cpp" }
    };

    bool foundScriptTool = false;

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        foundScriptTool = foundScriptTool
                          || source.find( "kisurf_run_script" ) != std::string::npos;

        BOOST_CHECK_EQUAL( source.find( "kisurf_run_atomic_operation" ),
                           std::string::npos );
    }

    BOOST_CHECK( foundScriptTool );
}


BOOST_AUTO_TEST_CASE( ModelFacingRuntimeUsesOneBoardViewTool )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_semantic_tool_call_handler.h" },
        { "include", "kisurf", "ai", "ai_next_action_runtime.h" },
        { "common", "kisurf", "ai", "ai_agent_panel.cpp" },
        { "common", "kisurf", "ai", "ai_semantic_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" },
        { "common", "kisurf", "ai", "ai_provider_input_compiler.cpp" }
    };

    bool foundBoardViewTool = false;

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );
        foundBoardViewTool = foundBoardViewTool || source.find( "kisurf_get_board_view" ) != std::string::npos;

        BOOST_CHECK_EQUAL( source.find( "kisurf_get_workspace_view" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "observation_resolve_visual_reference" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "render_hidden_attempt" ), std::string::npos );
    }

    BOOST_CHECK( foundBoardViewTool );
}

BOOST_AUTO_TEST_CASE( ProductionRuntimeDoesNotExposeLegacyAtomicOperationToolName )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_tool_execution.h" },
        { "include", "kisurf", "ai", "ai_session_tool_call_handler.h" },
        { "include", "kisurf", "ai", "ai_next_action_runtime.h" },
        { "common", "kisurf", "ai", "ai_tool_execution.cpp" },
        { "common", "kisurf", "ai", "ai_session_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );
        BOOST_CHECK_EQUAL( source.find( "atomic_run_operation" ),
                           std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( NextActionRuntimeToolDispatchUsesActiveProfileBinding )
{
    const std::string source = readRepoFile( {
            "common", "kisurf", "ai", "ai_next_action_runtime.cpp" } );
    const size_t registrationStart = source.find(
            "void RegisterNextActionRuntimeTools(" );
    const size_t registrationEnd = source.find(
            "nlohmann::json nextActionRuntimeParametersFor(",
            registrationStart + 1 );

    BOOST_REQUIRE_NE( registrationStart, std::string::npos );
    BOOST_REQUIRE_NE( registrationEnd, std::string::npos );

    const std::string registration = source.substr(
            registrationStart, registrationEnd - registrationStart );

    BOOST_CHECK_EQUAL( registration.find( "[&aTools]" ), std::string::npos );
    BOOST_CHECK_EQUAL( registration.find( "aTools.HandleToolCall" ),
                       std::string::npos );
    BOOST_CHECK_NE( source.find(
                            "binding->m_Tools->HandleToolCall" ),
                    std::string::npos );
}

BOOST_AUTO_TEST_CASE( SessionRuntimeDocsUseCanonicalModelFacingScriptTool )
{
    const std::string spec = readRepoFile( {
            "docs", "ai-native-session-runtime-spec.md" } );
    const std::string readme = readRepoFile( { "README.md" } );

    BOOST_CHECK_NE( spec.find( "kisurf_run_script" ), std::string::npos );
    BOOST_CHECK_NE( spec.find( "Current representative model-facing PCB/chat tools" ),
                    std::string::npos );
    BOOST_CHECK_NE( spec.find( "kisurf_query_board_summary" ),
                    std::string::npos );
    BOOST_CHECK_NE( spec.find( "Read-only board queries are atomic observation" ),
                    std::string::npos );
    BOOST_CHECK_EQUAL( spec.find( "Canonical model-facing PCB/chat tools" ),
                       std::string::npos );
    BOOST_CHECK_NE( readme.find( "kisurf_run_script" ), std::string::npos );
    BOOST_CHECK_EQUAL( spec.find( "kisurf_run_cell" ), std::string::npos );
    BOOST_CHECK_EQUAL( spec.find( "AI_PYTHON_CELL" ), std::string::npos );
    BOOST_CHECK_EQUAL( spec.find( "RunCell(" ), std::string::npos );
    BOOST_CHECK_EQUAL( spec.find( "RunCell request" ), std::string::npos );
    BOOST_CHECK_EQUAL( readme.find( "kisurf_run_cell" ), std::string::npos );
    BOOST_CHECK_EQUAL( readme.find( "kisurf_run_action" ), std::string::npos );
    BOOST_CHECK_EQUAL( readme.find( "submit the accepted journal" ),
                       std::string::npos );
    BOOST_CHECK_NE( readme.find( "live board" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( AiNativeResearchReadmeDoesNotKeepBoundedPlanAsCurrentContract )
{
    const std::string readme = readRepoFile( {
            "docs", "research", "ai-native", "results", "README.md" } );

    BOOST_CHECK_EQUAL( readme.find( "bounded-plan" ), std::string::npos );
    BOOST_CHECK_EQUAL( readme.find( "bounded plan" ), std::string::npos );
}


BOOST_AUTO_TEST_CASE( LongTermArchitectureDocsUseQueriesForScriptFactPrefetch )
{
    const std::string architecture = readRepoFile( {
            "docs", "research", "ai-native", "results",
            "Long-Term Agent Runtime Architecture for KiSurf.md" } );
    const std::string roadmap = readRepoFile( {
            "docs", "research", "ai-native", "results",
            "kisurf-ai-native-detailed-implementation-roadmap.md" } );

    BOOST_CHECK_NE( architecture.find( "kisurf_run_script" ), std::string::npos );
    BOOST_CHECK_NE( architecture.find( "queries[]" ), std::string::npos );
    BOOST_CHECK_NE( architecture.find( "synchronous_prefetched_facts" ),
                    std::string::npos );
    BOOST_CHECK_NE( architecture.find( "prefetched_queries" ),
                    std::string::npos );
    BOOST_CHECK_EQUAL( architecture.find( "`prefetched_facts`" ),
                       std::string::npos );
    BOOST_CHECK_EQUAL( architecture.find( "显式传入" ), std::string::npos );
    BOOST_CHECK_EQUAL( roadmap.find( "`prefetched_facts`" ), std::string::npos );
    BOOST_CHECK_NE( roadmap.find( "prefetched_queries" ), std::string::npos );
    BOOST_CHECK_NE( roadmap.find( "runtime-managed prefetched query cache" ),
                    std::string::npos );
}


BOOST_AUTO_TEST_CASE( ScriptWorkerCppApiUsesScriptTerminology )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_python_worker.h" },
        { "include", "kisurf", "ai", "ai_python_local_worker.h" },
        { "include", "kisurf", "ai", "ai_python_worker_protocol.h" },
        { "include", "kisurf", "ai", "ai_script_execution_service.h" },
        { "include", "kisurf", "ai", "ai_session_tool_call_handler.h" },
        { "common", "kisurf", "ai", "ai_python_local_worker.cpp" },
        { "common", "kisurf", "ai", "ai_python_worker_protocol.cpp" },
        { "common", "kisurf", "ai", "ai_script_execution_service.cpp" },
        { "common", "kisurf", "ai", "ai_session_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        BOOST_CHECK_EQUAL( source.find( "AI_PYTHON_CELL" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "RunPythonCell" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "BuildRunCellRequest" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "EncodeRunCellRequest" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "ValidatePythonCellResultTarget" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "DecodeCellResult" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "RunCell(" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "recordPythonCellResultEvents" ),
                           std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( ScriptExecutionCppApiDoesNotExposeCellFieldNames )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_python_worker.h" },
        { "include", "kisurf", "ai", "ai_python_local_worker.h" },
        { "include", "kisurf", "ai", "ai_script_execution_service.h" },
        { "include", "kisurf", "ai", "ai_session_tool_call_handler.h" },
        { "common", "kisurf", "ai", "ai_python_local_worker.cpp" },
        { "common", "kisurf", "ai", "ai_script_execution_service.cpp" },
        { "common", "kisurf", "ai", "ai_session_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        BOOST_CHECK_EQUAL( source.find( "m_CellText" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "m_CellId" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "AI_SCRIPT_CELL_TARGET_VALIDATION_RESULT" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "m_CellRunning" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "m_ActivePythonEventCellId" ),
                           std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( PythonWorkerWireProtocolUsesScriptTerminology )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "api", "proto", "ai", "session.proto" },
        { "common", "kisurf", "ai", "ai_python_worker_protocol.cpp" },
        { "common", "kisurf", "ai", "python", "kisurf_ai", "__init__.py" },
        { "common", "kisurf", "ai", "python", "kisurf_ai", "worker.py" },
        { "common", "kisurf", "ai", "python", "kisurf_ai", "session.py" },
        { "common", "kisurf", "ai", "python", "kisurf_ai", "session_pb2.py" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        BOOST_CHECK_EQUAL( source.find( "RunCell" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "CellResult" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "message Cell" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "run_cell" ), std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "cell_result" ), std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( ScriptOperationRuntimeCppApiUsesBatchTerminology )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "include", "kisurf", "ai", "ai_script_operation_runtime.h" },
        { "common", "kisurf", "ai", "ai_script_operation_runtime.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        BOOST_CHECK_EQUAL( source.find( "AI_SCRIPT_OPERATION_PLAN" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "ExecuteBoundedPlan" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "bounded plan" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "Bounded plan" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "bounded-plan" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "boundedPlan" ),
                           std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( AiToolSchemasDoNotAdvertiseSurfacePatchAliases )
{
    const std::initializer_list<std::initializer_list<const char*>> files = {
        { "common", "kisurf", "ai", "ai_script_tool_contract.cpp" },
        { "common", "kisurf", "ai", "ai_session_tool_call_handler.cpp" },
        { "common", "kisurf", "ai", "ai_next_action_runtime.cpp" }
    };

    for( const auto& file : files )
    {
        const std::string source = readRepoFile( file );

        BOOST_CHECK_EQUAL( source.find( "Alias for operations" ),
                           std::string::npos );
        BOOST_CHECK_EQUAL( source.find( "operations, ops, or changes" ),
                           std::string::npos );
    }
}


BOOST_AUTO_TEST_CASE( NextActionProviderCatalogComesOnlyFromToolRegistryProjection )
{
    const std::string source = readRepoFile( {
            "common", "kisurf", "ai", "ai_next_action_runtime.cpp" } );

    BOOST_CHECK_EQUAL(
            source.find( "nextActionRuntimeCallableToolCatalogJson" ),
            std::string::npos );
    BOOST_CHECK_EQUAL(
            source.find( "nextActionRuntimeToolCatalogJson" ),
            std::string::npos );
}

BOOST_AUTO_TEST_SUITE_END()
