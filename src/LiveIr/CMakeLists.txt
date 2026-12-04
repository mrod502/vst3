add_library(
    LiveIr
    IrConditioner.cpp
    LiveIrEngine.cpp
    SnapshotHistory.cpp
    )

target_include_directories(LiveIr PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Convolve is the wet path this library drives and Fft the seam its kernel spectra are written on.
# Grain is linked for RingSpan, GrainWindow and TransformFactory: linking rather than copying is
# what keeps each of those one definition, and no src/Grain file moves (M6 INDEX §5).
target_link_libraries(LiveIr PUBLIC Convolve Engine Fft Grain PRIVATE EntangleAsserts)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
