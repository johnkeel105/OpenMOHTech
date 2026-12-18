set(PROJECT_NAME openmohaa)
# OpenMOHTech has its own version line, distinct from upstream OpenMoHAA (0.83.x).
# Display form is the release name (v.01, v.02, ...); numeric form for CMake.
set(PROJECT_VERSION 0.10.0)
set(PRODUCT_VERSION_DISPLAY "v.10")

set(SERVER_NAME omohaaded)
set(CLIENT_NAME openmohaa)

set(BASEGAME)

set(CGAME_MODULE cgame)
set(GAME_MODULE game)
set(UI_MODULE ui)

# OpenMOHTech icon, generated from icon.png (repo root)
set(WINDOWS_ICON_PATH ${CMAKE_SOURCE_DIR}/misc/windows/mohtech.ico)

set(MACOS_ICON_PATH ${CMAKE_SOURCE_DIR}/misc/macos/openmohaa.icns)
set(MACOS_BUNDLE_ID org.openmohaa.${CLIENT_NAME})

set(COPYRIGHT "OpenMoHAA Copyright © 2025 OpenMoHAA Team, Inc. All rights reserved.")

set(CONTACT_EMAIL "")
set(PROTOCOL_HANDLER_SCHEME openmohaa)
