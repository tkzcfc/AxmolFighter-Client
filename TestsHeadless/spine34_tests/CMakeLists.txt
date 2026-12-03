# 独立原生运行时回归，不链接引擎、渲染器或 sim。
file(GLOB SPINE34_NATIVE_SOURCES CONFIGURE_DEPENDS
    "${CLIENT_SOURCE_DIR}/3rd/spine_3_4/*.c")
add_executable(mugen_spine34_loader_tests
    ${SPINE34_NATIVE_SOURCES}
    "${MUGEN_DIR}/render/spine/Spine34AtlasLoader.cpp"
    "${MUGEN_DIR}/render/spine/Spine34VertexBuffer.cpp"
    Spine34AtlasLoaderTest.cpp
    Spine34VertexBufferTest.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../sim_tests/Main.cpp"
    "${DOCTEST_INCLUDE_DIR}/doctest.cpp"
)
target_compile_definitions(mugen_spine34_loader_tests PRIVATE MG_SPINE_USE_3_4=1)
target_include_directories(mugen_spine34_loader_tests PRIVATE
    "${CLIENT_SOURCE_DIR}" "${CLIENT_SOURCE_DIR}/3rd" "${DOCTEST_INCLUDE_DIR}")
