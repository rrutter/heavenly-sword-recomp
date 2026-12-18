# Injected into the title's CMake project (CMAKE_PROJECT_INCLUDE) on hosts without bash: at the end of
# the directory, write what tools/link-title.sh would get -- the title's objects and the extra link
# inputs (hs.cmake's PS5_TITLE_LINK_INPUTS) -- for the builder's link step (hsbuild/ps5link.py).
function(hs_write_link_inputs)
	file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/link-objects.txt CONTENT "$<JOIN:$<TARGET_OBJECTS:samples>,\n>\n")
	string(REPLACE ";" "\n" extra "${PS5_TITLE_LINK_INPUTS}")
	file(WRITE ${CMAKE_BINARY_DIR}/link-extra.txt "${extra}\n")
endfunction()
cmake_language(DEFER CALL hs_write_link_inputs)
