include(GoogleTest)

add_executable(test_ws_inject test_ws_inject.cpp)
target_link_libraries(test_ws_inject
    PRIVATE
        GoodNet::sdk
        goodnet_ws_inject_objects
        Threads::Threads
        GTest::gtest
        GTest::gtest_main)
target_compile_features(test_ws_inject PRIVATE cxx_std_23)
if(COMMAND goodnet_apply_pch)
    goodnet_apply_pch(test_ws_inject)
endif()
gtest_discover_tests(test_ws_inject
    DISCOVERY_TIMEOUT 30
    PROPERTIES TIMEOUT 60)
