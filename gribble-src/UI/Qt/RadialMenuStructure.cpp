/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Assertions.h>
#include <UI/Qt/RadialMenuStructure.h>

namespace Ladybird {

static constexpr RadialHomeDescriptor homes[] {
    { RadialHome::Navigation, "Navigation"sv, "page-refresh"sv },
    { RadialHome::Context, "Context"sv, "browser-action"sv },
    { RadialHome::Page, "Page"sv, "page-view-source"sv },
    { RadialHome::TabsAndStacks, "Tabs & stacks"sv, "new-tab"sv },
    { RadialHome::SiteControls, "Site controls"sv, "page-toggle-force-dark"sv },
    { RadialHome::Tools, "Tools"sv, "open-settings"sv },
    { RadialHome::Shortcuts, "Shortcuts"sv, "folder"sv },
};

size_t radial_home_count() { return sizeof(homes) / sizeof(homes[0]); }

RadialHomeDescriptor const& radial_home_descriptor(size_t index)
{
    VERIFY(index < radial_home_count());
    return homes[index];
}

RadialHomeDescriptor const& radial_home_descriptor(RadialHome home)
{
    for (auto const& descriptor : homes) {
        if (descriptor.id == home)
            return descriptor;
    }
    VERIFY_NOT_REACHED();
}

RadialHome radial_home_for_native_action(ActionID id)
{
    switch (id) {
    case ActionID::NavigateBack:
    case ActionID::NavigateForward:
    case ActionID::Reload:
    case ActionID::ReloadBypassingCache:
        return RadialHome::Navigation;

    case ActionID::Undo:
    case ActionID::Redo:
    case ActionID::CopySelection:
    case ActionID::CopyAllLinksFromSelection:
    case ActionID::CopyAllMediaURLsFromSelection:
    case ActionID::OpenAllLinksFromSelection:
    case ActionID::DownloadAllFilesFromSelection:
    case ActionID::DownloadAllMediaFromSelection:
    case ActionID::CutSelection:
    case ActionID::Paste:
    case ActionID::PasteAndMatchStyle:
    case ActionID::SelectAll:
    case ActionID::LookUpSelectedText:
    case ActionID::SearchSelectedText:
    case ActionID::SearchImage:
    case ActionID::CopyLinkToHighlight:
    case ActionID::SpellingGuess:
    case ActionID::NoSpellingGuesses:
    case ActionID::IgnoreSpelling:
    case ActionID::LearnSpelling:
    case ActionID::OpenInNewTab:
    case ActionID::OpenInNewWindow:
    case ActionID::OpenInNewPrivateWindow:
    case ActionID::DownloadLinkedFile:
    case ActionID::DownloadLinkedFileAs:
    case ActionID::QueueLinkedFileInDownloadCenter:
    case ActionID::CopyURL:
    case ActionID::OpenImage:
    case ActionID::SaveImage:
    case ActionID::CopyImage:
    case ActionID::OpenAudio:
    case ActionID::OpenVideo:
    case ActionID::PlayMedia:
    case ActionID::PauseMedia:
    case ActionID::MuteMedia:
    case ActionID::UnmuteMedia:
    case ActionID::ShowControls:
    case ActionID::HideControls:
    case ActionID::ToggleMediaLoopState:
    case ActionID::EnterFullscreen:
    case ActionID::ExitFullscreen:
    case ActionID::EnterPictureInPicture:
    case ActionID::ExitPictureInPicture:
        return RadialHome::Context;

    case ActionID::TakeScreenshot:
    case ActionID::ReportWebsiteIssue:
    case ActionID::ToggleBookmark:
    case ActionID::ToggleBookmarkViaToolbar:
    case ActionID::ShowBookmarksBar:
    case ActionID::CopyPageURL:
    case ActionID::ViewSource:
    case ActionID::TranslatePage:
    case ActionID::TranslateTo:
    case ActionID::ShowOriginal:
    case ActionID::DownloadTranslationLanguages:
    case ActionID::PreferHigherQualityTranslation:
    case ActionID::EditPreferredLanguages:
    case ActionID::ZoomIn:
    case ActionID::ZoomOut:
    case ActionID::ResetZoom:
    case ActionID::ResetZoomViaToolbar:
        return RadialHome::Page;

    case ActionID::OpenAllBookmarksInTabs:
    case ActionID::OpenBookmarkFolderAsStackForeground:
    case ActionID::OpenBookmarkFolderAsStackBackground:
        return RadialHome::TabsAndStacks;

    case ActionID::ForceDark:
    case ActionID::PreferredColorScheme:
    case ActionID::PreferredContrast:
    case ActionID::PreferredMotion:
    case ActionID::EnableScripting:
    case ActionID::BlockPopUps:
    case ActionID::BlockElement:
    case ActionID::TemporarilyHideElement:
        return RadialHome::SiteControls;

    case ActionID::ViewDownloads:
    case ActionID::ViewHistory:
    case ActionID::ClearBrowsingData:
    case ActionID::ToggleVerticalTabsExpanded:
    case ActionID::ToggleMenuBar:
    case ActionID::ManageBookmarks:
    case ActionID::ToggleBookmarksBar:
    case ActionID::EmptyBookmarkFolder: // Disabled placeholder for an empty bookmark folder.
    case ActionID::BookmarkItem:
    case ActionID::AddBookmark:
    case ActionID::AddBookmarkAllTabs:
    case ActionID::AddBookmarkFolder:
    case ActionID::DeleteBookmark:
    case ActionID::DeleteBookmarkFolder:
    case ActionID::EditBookmark:
    case ActionID::EditBookmarkFolder:
    case ActionID::OpenAboutPage:
    case ActionID::InspectElement:
    case ActionID::InspectPage:
    case ActionID::OpenDevToolsInspector:
    case ActionID::OpenTaskManager:
    case ActionID::OpenSettingsPage:
    case ActionID::ToggleDevTools:
    case ActionID::DumpSessionHistoryTree:
    case ActionID::DumpDOMTree:
    case ActionID::DumpLayoutTree:
    case ActionID::DumpStackingContextTree:
    case ActionID::DumpSiteIsolationProcessTree:
    case ActionID::DumpDisplayList:
    case ActionID::DumpStyleSheets:
    case ActionID::DumpStyles:
    case ActionID::DumpCSSErrors:
    case ActionID::DumpCookies:
    case ActionID::DumpLocalStorage:
    case ActionID::DumpSessionStorage:
    case ActionID::DumpGCGraph:
    case ActionID::ReportLeakedDocuments:
    case ActionID::ShowLineBoxBorders:
    case ActionID::ShowCaretHitTestDebugOverlay:
    case ActionID::ShowTabPerformanceMonitor:
    case ActionID::CollectGarbage:
    case ActionID::CrashCurrentPage:
    case ActionID::CrashCompositorProcess:
    case ActionID::ShowCompositorLayers:
    case ActionID::SpoofUserAgent:
    case ActionID::NavigatorCompatibilityMode:
        return RadialHome::Tools;
    }
    return RadialHome::Tools;
}

Optional<RadialHome> radial_home_for_builtin_entry(StringView id, StringView command_id, bool is_command)
{
    if (!is_command)
        return {};
    if (id == "default-back"sv && command_id == "COMMAND_PAGE_BACK"sv)
        return RadialHome::Navigation;
    if (id == "default-reload"sv && command_id == "COMMAND_PAGE_REFRESH"sv)
        return RadialHome::Navigation;
    if (id == "default-new-tab"sv && command_id == "COMMAND_NEW_TAB"sv)
        return RadialHome::TabsAndStacks;
    if (id == "default-settings"sv && command_id == "COMMAND_OPEN_SETTINGS"sv)
        return RadialHome::Tools;
    if (id == "default-block-site"sv && command_id == "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv)
        return RadialHome::SiteControls;
    if (id == "default-screenshot"sv && command_id == "COMMAND_PAGE_TAKE_SCREENSHOT"sv)
        return RadialHome::Page;
    if (id == "default-reset-zoom"sv && command_id == "COMMAND_PAGE_ZOOM_RESET"sv)
        return RadialHome::Page;
    if (id == "default-quick-download"sv && command_id == "COMMAND_QUICK_DOWNLOAD"sv)
        return RadialHome::Tools;
    if (id == "default-open-downloads"sv && command_id == "COMMAND_OPEN_DOWNLOADS"sv)
        return RadialHome::Tools;
    if (id == "default-download-selection"sv && command_id == "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv)
        return RadialHome::Context;
    if (id == "default-copy-links-selection"sv && command_id == "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"sv)
        return RadialHome::Context;
    return {};
}

Optional<ActionID> radial_native_action_for_command(StringView command_id)
{
    if (command_id == "COMMAND_PAGE_BACK"sv)
        return ActionID::NavigateBack;
    if (command_id == "COMMAND_PAGE_FORWARD"sv)
        return ActionID::NavigateForward;
    if (command_id == "COMMAND_PAGE_REFRESH"sv)
        return ActionID::Reload;
    if (command_id == "COMMAND_OPEN_SETTINGS"sv)
        return ActionID::OpenSettingsPage;
    if (command_id == "COMMAND_PAGE_TAKE_SCREENSHOT"sv)
        return ActionID::TakeScreenshot;
    if (command_id == "COMMAND_PAGE_ZOOM_RESET"sv)
        return ActionID::ResetZoom;
    if (command_id == "COMMAND_OPEN_DOWNLOADS"sv)
        return ActionID::ViewDownloads;
    if (command_id == "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"sv)
        return ActionID::CopyAllLinksFromSelection;
    if (command_id == "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"sv)
        return ActionID::CopyAllMediaURLsFromSelection;
    if (command_id == "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"sv)
        return ActionID::OpenAllLinksFromSelection;
    if (command_id == "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv
        || command_id == "COMMAND_COLLECT_LINKS_FROM_SELECTION"sv)
        return ActionID::DownloadAllFilesFromSelection;
    if (command_id == "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"sv)
        return ActionID::DownloadAllMediaFromSelection;
    return {};
}

bool radial_builtin_alias_matches_native_action(
    StringView entry_id, StringView command_id, bool is_command, ActionID native_action)
{
    if (!radial_home_for_builtin_entry(entry_id, command_id, is_command).has_value())
        return false;
    auto alias = radial_native_action_for_command(command_id);
    return alias.has_value() && *alias == native_action;
}

} // namespace Ladybird
