# The player bar's quality badge (app/StreamQuality, standalone): labels, the shortfall rule, tooltip, and MAX store.
add_executable(streamquality_test streamquality_test.cpp ${CMAKE_SOURCE_DIR}/src/app/StreamQuality.cpp
               ${CMAKE_SOURCE_DIR}/src/app/MaxTracks.cpp)
target_link_libraries(streamquality_test PRIVATE st_core)
