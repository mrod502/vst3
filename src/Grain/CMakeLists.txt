add_library(
    Grain
    OlaAccumulator.cpp
    Window.cpp
    GrainHistory.cpp
    GrainEngine.cpp
    )

target_include_directories(Grain PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(Grain PUBLIC Engine Fft PRIVATE EntangleAsserts)
if(ENTANGLE_GRAIN_STAGE_TIMERS)
    target_compile_definitions(Grain PUBLIC ENTANGLE_GRAIN_STAGE_TIMERS=1)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
