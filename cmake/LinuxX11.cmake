# Build RT64 as a static library using the SDL/Vulkan window path.
# RT64 does not use X11 at runtime, but SDL's SDL_syswm.h unconditionally
# includes X11/Xlib.h (sdl2-compat is built with X11 support enabled).
# Both libX11 headers (Xlib.h) and xorgproto headers (X11/X.h) are required.
# Pass them via add_compile_options() before add_subdirectory so RT64 sees them.

# Prefer explicit hints (pass -DX11_INCLUDE_DIR=... and -DXORGPROTO_INCLUDE_DIR=...
# on the cmake command line if FindX11 can't locate them automatically).
find_package(X11 QUIET)

# xorgproto provides X11/X.h, which is a separate package from libX11 on NixOS.
if(NOT XORGPROTO_INCLUDE_DIR)
    find_path(XORGPROTO_INCLUDE_DIR "X11/X.h"
        HINTS ${X11_INCLUDE_DIR}
        PATH_SUFFIXES "include")
endif()
if(NOT XORGPROTO_INCLUDE_DIR AND EXISTS "/nix/store")
    # NixOS-specific fallback: glob for the xorgproto package.
    file(GLOB _xproto_paths "/nix/store/*-xorgproto-*/include")
    list(GET _xproto_paths 0 XORGPROTO_INCLUDE_DIR)
endif()
if(NOT X11_INCLUDE_DIR AND EXISTS "/nix/store")
    file(GLOB _x11_paths "/nix/store/*-libx11-*-dev/include")
    list(GET _x11_paths 0 X11_INCLUDE_DIR)
endif()

# FindX11 can return a list of directories (one per X11 lib on NixOS), so
# use include_directories() rather than a single -I flag.
if(X11_INCLUDE_DIR)
    include_directories(${X11_INCLUDE_DIR})
endif()
if(XORGPROTO_INCLUDE_DIR)
    include_directories(${XORGPROTO_INCLUDE_DIR})
endif()
message(STATUS "X11 include: ${X11_INCLUDE_DIR}")
message(STATUS "xorgproto include: ${XORGPROTO_INCLUDE_DIR}")
