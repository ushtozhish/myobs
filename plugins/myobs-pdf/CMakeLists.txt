# Input «PDF»: pages drawn by PDFium (bblanchon/pdfium-binaries, BSD-3 / Apache-2.0; ci/build-app.ps1 takes it
# pinned by hash). pdfium.dll goes next to myobs.exe (the program's folder is searched for a plugin's own DLLs;
# never into obs-plugins/64bit: every DLL there is opened as a plugin).
add_library(pdfium SHARED IMPORTED)
set_target_properties(pdfium PROPERTIES IMPORTED_IMPLIB "${MYOBS_PDFIUM_DIR}/lib/pdfium.dll.lib"
                                        IMPORTED_LOCATION "${MYOBS_PDFIUM_DIR}/bin/pdfium.dll"
                                        INTERFACE_INCLUDE_DIRECTORIES "${MYOBS_PDFIUM_DIR}/include")

add_library(myobs-pdf MODULE myobs-pdf.cpp)
target_link_libraries(myobs-pdf PRIVATE OBS::libobs pdfium)
set_target_properties(myobs-pdf PROPERTIES PREFIX "")
install(TARGETS myobs-pdf LIBRARY DESTINATION ${MYOBS_PLUGIN_DIR} RUNTIME DESTINATION ${MYOBS_PLUGIN_DIR})
install(FILES "${MYOBS_PDFIUM_DIR}/bin/pdfium.dll" DESTINATION ${MYOBS_BIN_DIR})
install(FILES "${MYOBS_PDFIUM_DIR}/LICENSE" DESTINATION licenses RENAME pdfium-binaries-LICENSE.txt)
install(DIRECTORY "${MYOBS_PDFIUM_DIR}/licenses/" DESTINATION licenses/pdfium)
