# UnRAR's static library (grab's unrar port): unofficial::unrar::unrar, with unrar.h (UnRAR's
# dll.hpp). The Windows libraries UnRAR needs (shlwapi, psapi, wbemuuid, ...) are named by its own
# sources (#pragma comment(lib)), so the linker takes them by itself.
get_filename_component(_unrar_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

if(NOT TARGET unofficial::unrar::unrar)
    add_library(unofficial::unrar::unrar STATIC IMPORTED)
    set_target_properties(unofficial::unrar::unrar PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_unrar_root}/include"
        IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
        IMPORTED_LOCATION_DEBUG "${_unrar_root}/debug/lib/unrar.lib"
        IMPORTED_LOCATION_RELEASE "${_unrar_root}/lib/unrar.lib"
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
endif()

unset(_unrar_root)
