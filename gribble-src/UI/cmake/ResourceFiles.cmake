set(FONTS
    NotoEmoji.ttf
    SerenitySans-Regular.ttf
)
list(TRANSFORM FONTS PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/fonts/")

set(16x16_ICONS
    ladybird.svg
    open-parent-directory.png
    page-bookmarks.svg
    page-certificate.svg
    page-crashes.svg
    page-downloads.svg
    page-extensions.svg
    page-history.svg
    page-info.svg
    page-licenses.svg
    page-newtab.svg
    page-settings.svg
    page-support.svg
)
set(32x32_ICONS
    filetype-folder.png
    filetype-unknown.png
)
set(48x48_ICONS
    app-browser.png
)
list(TRANSFORM 16x16_ICONS PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/icons/16x16/")
list(TRANSFORM 32x32_ICONS PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/icons/32x32/")
list(TRANSFORM 48x48_ICONS PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/icons/48x48/")

set(INTERNAL_RESOURCES
    ladybird.css
    utils.js
    WebCompat.json
)
list(TRANSFORM INTERNAL_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/")
if (NOTO_EMOJI_FONT)
    list(APPEND INTERNAL_RESOURCES "${NOTO_EMOJI_FONT}")
endif()

file(GLOB COMIC_CLANK_RESOURCES CONFIGURE_DEPENDS "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/comic-clank/*")

set(BUNDLED_USERSCRIPT_RESOURCES
    comic-clankify-everything.user.css
    COPYING-Comic-Clankify.txt
    github-repository-file-list.user.js
    youtube-windowed-fullscreen.user.js
)
list(TRANSFORM BUNDLED_USERSCRIPT_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/userscripts/")

set(LADYBIRD_BRAND_RESOURCES
    clanker-eye-gold.svg
    LICENSE.open-clank.txt
    OPEN-CLANK-ASSET-PROVENANCE.txt
)
list(TRANSFORM LADYBIRD_BRAND_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/icons/")
list(APPEND LADYBIRD_BRAND_RESOURCES
    "${LADYBIRD_SOURCE_DIR}/UI/Icons/gribble.png"
    "${LADYBIRD_SOURCE_DIR}/UI/Icons/gribble-aviators.png"
)

set(RADIAL_COMMAND_ICONS
    browser-action.svg
    external-link.svg
    folder.svg
    page-back.svg
    page-forward.svg
    page-refresh.svg
    stop-page.svg
    close-tab.svg
    tab-reopen-recently-closed.svg
    new-tab.svg
    new-background-tab.svg
    new-tab-link.svg
    new-background-tab-link.svg
    copy-hovered-link-url.svg
    download-hovered-link.svg
    save-hovered-link-as.svg
    open-hovered-link-in-new-window.svg
    open-hovered-link-in-private-window.svg
    page-rewind.svg
    page-fast-forward.svg
    tab-next.svg
    tab-previous.svg
    hibernate-background-tabs.svg
    site-toggle-userscripts.svg
    site-toggle-user-styles.svg
    page-view-source.svg
    page-find.svg
    page-reload-bypass-cache.svg
    page-report-issue.svg
    page-find-next.svg
    page-find-previous.svg
    edit-undo.svg
    edit-redo.svg
    edit-cut.svg
    edit-copy.svg
    edit-paste.svg
    edit-paste-plain-text.svg
    edit-select-all.svg
    page-zoom-in.svg
    page-zoom-out.svg
    page-zoom-reset.svg
    page-toggle-force-dark.svg
    site-toggle-content-blocker.svg
    page-toggle-bookmark.svg
    page-copy-url.svg
    tab-focus-address.svg
    tab-edit-address.svg
    tab-rename.svg
    tab-duplicate.svg
    tab-toggle-pin.svg
    tab-toggle-mute.svg
    tab-create-stack.svg
    stack-rename.svg
    stack-close.svg
    stack-open-foreground-tab.svg
    stack-open-background-tab.svg
    stack-copy-urls.svg
    stack-ungroup.svg
    stack-hibernate-background.svg
    open-settings.svg
    open-magic-box.svg
    open-color-scheme-chooser.svg
    open-contrast-chooser.svg
    open-motion-chooser.svg
    open-user-agent-chooser.svg
    open-navigator-mode-chooser.svg
    open-customizations.svg
    open-downloads.svg
    quick-download.svg
    open-about.svg
    toggle-menu-bar.svg
    open-history.svg
    toggle-bookmarks-bar.svg
    toggle-sidebar.svg
    toggle-vertical-tabs-expanded.svg
    show-bookmarks-bar.svg
    toggle-fullscreen.svg
    page-block-element.svg
    page-zap-element.svg
    page-translate.svg
    page-site-settings.svg
    page-take-screenshot.svg
    page-copy-link-to-highlight.svg
    page-show-original.svg
    open-blocking-settings.svg
    open-permissions-settings.svg
    open-language-settings.svg
    open-clear-browsing-data.svg
    open-bookmarks.svg
    add-bookmark.svg
    add-bookmark-all-tabs.svg
    open-file.svg
    open-task-manager.svg
    toggle-devtools.svg
    toggle-scripting.svg
    toggle-popup-blocking.svg
    toggle-line-box-borders.svg
    toggle-caret-hit-test-overlay.svg
    toggle-tab-performance-monitor.svg
    open-new-window.svg
    open-new-private-window.svg
    close-window.svg
    open-identity-settings.svg
    tab-close-other-tabs.svg
    tab-close-tabs-left.svg
    tab-close-tabs-right.svg
    tab-move-to-new-window.svg
    tab-tile-side-by-side.svg
    tab-tile-above-below.svg
    tab-remove-from-split.svg
    window-toggle-always-on-top.svg
    tab-toggle-keep-awake.svg
    tab-toggle-keep-site-awake.svg
    tab-move-to-parent-level.svg
    tab-move-to-top-level.svg
    stack-create-nested.svg
    stack-wrap-in-stack.svg
    stack-move-to-parent-level.svg
    stack-move-to-top-level.svg
    stack-move-to-new-window.svg
    stack-toggle-keep-awake.svg
    debug-dump-session-history.svg
    debug-dump-dom.svg
    debug-dump-layout.svg
    debug-dump-stacking-context.svg
    debug-dump-site-isolation.svg
    debug-dump-display-list.svg
    debug-dump-stylesheets.svg
    debug-dump-styles.svg
    debug-dump-css-errors.svg
    debug-dump-cookies.svg
    debug-dump-local-storage.svg
    debug-dump-session-storage.svg
    debug-dump-gc-graph.svg
    debug-report-leaked-documents.svg
    debug-collect-garbage.svg
    add-bookmark-folder.svg
    bookmark-delete.svg
    bookmark-delete-folder.svg
    bookmark-edit.svg
    bookmark-edit-folder.svg
    image-copy.svg
    image-open.svg
    image-save.svg
    image-search.svg
    language-download.svg
    media-enter-fullscreen.svg
    media-enter-picture-in-picture.svg
    media-exit-fullscreen.svg
    media-exit-picture-in-picture.svg
    media-hide-controls.svg
    media-loop.svg
    media-mute.svg
    media-open-audio.svg
    media-open-video.svg
    media-pause.svg
    media-play.svg
    media-show-controls.svg
    media-unmute.svg
    spelling-correct.svg
    spelling-disabled.svg
    spelling-ignore.svg
    spelling-learn.svg
    translate-quality.svg
)
list(TRANSFORM RADIAL_COMMAND_ICONS PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/icons/commands/")

set(CONTENT_BLOCKING_RESOURCES
    brave-catalog.json
    ublock-assets.json
    provenance.json
    brave-adblock-resources-LICENSE.txt
    ublock-origin-LICENSE.txt
    README.txt
    redirect-resources.json
    redirect-resources-provenance.json
    redirect-resources-README.txt
    redirect-resources-ublock-origin-LICENSE.txt
    scriptlet-resources.json
)
list(TRANSFORM CONTENT_BLOCKING_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/content-blocking/")

set(UI_CATALOGS
    "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/locales/zh-CN.json"
    "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/locales/hi.json"
)

set(ABOUT_PAGES
    localization.js
    about.html
    blocking.html
    bookmarks.html
    certificate.html
    browser-background.js
    background-controls.js
    website-background.js
    crashes.html
    devtools.html
    devtools.js
    devtools.css
    downloads.html
    extensions.html
    history.html
    identity.html
    identity.js
    licenses.html
    logomark-bright.svg
    logomark-dark.svg
    newtab.html
    customization.html
    customization.js
    customization.css
    customization-import.js
    settings.html
    support.html
    version.html
    version-logomark.js
    compact-layout.css
    webui.css
    welcome.css
    welcome.html
    welcome.js
)
list(TRANSFORM ABOUT_PAGES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/")

set(ABOUT_NEWTAB_EMOJI_ROOT_RESOURCES
    ATTRIBUTION.md
)
list(TRANSFORM ABOUT_NEWTAB_EMOJI_ROOT_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/emoji-assets/")

option(GRIBBLE_INCLUDE_NOTOMOJI_PACK "Include the optional local Notomoji runtime pack when available" ON)
set(NOTOMOJI_RUNTIME_PACK "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/emoji-assets/notomoji.pack")
if (GRIBBLE_INCLUDE_NOTOMOJI_PACK AND EXISTS "${NOTOMOJI_RUNTIME_PACK}")
    list(APPEND ABOUT_NEWTAB_EMOJI_ROOT_RESOURCES "${NOTOMOJI_RUNTIME_PACK}")
endif()

set(ABOUT_NEWTAB_EMOJI_STANDARD_RESOURCES
    emoji_u00a9.svg
    emoji_u1f197.svg
    emoji_u1f30b.svg
    emoji_u1f31f.svg
    emoji_u1f321.svg
    emoji_u1f32f.svg
    emoji_u1f337.svg
    emoji_u1f338.svg
    emoji_u1f33f.svg
    emoji_u1f347.svg
    emoji_u1f34e.svg
    emoji_u1f355.svg
    emoji_u1f359.svg
    emoji_u1f360.svg
    emoji_u1f367.svg
    emoji_u1f36f.svg
    emoji_u1f377.svg
    emoji_u1f381.svg
    emoji_u1f39e.svg
    emoji_u1f3a7.svg
    emoji_u1f3b0.svg
    emoji_u1f3b9.svg
    emoji_u1f3c9.svg
    emoji_u1f3d3.svg
    emoji_u1f3de.svg
    emoji_u1f40c.svg
    emoji_u1f41d.svg
    emoji_u1f429.svg
    emoji_u1f431.svg
    emoji_u1f436.svg
    emoji_u1f438.svg
    emoji_u1f44a.svg
    emoji_u1f44d.svg
    emoji_u1f463.svg
    emoji_u1f480.svg
    emoji_u1f495.svg
    emoji_u1f49c.svg
    emoji_u1f4aa.svg
    emoji_u1f4bf.svg
    emoji_u1f4e0.svg
    emoji_u1f4fa.svg
    emoji_u1f52c.svg
    emoji_u1f58d.svg
    emoji_u1f5e3.svg
    emoji_u1f600.svg
    emoji_u1f602.svg
    emoji_u1f604.svg
    emoji_u1f609.svg
    emoji_u1f60d.svg
    emoji_u1f60e.svg
    emoji_u1f615.svg
    emoji_u1f61c.svg
    emoji_u1f624.svg
    emoji_u1f62b.svg
    emoji_u1f631.svg
    emoji_u1f641.svg
    emoji_u1f64c.svg
    emoji_u1f680.svg
    emoji_u1f69c.svg
    emoji_u1f6d1.svg
    emoji_u1f6f8.svg
    emoji_u1f912.svg
    emoji_u1f921.svg
    emoji_u1f92a.svg
    emoji_u1f940.svg
    emoji_u1f94a.svg
    emoji_u1f952.svg
    emoji_u1f95b.svg
    emoji_u1f963.svg
    emoji_u1f96a.svg
    emoji_u1f973.svg
    emoji_u1f980.svg
    emoji_u1f98a.svg
    emoji_u1f98b.svg
    emoji_u1f9a0.svg
    emoji_u1f9c0.svg
    emoji_u1f9c7.svg
    emoji_u1f9e6.svg
    emoji_u1f9f5.svg
    emoji_u1fa75.svg
    emoji_u1fa82.svg
    emoji_u1fa95.svg
    emoji_u1faab.svg
    emoji_u1fab8.svg
    emoji_u1fad1.svg
    emoji_u1fad8.svg
    emoji_u1fae3.svg
    emoji_u231a.svg
    emoji_u260e.svg
    emoji_u263a.svg
    emoji_u264e.svg
    emoji_u2665.svg
    emoji_u26a0.svg
    emoji_u26d3.svg
    emoji_u270f.svg
    emoji_u2b50.svg
    LICENSE
    ATTRIBUTION.md
)
list(TRANSFORM ABOUT_NEWTAB_EMOJI_STANDARD_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/emoji-assets/standard/")

set(ABOUT_NEWTAB_EMOJI_KITCHEN_RESOURCES
    k_1f004_1f0cf.webp
    k_1f193_1f4ca.webp
    k_1f198_1f440.webp
    k_1f304_1f3ce_fe0f.webp
    k_1f30a_1f6b2.webp
    k_1f31a_1f337.webp
    k_1f31f_1f321_fe0f.webp
    k_1f31f_1f3a4.webp
    k_1f329_fe0f_1f947.webp
    k_1f32d_2764_fe0f_200d_1fa79.webp
    k_1f333_1f58d_fe0f.webp
    k_1f338_1f339.webp
    k_1f338_1f42f.webp
    k_1f33c_1f430.webp
    k_1f341_1fa70.webp
    k_1f347_1f628.webp
    k_1f34c_1f622.webp
    k_1f353_1f373.webp
    k_1f355_1f357.webp
    k_1f358_1f433.webp
    k_1f35e_1f3a7.webp
    k_1f363_1f4c9.webp
    k_1f368_1f642_200d_2194_fe0f.webp
    k_1f36e_1f636_200d_1f32b_fe0f.webp
    k_1f373_26ce.webp
    k_1f37d_fe0f_1f606.webp
    k_1f381_1fa70.webp
    k_1f388_1f4f0.webp
    k_1f39e_fe0f_1f4ab.webp
    k_1f3a2_1f925.webp
    k_1f3a8_1f451.webp
    k_1f3ae_1f92a.webp
    k_1f3b3_1f40d.webp
    k_1f3ba_1f42e.webp
    k_1f3c6_1f508.webp
    k_1f3cf_1f587_fe0f.webp
    k_1f3d5_fe0f_1f971.webp
    k_1f3e0_1f4e0.webp
    k_1f409_1f618.webp
    k_1f414_1f428.webp
    k_1f41f_1fada.webp
    k_1f42d_1f9a9.webp
    k_1f431_1f433.webp
    k_1f435_1f4a1.webp
    k_1f436_1f437.webp
    k_1f43c_1fab3.webp
    k_1f44d_1f451.webp
    k_1f44d_2604_fe0f.webp
    k_1f460_1f4a5.webp
    k_1f47d_1f497.webp
    k_1f48c_1f680.webp
    k_1f494_1f636.webp
    k_1f498_1fa75.webp
    k_1f49c_1f49d.webp
    k_1f49e_1f9c7.webp
    k_1f4aa_26f0_fe0f.webp
    k_1f4b8_1f9a0.webp
    k_1f4c9_1f9e6.webp
    k_1f4e3_1f6cd_fe0f.webp
    k_1f4f7_1f9f3.webp
    k_1f514_1f602.webp
    k_1f573_fe0f_1f916.webp
    k_1f5bc_fe0f_1f911.webp
    k_1f5f3_fe0f_1f916.webp
    k_1f600_1f601.webp
    k_1f602_1f603.webp
    k_1f603_1f94e.webp
    k_1f608_1fa84.webp
    k_1f60d_1f60e.webp
    k_1f60e_1f61f.webp
    k_1f613_1f9a8.webp
    k_1f619_1f633.webp
    k_1f61e_1fad7.webp
    k_1f624_1f9c4.webp
    k_1f62a_1f975.webp
    k_1f62f_1f97a.webp
    k_1f635_1f9e9.webp
    k_1f642_200d_2195_fe0f_2651.webp
    k_1f680_1f69a.webp
    k_1f682_1f974.webp
    k_1f6b2_1f96d.webp
    k_1f6f6_264b.webp
    k_1f913_1f98a.webp
    k_1f922_1fae0.webp
    k_1f92b_1f997.webp
    k_1f945_1fa75.webp
    k_1f952_1fae6.webp
    k_1f968_1faa4.webp
    k_1f976_1f9e9.webp
    k_1f98b_1f98c.webp
    k_1f98b_26d3_fe0f.webp
    k_1f9c7_1fa84.webp
    k_1f9ff_1fab3.webp
    k_1faab_263a_fe0f.webp
    k_1fae6_26c5.webp
    k_2b50_ae_fe0f.webp
)
list(TRANSFORM ABOUT_NEWTAB_EMOJI_KITCHEN_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/emoji-assets/kitchen/")

set(ABOUT_NEWTAB_EMOJI_TWEMOJI_RESOURCES
    1f197.svg
    1f30b.svg
    1f31f.svg
    1f321.svg
    1f32f.svg
    1f337.svg
    1f338.svg
    1f33f.svg
    1f347.svg
    1f34e.svg
    1f355.svg
    1f359.svg
    1f360.svg
    1f367.svg
    1f36f.svg
    1f377.svg
    1f381.svg
    1f39e.svg
    1f3a7.svg
    1f3b0.svg
    1f3b9.svg
    1f3c9.svg
    1f3d3.svg
    1f3de.svg
    1f40c.svg
    1f41d.svg
    1f429.svg
    1f431.svg
    1f436.svg
    1f438.svg
    1f44a.svg
    1f44d.svg
    1f463.svg
    1f480.svg
    1f495.svg
    1f49c.svg
    1f4aa.svg
    1f4bf.svg
    1f4e0.svg
    1f4fa.svg
    1f52c.svg
    1f58d.svg
    1f5e3.svg
    1f600.svg
    1f602.svg
    1f604.svg
    1f609.svg
    1f60d.svg
    1f60e.svg
    1f615.svg
    1f61c.svg
    1f624.svg
    1f62b.svg
    1f631.svg
    1f641.svg
    1f64c.svg
    1f680.svg
    1f69c.svg
    1f6d1.svg
    1f6f8.svg
    1f912.svg
    1f921.svg
    1f92a.svg
    1f940.svg
    1f94a.svg
    1f952.svg
    1f95b.svg
    1f963.svg
    1f96a.svg
    1f973.svg
    1f980.svg
    1f98a.svg
    1f98b.svg
    1f9a0.svg
    1f9c0.svg
    1f9c7.svg
    1f9e6.svg
    1f9f5.svg
    1fa75.svg
    1fa82.svg
    1fa95.svg
    1faab.svg
    1fab8.svg
    1fad1.svg
    1fad8.svg
    1fae3.svg
    231a.svg
    260e.svg
    263a.svg
    264e.svg
    2665.svg
    26a0.svg
    26d3.svg
    270f.svg
    2b50.svg
    a9.svg
    ATTRIBUTION.md
    LICENSE-GRAPHICS
)
list(TRANSFORM ABOUT_NEWTAB_EMOJI_TWEMOJI_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/emoji-assets/twemoji/")

set(ABOUT_NEWTAB_RESOURCES
    newtab.js
    newtab.css
    weather.js
    effects.js
    emoji-catalog.js
    LICENSE.open-clank
    PROVENANCE.md
)
list(TRANSFORM ABOUT_NEWTAB_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/")

set(ABOUT_NEWTAB_GRAPHICS_RESOURCES
    background-scale.js
    drift-sprites.js
    kene-pulse.js
    kene-tail-batch.js
    lcars-status-sweep.js
    matrix-glyphs.js
    starfield.js
    theme-defaults.js
)
list(TRANSFORM ABOUT_NEWTAB_GRAPHICS_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/newtab/graphics/")

set(ABOUT_SETTINGS_RESOURCES
    advanced.js
    key-icon.svg
    mouse-icon.svg
    palette-icon.svg
    appearance.js
    blocking.js
    blocking.css
    browsing-behavior.js
    content.js
    dialog-deep-link.js
    feedback.js
    force-dark.js
    gestures.js
    mouse.js
    mouse.css
    radial-preview.js
    languages.js
    network.js
    permissions.js
    privacy.js
    search.js
    services.js
    startup.js
    tabs.js
)
list(TRANSFORM ABOUT_SETTINGS_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/about-pages/settings/")

set(DARK_APPEARANCE_RESOURCES
    dark-sites.config
    detector-hints.config
    dynamic-theme-fixes.config
    inversion-fixes.config
    static-themes.config
    color-schemes.drconf
    LICENSE
    NOTICE.md
)
list(TRANSFORM DARK_APPEARANCE_RESOURCES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/dark-appearance/")

set(WEB_TEMPLATES
    directory.html
    error.html
)
list(TRANSFORM WEB_TEMPLATES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/templates/")

set(THEMES
    Default.ini
    Dark.ini
)
list(TRANSFORM THEMES PREPEND "${LADYBIRD_SOURCE_DIR}/Base/res/themes/")

# PDF.js viewer assets are optional for builds without the PDF.js distribution.
set(PDFJS_BUILD_FILES "")
set(PDFJS_WEB_BASE_FILES "")
set(PDFJS_WEB_IMAGE_FILES "")
set(PDFJS_WEB_WASM_FILES "")
set(PDFJS_WEB_LOCALE_JSON "")
set(PDFJS_WEB_LOCALE_EN_US "")
set(PDFJS_VIEWER_HTML "")
if (PDFJS_FOUND)
    file(GLOB PDFJS_BUILD_FILES "${PDFJS_DIR}/build/*.mjs")
    set(_pdfjs_ladybird_dir "${LADYBIRD_SOURCE_DIR}/Base/res/ladybird/pdfjs")
    set(PDFJS_WEB_BASE_FILES
        "${_pdfjs_ladybird_dir}/pdfjs-ladybird-storage.mjs"
        "${_pdfjs_ladybird_dir}/pdfjs-ladybird-transport.mjs"
        "${PDFJS_DIR}/web/viewer.mjs"
        "${PDFJS_DIR}/web/viewer.css"
    )
    file(GLOB PDFJS_WEB_IMAGE_FILES "${PDFJS_DIR}/web/images/*")
    file(GLOB PDFJS_WEB_WASM_FILES "${PDFJS_DIR}/web/wasm/*")
    set(PDFJS_WEB_LOCALE_JSON "${PDFJS_DIR}/web/locale/locale.json")
    set(PDFJS_WEB_LOCALE_EN_US "${PDFJS_DIR}/web/locale/en-US/viewer.ftl")
    set(PDFJS_VIEWER_HTML "${PDFJS_DIR}/web/viewer.html")
endif()

function(copy_resource_set subdir)
    cmake_parse_arguments(PARSE_ARGV 1 "COPY" "" "TARGET;DESTINATION" "RESOURCES")
    set(inputs ${COPY_RESOURCES})

    if (NOT inputs)
        return()
    endif()

    set(outputs "")
    foreach (input IN LISTS inputs)
        get_filename_component(input_name "${input}" NAME)
        list(APPEND outputs "${COPY_DESTINATION}/${subdir}/${input_name}")
    endforeach()

    add_custom_command(
        OUTPUT ${outputs}
        DEPENDS ${inputs}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${COPY_DESTINATION}/${subdir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${inputs}" "${COPY_DESTINATION}/${subdir}"
        COMMAND_EXPAND_LISTS
        VERBATIM
    )
    string(REPLACE "/" "_" subdir_underscores "${subdir}")
    set(target_name "copy_${subdir_underscores}_resources_to_build")
    while (TARGET ${target_name})
        set(target_name "${target_name}_")
    endwhile()
    add_custom_target(${target_name} DEPENDS ${outputs})
    # The application bundle is signed again whenever one of its resources changes.
    set_property(GLOBAL APPEND PROPERTY LADYBIRD_RESOURCE_OUTPUTS ${outputs})
    add_dependencies(ladybird_codegen_accumulator ${target_name})
    add_dependencies("${COPY_TARGET}_build_resource_files" ${target_name})
endfunction()

function(copy_resources_to_build base_directory bundle_target)
    add_custom_target("${bundle_target}_build_resource_files")

    copy_resource_set(fonts RESOURCES ${FONTS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(icons/16x16 RESOURCES ${16x16_ICONS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(icons/32x32 RESOURCES ${32x32_ICONS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(icons/48x48 RESOURCES ${48x48_ICONS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(themes RESOURCES ${THEMES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird RESOURCES ${INTERNAL_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/comic-clank RESOURCES ${COMIC_CLANK_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target})
    copy_resource_set(ladybird/userscripts RESOURCES ${BUNDLED_USERSCRIPT_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/icons RESOURCES ${LADYBIRD_BRAND_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )
    copy_resource_set(ladybird/icons/commands RESOURCES ${RADIAL_COMMAND_ICONS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/content-blocking RESOURCES ${CONTENT_BLOCKING_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )
    set_source_files_properties("${LADYBIRD_LICENSES_FILE}" PROPERTIES GENERATED TRUE)
    copy_resource_set(ladybird RESOURCES "${LADYBIRD_LICENSES_FILE}"
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )
    add_dependencies(${bundle_target} generate_licenses)

    copy_resource_set(ladybird/locales RESOURCES ${UI_CATALOGS}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages RESOURCES ${ABOUT_PAGES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/settings RESOURCES ${ABOUT_SETTINGS_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/dark-appearance RESOURCES ${DARK_APPEARANCE_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab RESOURCES ${ABOUT_NEWTAB_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab/graphics RESOURCES ${ABOUT_NEWTAB_GRAPHICS_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab/emoji-assets RESOURCES ${ABOUT_NEWTAB_EMOJI_ROOT_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab/emoji-assets/standard RESOURCES ${ABOUT_NEWTAB_EMOJI_STANDARD_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab/emoji-assets/kitchen RESOURCES ${ABOUT_NEWTAB_EMOJI_KITCHEN_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/about-pages/newtab/emoji-assets/twemoji RESOURCES ${ABOUT_NEWTAB_EMOJI_TWEMOJI_RESOURCES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    copy_resource_set(ladybird/templates RESOURCES ${WEB_TEMPLATES}
        DESTINATION ${base_directory} TARGET ${bundle_target}
    )

    if (PDFJS_BUILD_FILES)
        copy_resource_set(ladybird/pdfjs/build RESOURCES ${PDFJS_BUILD_FILES}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
        copy_resource_set(ladybird/pdfjs/web RESOURCES ${PDFJS_WEB_BASE_FILES} ${PDFJS_VIEWER_HTML}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
        copy_resource_set(ladybird/pdfjs/web/images RESOURCES ${PDFJS_WEB_IMAGE_FILES}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
        copy_resource_set(ladybird/pdfjs/web/wasm RESOURCES ${PDFJS_WEB_WASM_FILES}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
        copy_resource_set(ladybird/pdfjs/web/locale RESOURCES ${PDFJS_WEB_LOCALE_JSON}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
        copy_resource_set(ladybird/pdfjs/web/locale/en-US RESOURCES ${PDFJS_WEB_LOCALE_EN_US}
            DESTINATION ${base_directory} TARGET ${bundle_target}
        )
    endif()

    add_dependencies(${bundle_target} "${bundle_target}_build_resource_files")
endfunction()

function(install_ladybird_resources destination component)
    install(FILES ${FONTS} DESTINATION "${destination}/fonts" COMPONENT ${component})
    install(FILES ${16x16_ICONS} DESTINATION "${destination}/icons/16x16" COMPONENT ${component})
    install(FILES ${32x32_ICONS} DESTINATION "${destination}/icons/32x32" COMPONENT ${component})
    install(FILES ${48x48_ICONS} DESTINATION "${destination}/icons/48x48" COMPONENT ${component})
    install(FILES ${THEMES} DESTINATION "${destination}/themes" COMPONENT ${component})
    install(FILES ${INTERNAL_RESOURCES} "${LADYBIRD_LICENSES_FILE}" DESTINATION "${destination}/ladybird"
        COMPONENT ${component})
    install(FILES ${COMIC_CLANK_RESOURCES} DESTINATION "${destination}/ladybird/comic-clank" COMPONENT ${component})
    install(FILES ${BUNDLED_USERSCRIPT_RESOURCES} DESTINATION "${destination}/ladybird/userscripts" COMPONENT ${component})
    install(FILES ${LADYBIRD_BRAND_RESOURCES} DESTINATION "${destination}/ladybird/icons" COMPONENT ${component})
    install(FILES ${RADIAL_COMMAND_ICONS} DESTINATION "${destination}/ladybird/icons/commands" COMPONENT ${component})
    install(FILES ${CONTENT_BLOCKING_RESOURCES} DESTINATION "${destination}/ladybird/content-blocking" COMPONENT ${component})
    install(FILES ${UI_CATALOGS} DESTINATION "${destination}/ladybird/locales" COMPONENT ${component})
    install(FILES ${ABOUT_PAGES} DESTINATION "${destination}/ladybird/about-pages" COMPONENT ${component})
    install(FILES ${ABOUT_SETTINGS_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/settings" COMPONENT ${component})
    install(FILES ${DARK_APPEARANCE_RESOURCES} DESTINATION "${destination}/ladybird/dark-appearance" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_GRAPHICS_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab/graphics" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_EMOJI_ROOT_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab/emoji-assets" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_EMOJI_STANDARD_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab/emoji-assets/standard" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_EMOJI_KITCHEN_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab/emoji-assets/kitchen" COMPONENT ${component})
    install(FILES ${ABOUT_NEWTAB_EMOJI_TWEMOJI_RESOURCES} DESTINATION "${destination}/ladybird/about-pages/newtab/emoji-assets/twemoji" COMPONENT ${component})
    install(FILES ${WEB_TEMPLATES} DESTINATION "${destination}/ladybird/templates" COMPONENT ${component})
    if (PDFJS_BUILD_FILES)
        install(FILES ${PDFJS_BUILD_FILES} DESTINATION "${destination}/ladybird/pdfjs/build" COMPONENT ${component})
        install(FILES ${PDFJS_WEB_BASE_FILES} ${PDFJS_VIEWER_HTML} DESTINATION "${destination}/ladybird/pdfjs/web" COMPONENT ${component})
        install(FILES ${PDFJS_WEB_IMAGE_FILES} DESTINATION "${destination}/ladybird/pdfjs/web/images" COMPONENT ${component})
        install(FILES ${PDFJS_WEB_WASM_FILES} DESTINATION "${destination}/ladybird/pdfjs/web/wasm" COMPONENT ${component})
        install(FILES ${PDFJS_WEB_LOCALE_JSON} DESTINATION "${destination}/ladybird/pdfjs/web/locale" COMPONENT ${component})
        install(FILES ${PDFJS_WEB_LOCALE_EN_US} DESTINATION "${destination}/ladybird/pdfjs/web/locale/en-US" COMPONENT ${component})
    endif()
endfunction()
