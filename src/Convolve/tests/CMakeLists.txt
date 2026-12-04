add_executable(ConvolveTests ConvolveTests.cpp)
target_link_libraries(ConvolveTests PRIVATE Convolve Fft EntangleCatch2 EntangleAsserts)
catch_discover_tests(ConvolveTests)

# The same legs over fft::JuceFft, so "both backends" is one set of assertions run twice rather
# than one set with a caveat. It is the only Convolve test that pulls JUCE, and it links no
# EntangleAsserts: -UNDEBUG flips JUCE_DEBUG in a TU that includes a JUCE header.
add_executable(ConvolveEngineJuceTests ConvolveEngineJuceTests.cpp)
target_link_libraries(ConvolveEngineJuceTests PRIVATE Convolve Fft FftJuce EntangleCatch2)
catch_discover_tests(ConvolveEngineJuceTests)

# Its own binary on the standing rule: the allocation legs replace global operator new, which a
# program may do exactly once — and the legs need a real allocation beside every zero before the
# zero means anything (F-019). The case names carry "convolve:" like the other two, because a
# target-named filter selects nothing and exits 0.
add_executable(ConvolveAllocTests ConvolveAllocTests.cpp)
target_link_libraries(ConvolveAllocTests PRIVATE Convolve Fft EntangleCatch2 EntangleAsserts)
catch_discover_tests(ConvolveAllocTests)
