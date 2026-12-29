cmake_minimum_required(VERSION 3.13.4)

add_library(Nbdl MODULE Nbdl.cpp
                        Nbdl/TranslateCpp.cpp
                        Nbdl/Dialect.cpp
                        Nbdl/Passes.cpp
                        Nbdl/FlattenTransforms/DistinctName.cpp
                        Nbdl/FlattenTransforms/Infer.cpp
                        Nbdl/FlattenTransforms/Inline.cpp
                        Nbdl/FlattenTransforms/ListenNotify.cpp
                        Nbdl/FlattenTransforms/Loop.cpp
                        Nbdl/FlattenTransforms/Match.cpp
                        Nbdl/FlattenTransforms/Member.cpp
                        Nbdl/FlattenTransforms/SchirClang.cpp
                        Nbdl/FlattenTransforms/StorePath.cpp
                        Nbdl/Lower.cpp
                        Nbdl/CAdapter.cpp
                        Nbdl/Path.cpp
                        Nbdl/Invalidation.cpp)
target_compile_options(Nbdl PRIVATE -fno-rtti -fno-exceptions)
add_dependencies(Nbdl NbdlOpsIncGen NbdlPassesIncGen SchirCommonIncGen)
target_link_libraries(Nbdl PRIVATE SchirCommon)
install(TARGETS Nbdl
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
