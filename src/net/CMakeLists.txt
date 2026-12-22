# anno_net: Windows-only Winsock2 UDP lockstep multiplayer library for OPEN1503.
add_library(anno_net
  src/protocol.cpp
  src/udp_transport.cpp
  src/sim_transport.cpp
  src/lan_discovery.cpp
  src/session.cpp
)
target_include_directories(anno_net PUBLIC include)
target_link_libraries(anno_net PUBLIC anno_sim anno_formats)
if(WIN32)
  target_link_libraries(anno_net PRIVATE ws2_32)
endif()
target_compile_features(anno_net PUBLIC cxx_std_20)
anno_target_defaults(anno_net)

if(ANNO_BUILD_TESTS)
  add_executable(anno_net_tests
    tests/main.cpp
    tests/protocol_test.cpp
    tests/session_chaos_test.cpp
    tests/udp_loopback_test.cpp
  )
  target_link_libraries(anno_net_tests PRIVATE anno_net doctest::doctest)
  anno_target_defaults(anno_net_tests)
  anno_add_doctest(anno_net_tests)
endif()
