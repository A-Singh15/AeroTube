# Linux install rules and the .deb / .rpm packages (CPack). Included from the top-level CMakeLists.txt on Linux, after
# the targets exist. See docs/DEVELOPMENT.md 3.87 (packaging) and 6 (release process).
#
#   cmake -S . -B build/linux-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
#   cmake --build build/linux-release
#   cmake --install build/linux-release --prefix /tmp/stage          # or: DESTDIR=... cmake --install ...
#   cd build/linux-release && cpack -G DEB && cpack -G RPM             # aerotube_<ver>_amd64.deb, aerotube-<ver>-1.x86_64.rpm
#
# What gets installed (FHS, prefix /usr for packages, /usr/local by default):
#   bin/aerotube                                                   the app (assets are embedded: one file)
#   share/applications/io.github.aarons.AeroTube.desktop    menu entry, aerotube: links
#   share/metainfo/io.github.aarons.AeroTube.metainfo.xml   software centers
#   share/icons/hicolor/<size>/apps/io.github.aarons.AeroTube.{png,svg}
#   share/doc/aerotube/{copyright,THIRD_PARTY_NOTICES.md,OFL.txt}
# tools/package-linux.sh builds the release packages (and the AppImage); packaging/linux/ holds the Flatpak manifest.

include(GNUInstallDirs)

set(ST_APP_ID io.github.aarons.AeroTube)
set(ST_PKG_DIR ${CMAKE_CURRENT_LIST_DIR}/../packaging/linux)
get_filename_component(ST_PKG_DIR ${ST_PKG_DIR} ABSOLUTE)
get_filename_component(ST_SRC_ROOT ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)

# The app: target AeroTube (src/app) is "AeroTube.exe" on Windows and "aerotube" here, the name the desktop file,
# the metainfo (<provides><binary>), the Flatpak manifest (command:) and the docs use.
if(TARGET AeroTube)
    set_target_properties(AeroTube PROPERTIES OUTPUT_NAME aerotube)
    install(TARGETS AeroTube RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT app)
else()
    message(STATUS "LinuxPackaging: no AeroTube target yet (src/app not ported): installing the data files only")
endif()

install(FILES ${ST_PKG_DIR}/${ST_APP_ID}.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT app)
# The metainfo's newest <release> is the project version: when the version in project() is bumped before the release
# notes are written into packaging/linux/, the installed copy gets an entry for it (dated today, or SOURCE_DATE_EPOCH)
# so software centers and `flatpak info` never show the previous version. The source file keeps the curated list.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ST_PKG_DIR}/${ST_APP_ID}.metainfo.xml)
file(READ ${ST_PKG_DIR}/${ST_APP_ID}.metainfo.xml _st_metainfo)
string(FIND "${_st_metainfo}" "<release version=\"${PROJECT_VERSION}\"" _st_has_release)
if(_st_has_release EQUAL -1)
    string(TIMESTAMP _st_today "%Y-%m-%d" UTC)
    string(REPLACE "<releases>"
        "<releases>\n    <release version=\"${PROJECT_VERSION}\" date=\"${_st_today}\">\n      <url>https://github.com/A-Singh15/AeroTube/releases/tag/v${PROJECT_VERSION}</url>\n    </release>"
        _st_metainfo "${_st_metainfo}")
    message(STATUS "LinuxPackaging: the metainfo has no <release> ${PROJECT_VERSION}: the installed copy gets one")
endif()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/${ST_APP_ID}.metainfo.xml "${_st_metainfo}")
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${ST_APP_ID}.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo COMPONENT app)
install(DIRECTORY ${ST_PKG_DIR}/icons/hicolor
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons COMPONENT app)
# Licenses: Debian wants share/doc/<package>/copyright; RPM gets the same folder.
set(ST_DOC_DIR ${CMAKE_INSTALL_DATADIR}/doc/aerotube)
install(FILES ${ST_SRC_ROOT}/LICENSE DESTINATION ${ST_DOC_DIR} RENAME copyright COMPONENT app)
install(FILES ${ST_SRC_ROOT}/THIRD_PARTY_NOTICES.md ${ST_SRC_ROOT}/assets/fonts/OFL.txt
        DESTINATION ${ST_DOC_DIR} COMPONENT app)

# ---- CPack: .deb and .rpm ------------------------------------------------------------------------------------------
# One package "aerotube" for x86_64. Its library dependencies are computed from the binary (dpkg-shlibdeps / rpm's
# find-requires), so a package fits the distribution release it was built on (and newer ones that keep the same
# library sonames): FFmpeg's sonames change between releases (Ubuntu 24.04: libavformat60, 26.04: libavformat62), so
# the release builds one .deb per Ubuntu LTS (CI: .github/workflows/linux.yml).
set(CPACK_PACKAGE_NAME aerotube)
set(CPACK_PACKAGE_VENDOR "AaronS")
set(CPACK_PACKAGE_CONTACT "AaronS <A-Singh15@users.noreply.github.com>")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Your music library, played from YouTube")
set(CPACK_PACKAGE_DESCRIPTION
    "AeroTube is a fast, native music player written in C++. Browse YouTube Music or the open MusicBrainz catalog \
without a Spotify account, import your Spotify library export, and play every song from its matching YouTube \
recording. Synced lyrics, offline downloads, podcasts, internet radio, audiobooks, an equalizer and themes. \
AeroTube is an independent project, not affiliated with Spotify, YouTube or Google.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://a-singh15.github.io/AeroTube/")
set(CPACK_RESOURCE_FILE_LICENSE ${ST_SRC_ROOT}/LICENSE)
set(CPACK_PACKAGE_INSTALL_DIRECTORY aerotube)
set(CPACK_STRIP_FILES TRUE)
set(CPACK_SOURCE_IGNORE_FILES "/\\\\.git/" "/build/" "/dist/")
if(NOT CPACK_GENERATOR)
    set(CPACK_GENERATOR "DEB;RPM")
endif()
# Packages install to /usr whatever the configure-time prefix was (that one is for `cmake --install`).
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)

# Debian / Ubuntu
set(CPACK_DEBIAN_PACKAGE_NAME aerotube)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)                          # aerotube_<ver>-<release>_amd64.deb
# The revision names the release the package was built for (tools/package-linux.sh: 1~ubuntu24.04, 1~ubuntu26.04),
# so the two .debs of a release have different file names; "~" sorts below a plain "1".
set(ST_DEB_RELEASE "1" CACHE STRING "Debian revision of the .deb")
set(CPACK_DEBIAN_PACKAGE_RELEASE ${ST_DEB_RELEASE})
set(CPACK_DEBIAN_PACKAGE_SECTION sound)
set(CPACK_DEBIAN_PACKAGE_PRIORITY optional)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_GENERATE_SHLIBS OFF)
# Not linked, but used at run time when present: the Spotify login window (WebKitGTK 6.0, if the app opens it with
# dlopen), the keyring that stores the session (any Secret Service: GNOME Keyring, KWallet, KeePassXC), portals,
# iso-codes (the radio's country names in the UI language; English without it).
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "libwebkitgtk-6.0-4, gnome-keyring | kwalletmanager | keepassxc, xdg-desktop-portal, iso-codes")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://a-singh15.github.io/AeroTube/")

# Fedora / openSUSE (rpmbuild needed: Ubuntu's "rpm" package)
set(CPACK_RPM_PACKAGE_NAME aerotube)
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)                             # aerotube-<ver>-1.x86_64.rpm
set(CPACK_RPM_PACKAGE_RELEASE 1)
set(CPACK_RPM_PACKAGE_LICENSE "BSD-4-Clause")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Multimedia")
set(CPACK_RPM_PACKAGE_URL "https://a-singh15.github.io/AeroTube/")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
set(CPACK_RPM_PACKAGE_AUTOPROV OFF)
set(CPACK_RPM_PACKAGE_SUGGESTS "webkitgtk6.0, iso-codes")
# Don't claim directories the filesystem / hicolor-icon-theme packages own.
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /usr/share/applications /usr/share/metainfo /usr/share/icons /usr/share/icons/hicolor)
foreach(_s 16x16 22x22 24x24 32x32 48x48 64x64 128x128 256x256 512x512 scalable)
    list(APPEND CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
         /usr/share/icons/hicolor/${_s} /usr/share/icons/hicolor/${_s}/apps)
endforeach()

include(CPack)
