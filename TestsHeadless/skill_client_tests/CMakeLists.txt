set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_PROTOC_BINARIES OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(protobuf_BUILD_LIBPROTOC OFF CACHE BOOL "" FORCE)
add_subdirectory("${CLIENT_SOURCE_DIR}/3rd/protobuf/cmake" protobuf EXCLUDE_FROM_ALL)

add_executable(skill_client_state_tests
    $<TARGET_OBJECTS:mugen_base>
    SkillClientStateTest.cpp
    PartyWireTest.cpp
    "${CLIENT_SOURCE_DIR}/model/GameSessionModel.cpp"
    "${CLIENT_SOURCE_DIR}/core/event/EventDispatcher.cpp"
    "${CLIENT_SOURCE_DIR}/ui/input/ArtifactLoadoutData.cpp"
    "${CLIENT_SOURCE_DIR}/mugen/sim/input/ArtifactLoadoutRules.cpp"
    ArtifactLoadoutStoreStub.cpp
    "${CLIENT_SOURCE_DIR}/ui/party/PartyStore.cpp"
    "${CLIENT_SOURCE_DIR}/ui/party/PartySession.cpp"
    "${CLIENT_SOURCE_DIR}/ui/party/PartyDungeonLedger.cpp"
    "${CLIENT_SOURCE_DIR}/ui/party/PartyWire.cpp"
    "${CLIENT_SOURCE_DIR}/ui/widgets/skill/SkillLocalLogic.cpp"
    "${CLIENT_SOURCE_DIR}/ui/widgets/skill/SkillLocalState.cpp"
    "${CLIENT_SOURCE_DIR}/ui/progress/ArtifactSave.cpp"
    "${CLIENT_SOURCE_DIR}/ui/progress/SkillSave.cpp"
    "${CLIENT_SOURCE_DIR}/net/client_game.pb.cc"
    "${CLIENT_SOURCE_DIR}/net/game_types.pb.cc"
    "${DOCTEST_INCLUDE_DIR}/doctest.cpp"
)
mugen_apply_compile_settings(skill_client_state_tests)
target_include_directories(skill_client_state_tests BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/stubs")
target_include_directories(skill_client_state_tests PRIVATE "${DOCTEST_INCLUDE_DIR}")
target_compile_definitions(skill_client_state_tests PRIVATE MUGEN_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../Content")
target_link_libraries(skill_client_state_tests PRIVATE libprotobuf-lite Threads::Threads)
