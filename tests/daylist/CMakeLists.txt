# Daylist (app/Daylist) on synthetic histories: the parts of the day, the picks, stability, exclusions, and titles.
add_executable(daylist_test daylist_test.cpp
    ${CMAKE_SOURCE_DIR}/src/app/Daylist.cpp
    ${CMAKE_SOURCE_DIR}/src/app/SmartLists.cpp
    ${CMAKE_SOURCE_DIR}/src/app/ListenStats.cpp
    ${CMAKE_SOURCE_DIR}/src/app/Genres.cpp
    ${CMAKE_SOURCE_DIR}/src/app/ContentFilter.cpp
    ${CMAKE_SOURCE_DIR}/src/app/Blacklist.cpp
    ${CMAKE_SOURCE_DIR}/src/app/Snooze.cpp)
target_link_libraries(daylist_test PRIVATE st_catalog st_core)
if(NOT WIN32)
    target_link_libraries(daylist_test PRIVATE PkgConfig::ST_GLIB)   # app/ListenStats: local time through GTimeZone
endif()
