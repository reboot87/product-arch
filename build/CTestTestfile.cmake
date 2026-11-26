# CMake generated Testfile for 
# Source directory: E:/aiwork/production_engine
# Build directory: E:/aiwork/production_engine/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
if(CTEST_CONFIGURATION_TYPE MATCHES "^([Dd][Ee][Bb][Uu][Gg])$")
  add_test(unit "E:/aiwork/production_engine/build/Debug/engine_tests.exe")
  set_tests_properties(unit PROPERTIES  _BACKTRACE_TRIPLES "E:/aiwork/production_engine/CMakeLists.txt;148;add_test;E:/aiwork/production_engine/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee])$")
  add_test(unit "E:/aiwork/production_engine/build/Release/engine_tests.exe")
  set_tests_properties(unit PROPERTIES  _BACKTRACE_TRIPLES "E:/aiwork/production_engine/CMakeLists.txt;148;add_test;E:/aiwork/production_engine/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Mm][Ii][Nn][Ss][Ii][Zz][Ee][Rr][Ee][Ll])$")
  add_test(unit "E:/aiwork/production_engine/build/MinSizeRel/engine_tests.exe")
  set_tests_properties(unit PROPERTIES  _BACKTRACE_TRIPLES "E:/aiwork/production_engine/CMakeLists.txt;148;add_test;E:/aiwork/production_engine/CMakeLists.txt;0;")
elseif(CTEST_CONFIGURATION_TYPE MATCHES "^([Rr][Ee][Ll][Ww][Ii][Tt][Hh][Dd][Ee][Bb][Ii][Nn][Ff][Oo])$")
  add_test(unit "E:/aiwork/production_engine/build/RelWithDebInfo/engine_tests.exe")
  set_tests_properties(unit PROPERTIES  _BACKTRACE_TRIPLES "E:/aiwork/production_engine/CMakeLists.txt;148;add_test;E:/aiwork/production_engine/CMakeLists.txt;0;")
else()
  add_test(unit NOT_AVAILABLE)
endif()
