add_library(
    Convolve
    Convolve.cpp
    )

target_include_directories(Convolve PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Fft is the seam this sits on. Grain is linked for RingSpan alone — the shared power-of-two wrap
# arithmetic whose stated purpose is that no caller open-codes a mask — and linking rather than
# copying is what keeps it one definition: no src/Grain file moves (M6 INDEX §5).
target_link_libraries(Convolve PUBLIC Fft PRIVATE Grain EntangleAsserts)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
