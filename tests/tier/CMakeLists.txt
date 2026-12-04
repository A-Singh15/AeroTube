add_executable(tier_test tier_test.cpp ${CMAKE_SOURCE_DIR}/src/app/AccessTierModel.cpp)
target_link_libraries(tier_test PRIVATE st_core)
