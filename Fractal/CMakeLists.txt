# Compiler core, split into a static library so unit tests can link against it
# without rebuilding every translation unit. The Fractal executable is then a
# thin wrapper that links the core and provides only the CLI entry point.

set(FRACTAL_CORE_SOURCES
    Common.h
    Utilities.h
    Utilities.cpp
    json.hpp

    Types/Type.h

    Error/Position.h
    Error/Error.h
    Error/Error.cpp
    Error/Codes.h
    Error/Codes.cpp

    Lsp/Keywords.h
    Lsp/Keywords.cpp
    Lsp/Server.h
    Lsp/Server.cpp

    Sequence/Packages.h
    Sequence/Packages.cpp

    Lexer/Token.h
    Lexer/Lexer.h
    Lexer/Lexer.cpp

    Parser/Nodes.h
    Parser/Parser.h
    Parser/Parser.cpp
    Parser/CombineFiles.h
    Parser/CombineFiles.cpp
    Parser/Clone.h
    Parser/Clone.cpp

    Analysis/SemanticAnalyzer.h
    Analysis/SemanticAnalyzer.cpp
    Analysis/AnalyzerHelpers.h
    Analysis/AnalyzerFeatures.cpp
    Analysis/BoundsCheckElimination.h
    Analysis/BoundsCheckElimination.cpp

    IR/IR.h
    IR/IR.cpp
    IR/IRBuilder.h
    IR/IRBuilder.cpp
    IR/IRFeatures.cpp
    IR/Flow.h
    IR/Flow.cpp
    IR/Optimizer.h
    IR/Optimizer.cpp
    IR/PerformanceNotes.h
    IR/PerformanceNotes.cpp

    CodeGeneration/Instructions.h
    CodeGeneration/RegisterAllocator.h
    CodeGeneration/RegisterAllocator.cpp
    CodeGeneration/CodeGenerator.h
    CodeGeneration/CodeGenerator.cpp

    CodeEmission/CodeEmitter.h
    CodeEmission/IntelCodeEmission.h
    CodeEmission/IntelCodeEmission.cpp

    Sequence/Sequence.h
    Sequence/Sequence.cpp
    Sequence/Harness.h
    Sequence/Harness.cpp
)

add_library(FractalCore STATIC ${FRACTAL_CORE_SOURCES})
target_include_directories(FractalCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# The standard library's folder, used when FRACTAL_STD_PATH isn't set.
target_compile_definitions(FractalCore PUBLIC FRACTAL_STD_DIR="${PROJECT_SOURCE_DIR}/std")

set_property(TARGET FractalCore PROPERTY CXX_STANDARD 20)
set_property(TARGET FractalCore PROPERTY CXX_STANDARD_REQUIRED ON)

if(MSVC)
    target_compile_options(FractalCore PRIVATE /W4)
else()
    target_compile_options(FractalCore PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-switch)
endif()

add_executable(Fractal Fractal.cpp Fractal.h)
target_link_libraries(Fractal PRIVATE FractalCore)
set_property(TARGET Fractal PROPERTY CXX_STANDARD 20)

install(TARGETS Fractal DESTINATION bin)
