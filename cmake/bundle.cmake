set(CPACK_PACKAGE_NAME quarrel)
set(CPACK_PACKAGE_VENDOR "Vexcited")
set(CPACK_PACKAGE_CONTACT "Mikkel ALMONTE--RINGAUD <contact@vexcited.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "One place to quarrel across platforms.")
set(CPACK_PACKAGE_DESCRIPTION
  "Quarrel is a native chat client, with voice, video and screen sharing.")
set(CPACK_PACKAGE_HOMEPAGE_URL https://code.vexcited.com/quarrel/quarrel)
set(CPACK_RESOURCE_FILE_LICENSE ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE)
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_BINARY_DIR}/dist)
set(CPACK_GENERATOR "DEB;RPM")

# the libraries quarrel fetches have install rules of their own, for headers
# and archives that no package wants.
set(CPACK_COMPONENTS_ALL quarrel)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)
set(CPACK_DEB_COMPONENT_INSTALL ON)
set(CPACK_RPM_COMPONENT_INSTALL ON)

set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION net)
# dpkg-shlibdeps reads the packages of the machine, which only a debian has.
if(EXISTS /etc/debian_version)
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
else()
  message(STATUS "quarrel: not a debian, its deb declares no dependencies")
endif()

set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE GPL-3.0-only)
set(CPACK_RPM_PACKAGE_GROUP Applications/Internet)
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
  /usr/share/applications
  /usr/share/icons
  /usr/share/icons/hicolor
  /usr/share/icons/hicolor/scalable
  /usr/share/icons/hicolor/scalable/apps)

# what an appimage leaves to the machine: the c library, the drivers and what
# loads modules of the machine at run time.
install(RUNTIME_DEPENDENCY_SET quarrel_libraries
  PRE_EXCLUDE_REGEXES
    "^ld-linux" "^lib(c|m|dl|rt|pthread|resolv|mvec|util)\\.so"
    "^lib(gcc_s|stdc\\+\\+|gomp)\\.so"
    "^lib(vulkan|drm|va|va-.*|vdpau|vpl|OpenCL)\\.so"
    "^lib(X.*|xcb.*|wayland-.*|xkbcommon)\\.so"
    "^lib(fontconfig|freetype|harfbuzz|fribidi|expat|z)\\.so"
    "^lib(glib|gobject|gio|gmodule)-2\\.0\\.so"
    "^libpipewire-0\\.3\\.so" "^libsystemd\\.so"
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  COMPONENT appimage EXCLUDE_FROM_ALL)

add_custom_target(appimage
  COMMAND ${CMAKE_COMMAND} -DBUILD=${CMAKE_BINARY_DIR}
    -DOUTPUT=${CPACK_PACKAGE_DIRECTORY} -DVERSION=${PROJECT_VERSION}
    -DARCH=${CMAKE_SYSTEM_PROCESSOR}
    -P ${CMAKE_CURRENT_LIST_DIR}/appimage.cmake
  DEPENDS quarrel USES_TERMINAL VERBATIM)

include(CPack)
