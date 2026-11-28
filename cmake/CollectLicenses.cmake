# Automatically discovers all third-party targets linked (transitively) into an executable
# and installs the root LICENSE, individual license files, and a combined THIRD_PARTY_NOTICES.txt.
#
# Guardrails:
# - Every subdirectory in third_party/ MUST contain a LICENSE* or COPYING* file (checked at configure time).
# - Every IMPORTED CMake target transitively linked into the target is inspected automatically so newly
#   added find_package(...) dependencies are included without maintaining a hardcoded package list.

function(_tickforge_collect_linked_targets root_target out_in_tree out_imported)
    set(queue "${root_target}")
    set(visited "")
    set(in_tree "")
    set(imported "")

    while(queue)
        list(POP_FRONT queue cur)
        if(cur IN_LIST visited OR NOT TARGET "${cur}")
            continue()
        endif()
        list(APPEND visited "${cur}")

        get_target_property(is_imported "${cur}" IMPORTED)
        if(is_imported)
            if(NOT cur MATCHES "^Threads::")
                list(APPEND imported "${cur}")
            endif()
        else()
            list(APPEND in_tree "${cur}")
        endif()

        foreach(prop IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(deps "${cur}" ${prop})
            if(deps)
                foreach(dep IN LISTS deps)
                    # Strip generator expressions ($<LINK_ONLY:foo>) and directory-id suffixes (foo::@id)
                    string(REGEX REPLACE "^\\$<[^:>]+:([^>]+)>$" "\\1" clean_dep "${dep}")
                    string(REGEX REPLACE "::@[^;]+$" "" clean_dep "${clean_dep}")
                    if(TARGET "${clean_dep}" AND NOT clean_dep IN_LIST visited)
                        list(APPEND queue "${clean_dep}")
                    endif()
                endforeach()
            endif()
        endforeach()
    endwhile()

    set(${out_in_tree} "${in_tree}" PARENT_SCOPE)
    set(${out_imported} "${imported}" PARENT_SCOPE)
endfunction()

function(_tickforge_find_license_in_dir dir out_file)
    file(GLOB candidates
        "${dir}/LICENSE"
        "${dir}/LICENSE.*"
        "${dir}/LICENSE-*"
        "${dir}/COPYING"
        "${dir}/COPYING.*"
        "${dir}/COPYRIGHT"
        "${dir}/copyright"
    )
    list(SORT candidates)
    if(candidates)
        list(GET candidates 0 first_match)
        set(${out_file} "${first_match}" PARENT_SCOPE)
    else()
        set(${out_file} "" PARENT_SCOPE)
    endif()
endfunction()

function(_tickforge_locate_imported_license pkg_key hint_dirs out_file)
    string(TOLOWER "${pkg_key}" pkg_lower)
    string(REPLACE "_" "-" pkg_dash "${pkg_lower}")

    set(search_dirs "")
    foreach(d IN LISTS hint_dirs)
        if(d AND IS_DIRECTORY "${d}")
            list(APPEND search_dirs "${d}")
            get_filename_component(p1 "${d}" DIRECTORY)
            get_filename_component(p2 "${p1}" DIRECTORY)
            get_filename_component(p3 "${p2}" DIRECTORY)
            foreach(p IN ITEMS "${p1}" "${p2}" "${p3}")
                if(p AND IS_DIRECTORY "${p}")
                    list(APPEND search_dirs "${p}")
                    # vcpkg layout: <installed>/<triplet>/share/<port>/copyright
                    list(APPEND search_dirs
                        "${p}/share/${pkg_lower}"
                        "${p}/share/${pkg_dash}"
                    )
                    if(pkg_lower STREQUAL "boost")
                        list(APPEND search_dirs "${p}/share/boost-config" "${p}/share/boost-asio" "${p}/share/boost-beast")
                    elseif(pkg_lower STREQUAL "nlohmann_json")
                        list(APPEND search_dirs "${p}/share/nlohmann-json")
                    endif()
                endif()
            endforeach()
        endif()
    endforeach()

    # Standard Linux distro license / doc locations (Debian/Ubuntu, Fedora/RHEL, Arch), including versioned dirs
    file(GLOB distro_dirs
        "/usr/share/licenses/${pkg_lower}*"
        "/usr/share/licenses/${pkg_dash}*"
        "/usr/share/licenses/lib${pkg_lower}*"
        "/usr/share/doc/${pkg_lower}*"
        "/usr/share/doc/${pkg_dash}*"
        "/usr/share/doc/lib${pkg_lower}*"
    )
    if(pkg_lower STREQUAL "openssl")
        file(GLOB ssl_dirs "/usr/share/doc/libssl*" "/usr/share/licenses/openssl*")
        list(APPEND distro_dirs ${ssl_dirs})
    elseif(pkg_lower STREQUAL "nlohmann_json")
        file(GLOB json_dirs "/usr/share/doc/nlohmann-json*" "/usr/share/licenses/nlohmann-json*")
        list(APPEND distro_dirs ${json_dirs})
    endif()
    list(APPEND search_dirs ${distro_dirs})

    list(REMOVE_DUPLICATES search_dirs)
    foreach(sd IN LISTS search_dirs)
        if(IS_DIRECTORY "${sd}")
            _tickforge_find_license_in_dir("${sd}" found)
            if(found)
                set(${out_file} "${found}" PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()

    set(${out_file} "" PARENT_SCOPE)
endfunction()

function(tickforge_install_licenses target dest_root)
    set(stage_dir "${PROJECT_BINARY_DIR}/collected_licenses")
    install(FILES
        "${PROJECT_SOURCE_DIR}/LICENSE"
        "${stage_dir}/THIRD_PARTY_NOTICES.txt"
        DESTINATION "${dest_root}"
    )
    install(DIRECTORY "${stage_dir}/licenses" DESTINATION "${dest_root}")

    cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}"
        CALL _tickforge_generate_licenses "${target}")
endfunction()

function(_tickforge_generate_licenses target)
    if(NOT EXISTS "${PROJECT_SOURCE_DIR}/LICENSE")
        message(FATAL_ERROR "Missing root LICENSE file at ${PROJECT_SOURCE_DIR}/LICENSE")
    endif()

    _tickforge_collect_linked_targets("${target}" in_tree_targets imported_targets)

    # 1. Discover all vendored subdirectories in third_party/ and verify none lacks a license.
    set(tp_root "${PROJECT_SOURCE_DIR}/third_party")
    file(GLOB tp_children RELATIVE "${tp_root}" "${tp_root}/*")
    list(SORT tp_children)

    set(entries "")
    foreach(child IN LISTS tp_children)
        set(child_dir "${tp_root}/${child}")
        if(IS_DIRECTORY "${child_dir}")
            _tickforge_find_license_in_dir("${child_dir}" lic_path)
            if(NOT lic_path)
                message(FATAL_ERROR
                    "Vendored dependency 'third_party/${child}' has no LICENSE/COPYING file. "
                    "Add its license file so release archives stay compliant.")
            endif()
            list(APPEND entries "${child}|vendored (third_party/${child})|${lic_path}")
        endif()
    endforeach()

    # Also check if any linked in-tree target lives under third_party/ in a nested path not caught above.
    foreach(t IN LISTS in_tree_targets)
        get_target_property(t_src "${t}" SOURCE_DIR)
        if(t_src AND t_src MATCHES "^${tp_root}/([^/]+)")
            set(pkg "${CMAKE_MATCH_1}")
            _tickforge_find_license_in_dir("${tp_root}/${pkg}" lic_path)
            if(NOT lic_path)
                message(FATAL_ERROR "Target '${t}' in third_party/${pkg} is missing a LICENSE file.")
            endif()
        endif()
    endforeach()

    # 2. Discover external packages from CMake's global PACKAGES_FOUND registry and IMPORTED targets.
    set(seen_pkgs "")
    get_property(global_pkgs GLOBAL PROPERTY PACKAGES_FOUND)
    set(candidate_pkgs "")
    foreach(gp IN LISTS global_pkgs)
        if(NOT gp MATCHES "^(Threads|Git|PkgConfig|Python3|PythonInterp|Backtrace|boost_.*)$")
            list(APPEND candidate_pkgs "${gp}")
        endif()
    endforeach()
    foreach(imp IN LISTS imported_targets)
        if(imp MATCHES "^([^:]+)::")
            list(APPEND candidate_pkgs "${CMAKE_MATCH_1}")
        else()
            list(APPEND candidate_pkgs "${imp}")
        endif()
    endforeach()

    foreach(pkg IN LISTS candidate_pkgs)
        string(TOLOWER "${pkg}" pkg_id)
        if(pkg_id IN_LIST seen_pkgs)
            continue()
        endif()
        list(APPEND seen_pkgs "${pkg_id}")

        # Gather hint paths from standard <Pkg>_* variables and any matching IMPORTED targets.
        set(hints "")
        string(TOUPPER "${pkg}" pkg_upper)
        foreach(v IN ITEMS
                "${pkg}_INCLUDE_DIRS" "${pkg}_INCLUDE_DIR" "${pkg}_DIR" "${pkg}_ROOT_DIR"
                "${pkg_upper}_INCLUDE_DIRS" "${pkg_upper}_INCLUDE_DIR" "${pkg_upper}_ROOT_DIR")
            if(DEFINED "${v}" AND NOT "${${v}}" STREQUAL "")
                foreach(item IN LISTS "${v}")
                    if(EXISTS "${item}")
                        list(APPEND hints "${item}")
                    endif()
                endforeach()
            endif()
        endforeach()
        foreach(imp2 IN LISTS imported_targets)
            if(imp2 STREQUAL "${pkg}" OR imp2 MATCHES "^${pkg}::")
                foreach(p IN ITEMS INTERFACE_INCLUDE_DIRECTORIES IMPORTED_LOCATION IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_DEBUG)
                    get_target_property(val "${imp2}" ${p})
                    if(val)
                        foreach(item IN LISTS val)
                            if(EXISTS "${item}")
                                if(IS_DIRECTORY "${item}")
                                    list(APPEND hints "${item}")
                                else()
                                    get_filename_component(item_dir "${item}" DIRECTORY)
                                    list(APPEND hints "${item_dir}")
                                endif()
                            endif()
                        endforeach()
                    endif()
                endforeach()
            endif()
        endforeach()

        _tickforge_locate_imported_license("${pkg}" "${hints}" ext_lic)
        list(APPEND entries "${pkg_id}|external CMake package (${pkg})|${ext_lic}")
    endforeach()

    # 3. Generate THIRD_PARTY_NOTICES.txt and stage individual license files in build dir.
    set(stage_dir "${PROJECT_BINARY_DIR}/collected_licenses")
    file(REMOVE_RECURSE "${stage_dir}")
    file(MAKE_DIRECTORY "${stage_dir}/licenses")

    set(notices
        "TickForge Third-Party Software Notices\n"
        "======================================\n\n"
        "This file is generated automatically by CMake from third_party/ and the\n"
        "transitive CMake target dependency graph of '${target}'.\n"
    )

    foreach(entry IN LISTS entries)
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 name)
        list(GET parts 1 origin)
        list(GET parts 2 lic_file)

        string(APPEND notices "\n----------------------------------------------------------------------\n")
        string(APPEND notices "Component: ${name}\nSource:    ${origin}\n")
        string(APPEND notices "----------------------------------------------------------------------\n\n")

        if(lic_file AND EXISTS "${lic_file}")
            file(READ "${lic_file}" lic_text)
            file(WRITE "${stage_dir}/licenses/${name}-LICENSE.txt" "${lic_text}")
            string(APPEND notices "${lic_text}\n")
        else()
            # Minimal containers without /usr/share/doc still record the linked package clearly.
            set(fallback_note "Linked package '${name}' (${origin}); see upstream package distribution for full license text.\n")
            file(WRITE "${stage_dir}/licenses/${name}-LICENSE.txt" "${fallback_note}")
            string(APPEND notices "${fallback_note}")
        endif()
    endforeach()

    file(WRITE "${stage_dir}/THIRD_PARTY_NOTICES.txt" "${notices}")
endfunction()
