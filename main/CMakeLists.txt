# The shared AXP2101 setup is compiled straight from shared/axp2101 (no copy).
set(AXP2101_DIR "${CMAKE_CURRENT_LIST_DIR}/../shared/axp2101")

# 0.4.0: the encrypted link is compiled straight from shared/vlink, unmodified (checked against its MANIFEST below).
set(VLINK_DIR "${CMAKE_CURRENT_LIST_DIR}/../shared/vlink")
foreach(vl_file vlink.h vlink.c vlink_crypto.h vlink_crypto.c vlink_internal.h)
    file(SHA256 "${VLINK_DIR}/${vl_file}" vl_hash)
    file(STRINGS "${VLINK_DIR}/MANIFEST.sha256" vl_line REGEX "^${vl_hash}  ${vl_file}$")
    if(NOT vl_line)
        message(FATAL_ERROR "shared/vlink/${vl_file} does not match shared/vlink/MANIFEST.sha256: vendor it unmodified")
    endif()
endforeach()
# wifi/ and net/ are vendored unmodified from Ultron's firmware (each folder has its SHA256SUMS).
foreach(vendored wifi net)
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/${vendored}/SHA256SUMS" sums)
    foreach(sum_line ${sums})
        string(REGEX MATCH "^([0-9a-f]+)  (.+)$" matched "${sum_line}")
        file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/${vendored}/${CMAKE_MATCH_2}" have_hash)
        if(NOT have_hash STREQUAL CMAKE_MATCH_1)
            message(FATAL_ERROR "main/${vendored}/${CMAKE_MATCH_2} does not match its SHA256SUMS: vendor it unmodified")
        endif()
    endforeach()
endforeach()

idf_component_register(
    SRCS main.c capture.c console.c link.c store.c deck.c card_image.c rtc_pcf85063.c pmu_read.c
         watch_decode.c watch_clip.c watch_proto.c watch_cards.c watch_sound.c sun_img.c watch_sun.c bigsun_img.c
         watch_glance.c watch_layout.c watch_faces.c watch_nav.c nav_ui.c
         watch_net.c watch_netpolicy.c watch_wifiline.c wifi_setup.c
         ask.c watch_ask.c watch_audio.c
         wifi/familiar_wifirec.c wifi/familiar_wifiline.c wifi/familiar_wlink.c wifi/familiar_prefs.c
         net/familiar_mdns.c
         "${VLINK_DIR}/vlink.c" "${VLINK_DIR}/vlink_crypto.c"
         "${AXP2101_DIR}/axp2101_cfg.c"
    INCLUDE_DIRS . wifi net "${VLINK_DIR}" "${AXP2101_DIR}")

idf_build_get_property(build_components BUILD_COMPONENTS)
if("lvgl__lvgl" IN_LIST build_components)
    idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
    if(TARGET ${LVGL_LIB})
        target_compile_options(${LVGL_LIB} PRIVATE -DLV_LVGL_H_INCLUDE_SIMPLE -Wno-error=attributes -Wno-error=cpp)
    endif()
endif()
