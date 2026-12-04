foreach(tool rsvg-convert patchelf)
  string(MAKE_C_IDENTIFIER ${tool} name)
  find_program(${name} ${tool})
  if(NOT ${name})
    message(FATAL_ERROR "An AppImage of Quarrel needs ${tool}")
  endif()
endforeach()

set(arch ${ARCH})
set(dir ${BUILD}/AppDir)
file(REMOVE_RECURSE ${dir})

foreach(component quarrel appimage)
  execute_process(COMMAND ${CMAKE_COMMAND} --install ${BUILD}
    --component ${component} --prefix ${dir}/usr
    OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
endforeach()

# a runpath is not read for the libraries of a library, an rpath is.
execute_process(COMMAND ${patchelf} --force-rpath
  --set-rpath "$ORIGIN/../lib" ${dir}/usr/bin/quarrel
  COMMAND_ERROR_IS_FATAL ANY)

file(WRITE ${dir}/AppRun
  "#!/bin/sh\nexec \"$(dirname \"$(readlink -f \"$0\")\")/usr/bin/quarrel\" \"$@\"\n")
file(CHMOD ${dir}/AppRun PERMISSIONS
  OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
  WORLD_READ WORLD_EXECUTE)
file(CREATE_LINK usr/share/applications/quarrel.desktop
  ${dir}/quarrel.desktop SYMBOLIC)
file(CREATE_LINK usr/share/icons/hicolor/scalable/apps/quarrel.svg
  ${dir}/quarrel.svg SYMBOLIC)

# appimagetool makes the .DirIcon that file managers show from a png.
execute_process(COMMAND ${rsvg_convert} -w 256 -h 256
  ${dir}/quarrel.svg -o ${dir}/quarrel.png
  COMMAND_ERROR_IS_FATAL ANY)

find_program(appimagetool appimagetool)
if(NOT appimagetool)
  set(appimagetool ${BUILD}/appimagetool)
  if(NOT EXISTS ${appimagetool})
    message(STATUS "Downloading appimagetool")
    file(DOWNLOAD
      https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-${arch}.AppImage
      ${appimagetool} STATUS status)
    list(GET status 0 code)
    if(code)
      file(REMOVE ${appimagetool})
      message(FATAL_ERROR "appimagetool did not download: ${status}")
    endif()
    file(CHMOD ${appimagetool} PERMISSIONS
      OWNER_READ OWNER_WRITE OWNER_EXECUTE)
  endif()
endif()

file(MAKE_DIRECTORY ${OUTPUT})
execute_process(COMMAND ${CMAKE_COMMAND} -E env ARCH=${arch}
  ${appimagetool} --no-appstream ${dir}
  ${OUTPUT}/quarrel-${VERSION}-${arch}.AppImage
  COMMAND_ERROR_IS_FATAL ANY)
