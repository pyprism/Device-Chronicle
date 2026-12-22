find_package(Qt6 REQUIRED COMPONENTS Test)

foreach(name core linux)
    add_executable(test_${name} test_${name}.cpp)
    target_link_libraries(test_${name} PRIVATE chronicle-core Qt6::Test)
    add_test(NAME ${name} COMMAND test_${name})
endforeach()
