/*
 * Copyright (c) 2025-2026, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/Platform.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <LibGfx/Point.h>
#include <LibGfx/Size.h>
#include <LibHTTP/Cache/DiskCacheSettings.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/AutoplayPolicy.h>
#include <LibWebCommon/Interaction/GestureConfiguration.h>
#include <LibWebCommon/Interaction/MouseConfiguration.h>
#include <LibWebCommon/Permissions/Permissions.h>
#include <LibWebCommon/WebView/BrowsingBehavior.h>
#include <LibWebCommon/WebView/BrowserUIPresentation.h>
#include <LibWebCommon/WebView/ContentBlockerPreferences.h>
#include <LibWebCommon/WebView/ContentBlockerSocialEmbedTags.h>
#include <LibWebView/Forward.h>
#include <LibWebView/Options.h>
#include <LibWebView/SearchEngine.h>

namespace WebView {

namespace FFI {
struct Settings;
}

enum class IsPrivate : u8;

struct WindowSettings {
    Optional<Gfx::IntPoint> position;
    Gfx::IntSize size { 1200, 900 };
    bool maximized { false };
};

enum class ShowBookmarksBar : u8 {
    Always,
    Never,
    OnHover,
    OnNewTabPage,
};

// Whether something follows the system's light or dark appearance, or always uses one of them.
enum class ThemePreference : u8 {
    System,
    Light,
    Dark,
};

struct NewTabBackground {
    String base_color;
    bool enabled { false };
    String pattern { "clanker-signal-weave"_string };
    String color;
    double intensity { 0.2 };
    double size { 1.8 };
    JsonObject controls;
};

enum class UpscalingAlgorithm : u8 {
    Off,
    Fsr1,
    Fsr1Rcas,
    NvidiaImageScaling,
    Fsr2,
    XeSS,
    Dlss,
    RtxVideo,
    MetalFxSpatial,
};

struct Appearance {
    bool show_all_tabs_button { true };
    bool show_sidebar_button { true };
    bool show_home_button { false };
    bool show_menu_bar { false };
#if defined(AK_OS_MACOS)
    bool always_show_scrollbars { false };
#else
    bool always_show_scrollbars { true };
#endif
    ShowBookmarksBar show_bookmarks_bar { ShowBookmarksBar::Never };
    bool bookmarks_bar_only_on_new_tab { false };
    ThemePreference interface_theme { ThemePreference::System };
    ThemePreference website_color_scheme { ThemePreference::System };
    ColorTheme color_theme { ColorTheme::OpenClank };
    bool reduced_emojis { true };
    BrowserUIDensity density { BrowserUIDensity::Regular };
    bool compact_tab_titles { false };
    // Missing follows the theme. An empty string is an explicit system font choice.
    Optional<String> browser_font_family;
    WEBVIEW_API Optional<String> effective_browser_font_family() const;
    Optional<u8> browser_font_size;
    u8 chrome_roundness { 50 };
    bool specify_edge_hardness { false };
    bool vsync { true };
    u32 fps_cap { 0 };
    // Detached views use a free-running clock at the timer's millisecond resolution.
    static constexpr u32 timer_fps = 1000;
    double timer_rate() const { return fps_cap ? fps_cap : timer_fps; }
    bool video_frame_generation { false };
    UpscalingAlgorithm video_upscaling { UpscalingAlgorithm::Off };
    UpscalingAlgorithm canvas_upscaling { UpscalingAlgorithm::Off };
    static constexpr u8 default_chrome_roundness = 25;
    u8 effective_chrome_roundness() const { return specify_edge_hardness ? chrome_roundness : default_chrome_roundness; }
#if defined(AK_OS_MACOS)
    static constexpr bool default_mac_window_controls = true;
#else
    static constexpr bool default_mac_window_controls = false;
#endif
    Optional<bool> mac_window_control_style;
    Optional<bool> mac_window_controls_on_left;
    bool low_motion { false };
    bool brand_band_below_tabs { false };
    bool show_status_bar { false };
    Optional<NewTabBackground> new_tab_background;
};

enum class CustomizationSiteKind : u8 {
    Userscripts,
    UserStyles,
};

struct CustomizationSiteSettings {
    HashTable<String> disabled_script_sites;
    HashTable<String> disabled_style_sites;
};

enum class HostSetting : u8 {
    Zoom,
    ForceDark,
};

struct ContentSettings {
    double default_zoom_level_factor { 1.0 };
    HashMap<String, double> zoom_per_host;

    bool enable_force_dark { false };
    HashMap<String, bool> force_dark_per_host;
    HashTable<String> background_only_per_host;
    JsonObject force_dark_options;

    // Per-host CSS selectors styled by the moon-menu Background/Invert element pickers.
    // mode 2 = Background (widget card fill), mode 3 = Invert (color invert).
    HashMap<String, Vector<String>> element_background_selectors_per_host;
    HashMap<String, Vector<String>> element_invert_selectors_per_host;
};

// Which tabs may share a WebContent process. Sharing one uses less memory, but a crash then takes all its tabs down.
enum class TabProcesses : u8 {
    PerTab,
    PerOrigin,
    PerSite,
    PerTabWithoutSiteIsolation,
};

enum class VerticalTabsPosition : u8 {
    Left,
    Right,
};

enum class TabBarPosition : u8 {
    Top,
    Bottom,
    Left,
    Right,
};

enum class TabCloseButtonPolicy : u8 {
    SelectedOrHover,
    Always,
};

enum class TabCloseButtonSide : u8 {
    Left,
    Right,
};

enum class CloseTabActivationPolicy : u8 {
    RightInTabOrder,
    RecentlyUsed,
    LeftInTabOrder,
};

enum class HorizontalTabAlignment : u8 {
    Left,
    Center,
    Right,
};

enum class TabOverflowMode : u8 {
    ShrinkThenScroll,
    FixedWidthScroll,
};

enum class NewTabPosition : u8 {
    AfterRelated,
    AfterActive,
    Last,
    StackRelated,
};

enum class DuplicateTabPosition : u8 {
    NextToOriginal,
    Last,
};

enum class LeafDoubleClickAction : u8 {
    Rename,
    Close,
    Ignore,
};

enum class TabStackPresentation : u8 {
    TwoLevel,
    Accordion,
    Compact,
};

enum class TabAudioPolicy : u8 {
    PlayAll,
    OnlyActive,
    PrioritizeActive,
};

enum class TabCycleOrder : u8 {
    TabOrder,
    RecentlyUsed,
};

enum class TabCyclerPresentation : u8 {
    List,
    Thumbnails,
    AlbumCover,
};

enum class TabLoadPolicy : u8 {
    OnOpen,
    OnFocus,
    AfterThreshold,
};

enum class TabLoadProgressMode : u8 {
    FaviconSpinner,
    ProgressBar,
    FaviconProgress,
    None,
};

enum class TabUnreadIndicatorStyle : u8 {
    Dot,
    Corner,
    Underline,
};

enum class HorizontalTabMinWidthPreset : u8 {
    Small,
    Medium,
    Large,
};

struct TabSettings {
    HorizontalTabMinWidthPreset horizontal_tab_min_width_preset { HorizontalTabMinWidthPreset::Small };
    // Canonical placement. The legacy vertical fields below are maintained as aliases for existing consumers.
    TabBarPosition tab_bar_position { TabBarPosition::Top };
    // Keep the navigation/address row above tabs by default; this option restores the older tabs-first layout.
    bool tabs_on_top { false };
    bool show_tab_close_button { true };
    bool reserve_tab_close_space { false };
    TabCloseButtonPolicy tab_close_button_policy { TabCloseButtonPolicy::SelectedOrHover };
    TabCloseButtonSide tab_close_button_side { TabCloseButtonSide::Right };
    TabOverflowMode tab_overflow_mode { TabOverflowMode::ShrinkThenScroll };
    u16 active_tab_minimum_width { 60 };
    bool limit_tab_width { false };
    u16 maximum_tab_width { 184 };
    bool hide_pinned_tab_titles { false };
    HorizontalTabAlignment horizontal_tab_alignment { HorizontalTabAlignment::Left };
    bool compact_tab_style { false };
    bool stacking_enabled { true };
    u16 stacking_drop_delay_ms { 450 };
    bool open_new_tabs_in_current_stack { true };
    bool activate_related_tab_on_close { true };
    CloseTabActivationPolicy close_tab_activation_policy { CloseTabActivationPolicy::RightInTabOrder };
    bool focus_page_on_new_tab { false };
    NewTabPosition new_tab_position { NewTabPosition::AfterRelated };
    DuplicateTabPosition duplicate_tab_position { DuplicateTabPosition::NextToOriginal };
    bool open_links_in_background { false };
    TabLoadPolicy tab_load_policy { TabLoadPolicy::OnOpen };
    u16 tab_load_threshold { 10 };
    bool keep_window_open_on_last_tab { true };
    bool confirm_close_tabs { true };
    u16 confirm_close_tab_threshold { 10 };
    LeafDoubleClickAction leaf_double_click_action { LeafDoubleClickAction::Rename };
    bool vertical_tabs_enabled { false };
    bool vertical_tabs_expanded { true };
    bool vertical_tabs_expand_on_hover { false };
    VerticalTabsPosition vertical_tabs_position { VerticalTabsPosition::Left };
    // With vertical tabs, the open sidebar also holds the navigation buttons, the address field and the toolbar's other
    // buttons, and there is no toolbar row. The sidebar is then always on the left.
    bool everything_in_sidebar { false };
    bool inline_address_editing { false };
    Optional<u16> vertical_tabs_expanded_width;

    // Display and interaction preferences for the stack-aware tab strip.
    bool remove_tab_spacing_maximized { false };
    bool align_next_close_button { true };
    bool auto_open_stack_editor { false };
    bool show_tab_preview_popup { true };
    bool show_tab_thumbnails { false };
    u16 tab_thumbnail_height { 32 };
    bool show_tab_memory_usage { false };
    bool dim_hibernated_tabs { true };
    bool detect_page_title_notifications { true };
    bool show_unread_indicators { true };
    TabUnreadIndicatorStyle unread_indicator_style { TabUnreadIndicatorStyle::Dot };
    u16 inactive_tab_days { 30 };
    TabLoadProgressMode load_progress_mode { TabLoadProgressMode::FaviconSpinner };
    TabCycleOrder cycle_order { TabCycleOrder::TabOrder };
    bool show_tab_cycler { true };
    TabCyclerPresentation cycler_presentation { TabCyclerPresentation::List };
    bool switch_tabs_by_scrolling { false };
    bool minimize_active_tab { false };
    bool tab_selection_enabled { true };
    bool include_active_tab_in_initial_selection { true };
    TabAudioPolicy audio_policy { TabAudioPolicy::PlayAll };

    bool suppresses_background_audio(bool active_tab_is_audible, bool active_tab_is_manually_muted) const
    {
        switch (audio_policy) {
        case TabAudioPolicy::PlayAll:
            return false;
        case TabAudioPolicy::OnlyActive:
            return true;
        case TabAudioPolicy::PrioritizeActive:
            return active_tab_is_audible && !active_tab_is_manually_muted;
        }
        VERIFY_NOT_REACHED();
    }

    // B05 consumes these fields; keeping them here makes the settings schema coherent across the split pane work.
    bool tiling_enabled { false };
    bool show_title_bar_on_each_tile { true };

    // Automatic hibernation of background tabs stays off until the user enables it. Balanced is 4 hours.
    static constexpr u32 default_automatic_hibernation_timeout_minutes = 240;
    static constexpr u32 minimum_automatic_hibernation_timeout_minutes = 1;
    static constexpr u32 maximum_automatic_hibernation_timeout_minutes = 7 * 24 * 60;
    TabStackPresentation stack_presentation { TabStackPresentation::TwoLevel };
    bool automatic_hibernation_enabled { false };
    bool open_settings_in_new_window { false };
    u32 automatic_hibernation_timeout_minutes { default_automatic_hibernation_timeout_minutes };
    // Exact canonical HTTP(S) hostnames protected from automatic and manual hibernation.
    // These are user preferences, not browsing history, and are never modified by private windows.
    OrderedHashTable<String> hibernation_site_exclusions;

    Optional<u16> extension_side_panel_width;
    // A tab that was hidden for this many minutes is discarded, unless it does something the user would notice. Zero
    // means that tabs are kept however long they are hidden.
    u32 discard_hidden_tabs_after_minutes { 120 };
    TabProcesses tab_processes { TabProcesses::PerOrigin };
    // A WebContent process is launched ahead of time, so the next new tab opens faster. The waiting process uses memory.
    bool keep_spare_web_content_process { false };
};

enum class StartupMode : u8 {
    LastSession,
    Homepage,
    StartPage,
    SpecificPages,
};

enum class NewTabPageMode : u8 {
    Dashboard,
    Homepage,
    Blank,
    Specific,
};

struct StartupSettings {
    // Full session restore is the default so every tab returns on restart; an explicit saved choice still wins.
    StartupMode mode { StartupMode::LastSession };
    URL::URL homepage_url;
    URL::URL start_page_url;
    Vector<URL::URL> startup_urls;
    bool lazy_restore_tabs { true };
    NewTabPageMode new_tab_page_mode { NewTabPageMode::Dashboard };
    URL::URL specific_new_tab_page_url;
};

enum class LocalSearchScope : u8 {
    Bookmarks,
    History,
    Tabs,
};

struct ResolvedLocalSearchQuery {
    LocalSearchScope scope { LocalSearchScope::Bookmarks };
    String query;
};

struct LocalSearchShortcutSettings {
    bool enabled { true };
    String nickname {};
};

struct SearchEngineSettings {
    // `engine` remains as a resolved compatibility value for existing URL parsing and autocomplete callers.
    Optional<SearchEngine> engine;
    bool suggestions { false };
    Optional<String> private_engine_id {};
    Optional<String> last_selected_engine_id {};
    Optional<String> image_engine_id {};
    bool address_search_enabled { true };
    bool address_suggestions_enabled { false };
    bool direct_site_suggestions_enabled { true };
    bool search_field_suggestions_enabled { false };
    bool search_suggestions_require_nickname { false };
    bool search_field_enabled { false };
    bool search_field_is_button { false };
    bool show_engine_nickname { true };
    bool always_search_in_new_tab { false };
    bool show_engine_icon { true };
    bool search_field_on_dashboard { true };
    bool keep_last_selected_engine { true };
    bool retain_typed_search_text { false };
    bool search_selection_in_background { false };
    LocalSearchShortcutSettings bookmarks_shortcut { .enabled = true };
    LocalSearchShortcutSettings history_shortcut { .enabled = true };
    LocalSearchShortcutSettings tabs_shortcut { .enabled = true };
};

template<typename Policy, Policy default_policy>
struct SiteSetting {
    Policy policy { default_policy };
    OrderedHashMap<String, Policy> site_filters;
};

using AutoplaySiteSetting = SiteSetting<Web::HTML::AutoplayPolicy, Web::HTML::AutoplayPolicy::BlockAudio>;

enum class PermissionPolicy : u8 {
    Ask,
    Block,
};

enum class GlobalPrivacyControl {
    No,
    Yes,
};

enum class CrashReportSending {
    AskMe,
    NeverSend,
};

WEBVIEW_API CrashReportSending crash_report_sending_from_string(StringView);
WEBVIEW_API StringView crash_report_sending_to_string(CrashReportSending);

struct ContentBlockerPreferences {
    bool enable_my_filters { true };
    bool use_cosmetic_filters { true };
    bool ignore_generic_cosmetic_filters { false };
    bool block_remote_fonts { false };
    bool block_csp_reports { false };
    bool disable_prefetching { false };
    bool block_scripting { false };

    bool operator==(ContentBlockerPreferences const&) const = default;
};

struct ContentBlockerList {
    String identifier;
    String name;
    Optional<URL::URL> url;
    bool enabled { true };
    bool built_in { false };
    bool language_specific { false };
    String description {};
    Vector<String> catalog_sources {};
    Vector<URL::URL> mirrors {};
    bool recommended_by_upstream { false };
};

// Local list names are persisted metadata and may also arrive through internal
// WebUI messages. Keep them within a conventional filename-component bound.
inline constexpr size_t maximum_content_blocker_list_name_size = 255;

class ContentBlockingCatalog;

enum class ConfigVariableID : u8 {
    ShowWebContentProcessIDInTabTitle,
    ShowAdvancedDebugMenu,
    ShowTabPerformanceMonitor,
    ShowFeedbackButton,
    UseClientSideWindowDecorations,
    VerticalTabsHoverExpandDelay,
    VerticalTabsHoverExpandAnimationDuration,
    MaximumDiskCacheSize,
    MaximumConnectionsPerDownload,
    SplitDownloadsWithoutValidators,
    RestartStalledConnections,
    DisableHighDynamicRangeSurfaces,
    AllowUnsignedExtensions,
    OfferToTrustSelfSignedCertificates,
    OfferToTrustInvalidCertificates,
#if defined(AK_OS_MACOS)
    IgnorePointerInBackgroundWindows,
#endif
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    UpdateCheckInterval,
#endif

    Count,
};

struct ConfigVariableDefinition {
    ConfigVariableID id;
    StringView name;
    StringView title;
    StringView description;
    JsonValue default_value;
    Optional<JsonValue::Type> array_element_type;
    // This variable has no effect and cannot be changed in Settings while its dependency is off.
    Optional<ConfigVariableID> depends_on {};
};

WEBVIEW_API ReadonlySpan<ConfigVariableDefinition> config_variable_definitions();
WEBVIEW_API ConfigVariableDefinition const& config_variable_definition(ConfigVariableID);
WEBVIEW_API Optional<ConfigVariableID> config_variable_id_from_name(StringView);

class WEBVIEW_API SettingsObserver {
public:
    explicit SettingsObserver();
    explicit SettingsObserver(Settings&);
    virtual ~SettingsObserver();

    virtual void new_tab_page_url_changed() { }
    virtual void restore_previous_session_changed() { }
    virtual void languages_changed() { }
    virtual void appearance_changed() { }
    virtual void content_settings_changed() { }
    virtual void tab_settings_changed() { }
    virtual void gesture_settings_changed() { }
    virtual void mouse_settings_changed() { }
    virtual void browsing_behavior_changed() { }
    virtual void search_engine_settings_changed() { }
    virtual void autoplay_settings_changed() { }
    virtual void permission_settings_changed(Web::Permissions::PermissionName) { }
    virtual void global_privacy_control_changed() { }
    virtual void crash_report_sending_changed() { }
    virtual void dns_settings_changed() { }
    virtual void config_variable_changed(ConfigVariableID) { }
    virtual void background_networking_settings_changed() { }
    virtual void content_blocker_settings_changed() { }
    virtual void customization_site_settings_changed() { }
    virtual void save_failure_changed() { }

private:
    WeakPtr<Settings> m_settings;
};

// What the settings hold, which a Settings can start over from.
struct WEBVIEW_API SettingsData {
    bool m_first_run_complete { false };

    WindowSettings m_window_settings;

    URL::URL m_new_tab_page_url;
    bool m_restore_previous_session { true };
    StartupSettings m_startup_settings;
    JsonObject m_startup_extension_fields;
    Vector<String> m_languages;
    bool m_translation_prefers_higher_quality { false };

    Appearance m_appearance;
    JsonObject m_appearance_extension_fields;
    ContentSettings m_content_settings;
    TabSettings m_tab_settings;
    JsonObject m_tab_settings_extension_fields;
    Web::Interaction::GestureConfiguration m_gesture_settings { Web::Interaction::default_gesture_configuration() };
    Web::Interaction::MouseConfiguration m_mouse_settings { Web::Interaction::default_mouse_configuration() };
    CustomizationSiteSettings m_customization_site_settings;
    JsonObject m_customization_site_extension_fields;
    BrowsingBehavior m_browsing_behavior;

    SearchEngineSettings m_search_engine_settings;
    HashTable<String> m_removed_builtin_search_engine_ids;
    Vector<SearchEngine> m_builtin_search_engine_overrides;
    Vector<SearchEngine> m_custom_search_engines;

    AutoplaySiteSetting m_autoplay;
    HashMap<Web::Permissions::PermissionName, PermissionPolicy> m_permission_policies;

    GlobalPrivacyControl m_global_privacy_control { GlobalPrivacyControl::No };
    CrashReportSending m_crash_report_sending { CrashReportSending::AskMe };

    bool m_background_networking_enabled { true };
    bool m_filter_list_updates_enabled { true };
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    bool m_update_checks_enabled { false };
#endif
    bool m_content_blocker_enabled { true };
    ContentBlockerPreferences m_content_blocker_preferences;
    u8 m_content_blocker_social_embed_tag_mask { 0 };
    HashTable<String> m_content_blocker_disabled_sites;
    Vector<ContentBlockerList> m_content_blocker_lists;
    String m_custom_content_blocker_filters;
    String m_dynamic_content_blocking_rules;

    DNSSettings m_dns_settings { SystemDNS() };
    bool m_dns_settings_are_automatic { false };
    Vector<String> m_dns_exceptions;

    Array<JsonValue, static_cast<size_t>(ConfigVariableID::Count)> m_config_variables {};
};

class WEBVIEW_API Settings
    : public Weakable<Settings>
    , private SettingsData {
public:
    AK_ALLOC_WITH_KMALLOC;

    // The platform's languages stand in for the user's list until the settings file carries one.
    static Settings create(ByteString settings_path, Vector<String> platform_languages = {});

    // Settings that live in another process, and are never read from or written to a file here.
    static Settings create_from_json(JsonValue const&);
    static Settings create_from_json(StringView);

    struct ChangesForHub {
        u64 id { 0 };
        ByteString json;
    };
    ByteString serialized() const;
    Optional<ChangesForHub> take_changes_for_hub();
    void apply_changes(StringView);
    void follow_hub(StringView, u64 last_applied_change_id);
    enum class PersistChange {
        No,
        Yes,
    };
    void replace_with_json(JsonValue const&, PersistChange);

    // Called with the settings as they are, whenever they have changed.
    Function<void()> on_persist;
    // Called with each change to the force-dark choices of private windows, which are never persisted: the host, and
    // its choice, or none once reset.
    Function<void(String const& host, Optional<bool> enabled)> on_private_force_dark_change;
    Function<void()> on_private_host_settings_forgotten;

    JsonValue serialize_json() const;

    // What turns one set of serialized settings into another, by top-level key. A key that is gone has the value null.
    static JsonObject changes_between(JsonObject const& from, JsonObject const& to);
    static void apply_changes(JsonObject& settings, JsonObject const& changes);

    bool first_run_complete() const { return m_first_run_complete; }

    bool last_save_failed() const { return m_last_save_failed; }
    ErrorOr<void> complete_first_run();

    static WindowSettings parse_window_settings(JsonValue const&);
    ByteString last_open_directory(IsPrivate) const;
    void set_last_open_directory(StringView, IsPrivate);

    WindowSettings const& window_settings() const { return m_window_settings; }
    void set_window_settings(WindowSettings);

    // Compatibility accessor: returns the effective URL selected by StartupSettings::new_tab_page_mode.
    static URL::URL const& default_new_tab_page_url();
    URL::URL const& new_tab_page_url() const { return m_new_tab_page_url; }
    NewTabPageMode new_tab_page_mode() const { return m_startup_settings.new_tab_page_mode; }
    void set_new_tab_page_url(URL::URL);
    bool is_builtin_new_tab_page(URL::URL const&) const;

    // Read only at launch, so a change applies at the next launch.
    bool restore_previous_session() const { return m_restore_previous_session; }
    void set_restore_previous_session(bool);

    static StartupSettings parse_startup_settings(JsonValue const&, StartupSettings fallback);
    StartupSettings const& startup_settings() const { return m_startup_settings; }
    void set_startup_settings(StartupSettings);

    static Vector<String> parse_json_languages(JsonValue const&);
    Vector<String> const& languages() const { return m_languages; }
    void set_languages(Vector<String>);

    // Whether pages are translated with the platform's higher-quality models, rather than its faster ones.
    bool translation_prefers_higher_quality() const { return m_translation_prefers_higher_quality; }
    void set_translation_prefers_higher_quality(bool);

    static Appearance parse_appearance(JsonValue const&);
    Appearance const& appearance() const { return m_appearance; }
    void set_appearance(Appearance);

    static ContentSettings parse_content_settings(JsonValue const&);
    ContentSettings const& content_settings() const { return m_content_settings; }
    void set_content_settings(ContentSettings);
    ErrorOr<void> set_force_dark_options(JsonObject const&);

    bool force_dark_for_host(StringView host) const;
    void set_force_dark_for_host(String const& host, bool enabled);
    void toggle_site_element_style(StringView host, u8 mode, String const& selector);
    void reset_site_element_styles(StringView host);
    String site_element_styles_css(StringView host) const;

    // Private windows start from the profile's choices, and keep their own in memory only, for as long as the private
    // session lasts.
    bool force_dark_for_host(StringView host, IsPrivate) const;
    void set_force_dark_for_host(String const& host, bool enabled, IsPrivate, bool background_only = false);
    bool background_only_for_host(StringView host, IsPrivate) const;
    HashTable<String> background_only_hosts(IsPrivate) const;
    HashMap<String, bool> force_dark_per_host(IsPrivate) const;
    bool has_private_force_dark_for_host(StringView host) const { return m_private_force_dark_per_host.contains(host); }
    void reset_private_force_dark_for_host(StringView host);
    void reset_force_dark_for_host(String const& host, IsPrivate is_private);
    double zoom_for_host(StringView host, IsPrivate) const;
    void set_zoom_for_host(String const& host, double zoom_level, IsPrivate);
    // Runs as the private session ends, so no private view is left to tell.
    void forget_private_host_settings();

    double zoom_for_host(StringView host) const;
    void set_zoom_for_host(String const& host, double zoom_level);

    // Omitting the host resets every override for this setting.
    void reset_host_setting(HostSetting, Optional<StringView> host = {});

    static TabSettings parse_tab_settings(JsonValue const&, TabSettings fallback = {});
    TabSettings const& tab_settings() const { return m_tab_settings; }
    void set_tab_settings(TabSettings);
    bool is_hibernation_site_excluded(URL::URL const&) const;
    ErrorOr<void> set_hibernation_site_excluded(URL::URL const&, bool excluded);

    Web::Interaction::GestureConfiguration const& gesture_settings() const { return m_gesture_settings; }
    ErrorOr<void> set_gesture_settings(Web::Interaction::GestureConfiguration);

    Web::Interaction::MouseConfiguration const& mouse_settings() const { return m_mouse_settings; }
    ErrorOr<void> set_mouse_settings(Web::Interaction::MouseConfiguration);

    static constexpr size_t maximum_customization_site_gates = 256;
    static constexpr size_t maximum_customization_site_host_bytes = 128;
    bool customization_site_enabled_for_host(CustomizationSiteKind, StringView canonical_host) const;
    bool customization_site_has_disabled_hosts(CustomizationSiteKind) const;
    HashTable<String> const& customization_site_disabled_hosts(CustomizationSiteKind) const;
    ErrorOr<void> set_customization_site_enabled_for_site(IsPrivate, CustomizationSiteKind, URL::URL const&, bool enabled);

    static BrowsingBehavior parse_browsing_behavior(JsonValue const&);
    BrowsingBehavior browsing_behavior() const;
    void set_browsing_behavior(BrowsingBehavior);

    SearchEngineSettings const& search_engine_settings() const { return m_search_engine_settings; }
    void set_search_engine_settings(SearchEngineSettings);
    Optional<SearchEngine> find_search_engine_by_name(StringView name) const;
    Optional<SearchEngine> find_search_engine_by_id(StringView id) const;
    Optional<SearchEngine> find_enabled_search_engine_by_id(StringView id) const;
    Vector<SearchEngine> available_search_engines() const;
    ErrorOr<void> update_builtin_search_engine(SearchEngine);
    ErrorOr<void> set_builtin_search_engine_enabled(StringView id, bool enabled);
    ErrorOr<void> remove_builtin_search_engine(StringView id);
    Optional<SearchEngine> search_engine_for(IsPrivate) const;
    Optional<ResolvedSearchQuery> resolve_search_query(IsPrivate, StringView query) const;
    Optional<ResolvedLocalSearchQuery> resolve_local_search_query(StringView query) const;
    void remember_search_engine_use(SearchEngine const&);
    Optional<SearchEngine> image_search_engine() const;

    static Optional<SearchEngine> parse_custom_search_engine(JsonValue const&);
    ReadonlySpan<SearchEngine> custom_search_engines() const { return m_custom_search_engines; }
    ErrorOr<void> add_custom_search_engine(SearchEngine);
    ErrorOr<void> update_custom_search_engine(SearchEngine);
    ErrorOr<void> move_custom_search_engine(StringView id, i32 offset);
    ErrorOr<void> remove_custom_search_engine(StringView id);
    void reset_search_engines();
    ErrorOr<ByteString> reset_search_engines_with_profile_backup();

    AutoplaySiteSetting const& autoplay_settings() const { return m_autoplay; }
    void set_autoplay_policy(Web::HTML::AutoplayPolicy);
    void add_autoplay_site_filter(String const&, Web::HTML::AutoplayPolicy);
    void remove_autoplay_site_filter(String const&);
    void remove_all_autoplay_site_filters();

    PermissionPolicy permission_policy(Web::Permissions::PermissionName) const;
    void set_permission_policy(Web::Permissions::PermissionName, PermissionPolicy);

    HTTP::DiskCacheSettings disk_cache_settings() const;

    GlobalPrivacyControl global_privacy_control() const { return m_global_privacy_control; }
    void set_global_privacy_control(GlobalPrivacyControl);

    CrashReportSending crash_report_sending() const { return m_crash_report_sending; }
    void set_crash_report_sending(CrashReportSending);

    bool background_networking_enabled() const { return m_background_networking_enabled; }
    void set_background_networking_enabled(bool);
    bool filter_list_updates_enabled() const { return m_filter_list_updates_enabled; }
    bool automatic_filter_list_updates_allowed() const { return m_background_networking_enabled && m_filter_list_updates_enabled; }
    void set_filter_list_updates_enabled(bool);
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    bool update_checks_enabled() const { return m_update_checks_enabled; }
    bool automatic_update_checks_allowed() const { return m_background_networking_enabled && m_update_checks_enabled; }
    void set_update_checks_enabled(bool);
#endif

    bool content_blocker_enabled() const { return m_content_blocker_enabled; }
    void set_content_blocker_enabled(bool);
    ContentBlockerPreferences const& content_blocker_preferences() const { return m_content_blocker_preferences; }
    ErrorOr<void> set_content_blocker_preferences(JsonObject const&);
    u8 content_blocker_request_protections() const;
    u8 content_blocker_social_embed_tag_mask() const { return m_content_blocker_social_embed_tag_mask; }
    bool content_blocker_social_embed_tag_enabled(ContentBlockerSocialEmbedTag) const;
    void set_content_blocker_social_embed_tag_enabled(ContentBlockerSocialEmbedTag, bool);

    HashTable<String> const& content_blocker_disabled_sites() const { return m_content_blocker_disabled_sites; }
    bool content_blocker_enabled_for_site(StringView) const;
    ErrorOr<void> set_content_blocker_enabled_for_site(StringView, bool enabled);

    Vector<ContentBlockerList> const& content_blocker_lists() const { return m_content_blocker_lists; }
    // Merge data-only catalog entries before reading saved enabled states. Existing identifiers remain stable.
    void merge_content_blocking_catalog(ContentBlockingCatalog const&);
    Optional<ContentBlockerList const&> content_blocker_list(StringView identifier) const;
    String generate_content_blocker_list_identifier() const;
    ErrorOr<void> add_content_blocker_list_checked(String identifier, String name, Optional<URL::URL> = {});
    String add_content_blocker_list(String name, Optional<URL::URL> = {});
    void set_content_blocker_list_enabled(StringView identifier, bool);
    bool remove_content_blocker_list(StringView identifier);
    String const& custom_content_blocker_filters() const { return m_custom_content_blocker_filters; }
    void set_custom_content_blocker_filters(String);
    String const& dynamic_content_blocking_rules() const { return m_dynamic_content_blocking_rules; }
    ErrorOr<void> set_dynamic_content_blocking_rules(String);

    static DNSSettings parse_dns_settings(JsonValue const&);
    DNSSettings const& dns_settings() const { return m_dns_settings; }
    // is_automatic: the settings page shows the server under the "Auto" type, which found or was given its transport.
    void set_dns_settings(DNSSettings const&, bool override_by_command_line = false, bool is_automatic = false);
    void set_dns_settings_of_command_line(DNSSettings const& settings) { set_dns_settings(settings, true); }
    bool dns_settings_are_automatic() const { return m_dns_settings_are_automatic; }

    // Domains whose names are looked up with the system resolver instead of a custom DNS server.
    static Vector<String> parse_dns_exceptions(JsonValue const&);
    Vector<String> const& dns_exceptions() const { return m_dns_exceptions; }
    void set_dns_exceptions(Vector<String>);

    JsonValue const& config_variable(ConfigVariableID) const;
    bool config_variable_as_bool(ConfigVariableID) const;
    void set_config_variable(ConfigVariableID, JsonValue);
    void set_config_variable(StringView name, JsonValue const&);

    template<Integral T>
    T config_variable_as_integer(ConfigVariableID id) const
    {
        auto const& variable = config_variable_definition(id);
        VERIFY(variable.default_value.is_number());

        auto value = config_variable(id).get_integer<T>();
        return value.value_or_lazy_evaluated([&] { return variable.default_value.get_integer<T>().value(); });
    }

    void add_observer(Badge<SettingsObserver>, SettingsObserver&);
    void remove_observer(Badge<SettingsObserver>, SettingsObserver&);

private:
    friend class SettingsTestAccess;

    explicit Settings(ByteString settings_path);

    Vector<SearchEngine> effective_builtin_search_engines() const;
    Optional<SearchEngine> first_enabled_builtin_search_engine() const;
    ErrorOr<void> set_hibernation_site_excluded_impl(URL::URL const&, bool excluded, Function<ErrorOr<void>()> before_replace);

    void reset_to_defaults();
    void load_from_json(JsonValue const&);

    struct WEBVIEW_API Transport {
        AK_ALLOC_WITH_KMALLOC;

        explicit Transport(FFI::Settings* settings)
            : settings(settings) { }
        ~Transport();
        FFI::Settings* settings;
    };
    void start_transport();
    void notify_persisted(JsonValue const&);
    void persist_settings();
    ErrorOr<void> write_settings_file(JsonValue const&);

    ByteString m_settings_path;
    ByteString m_last_open_directory;
    ByteString m_private_last_open_directory;
    OwnPtr<Transport> m_transport;
    bool m_last_save_failed { false };
    bool m_dns_override_by_command_line { false };

    HashMap<String, bool> m_private_force_dark_per_host;
    HashTable<String> m_private_background_only_per_host;
    HashMap<String, double> m_private_zoom_per_host;

    Vector<SettingsObserver&> m_observers;
};

}
