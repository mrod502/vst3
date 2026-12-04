add_executable(LiveIrTests LiveIrTests.cpp)
target_link_libraries(LiveIrTests PRIVATE LiveIr EntangleCatch2 EntangleAsserts)
catch_discover_tests(LiveIrTests)

# The same legs over fft::JuceFft, so "both backends" is one set of assertions run twice rather
# than one set with a caveat. It is the only LiveIr test that pulls JUCE, and it links no
# EntangleAsserts: -UNDEBUG flips JUCE_DEBUG in a TU that includes a JUCE header.
add_executable(LiveIrJuceTests LiveIrJuceTests.cpp)
target_link_libraries(LiveIrJuceTests PRIVATE LiveIr FftJuce EntangleCatch2)
catch_discover_tests(LiveIrJuceTests)

# Its own binary on the standing rule: the allocation legs replace global operator new, which a
# program may do exactly once — and the legs need a real allocation beside every zero before the
# zero means anything (F-019). Case names carry "live ir: " like the other two, because a
# target-named filter selects nothing and exits 0.
add_executable(LiveIrAllocTests LiveIrAllocTests.cpp)
target_link_libraries(LiveIrAllocTests PRIVATE LiveIr EntangleCatch2 EntangleAsserts)
catch_discover_tests(LiveIrAllocTests)
