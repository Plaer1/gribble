/*
 * Copyright (c) 2025-2026, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

namespace Ladybird {

enum class ActionID {
    NavigateBack,
    NavigateForward,
    Reload,
    ReloadBypassingCache,
    ViewDownloads,
    ViewHistory,
    ClearBrowsingData,

    Undo,
    Redo,
    CopySelection,
    CutSelection,
    Paste,
    PasteAndMatchStyle,
    SelectAll,
    CopyAllLinksFromSelection,
    CopyAllMediaURLsFromSelection,
    OpenAllLinksFromSelection,
    DownloadAllFilesFromSelection,
    DownloadAllMediaFromSelection,

    LookUpSelectedText,
    SearchSelectedText,
    SearchImage,
    CopyLinkToHighlight,
    SpellingGuess,
    NoSpellingGuesses,
    IgnoreSpelling,
    LearnSpelling,

    TakeScreenshot,
    ReportWebsiteIssue,

    ToggleVerticalTabsExpanded,

    ToggleMenuBar,

    ManageBookmarks,
    ToggleBookmark,
    ToggleBookmarkViaToolbar,
    ToggleBookmarksBar,
    ShowBookmarksBar,
    BookmarkItem,
    EmptyBookmarkFolder,

    OpenAllBookmarksInTabs,
    OpenBookmarkFolderAsStackForeground,
    OpenBookmarkFolderAsStackBackground,
    AddBookmark,
    AddBookmarkAllTabs,
    AddBookmarkFolder,
    DeleteBookmark,
    DeleteBookmarkFolder,
    EditBookmark,
    EditBookmarkFolder,

    OpenAboutPage,
    OpenTaskManager,
    OpenSettingsPage,
    ToggleDevTools,
    OpenDevToolsInspector,
    ViewSource,
    InspectElement,
    InspectPage,

    OpenInNewTab,
    OpenInNewWindow,
    OpenInNewPrivateWindow,
    DownloadLinkedFile,
    DownloadLinkedFileAs,
    QueueLinkedFileInDownloadCenter,
    CopyURL,
    CopyPageURL,

    OpenImage,
    SaveImage,
    CopyImage,

    OpenAudio,
    OpenVideo,
    PlayMedia,
    PauseMedia,
    MuteMedia,
    UnmuteMedia,
    ShowControls,
    HideControls,
    ToggleMediaLoopState,
    EnterFullscreen,
    ExitFullscreen,
    EnterPictureInPicture,
    ExitPictureInPicture,

    TranslatePage,
    TranslateTo,
    ShowOriginal,
    DownloadTranslationLanguages,
    PreferHigherQualityTranslation,
    EditPreferredLanguages,

    ZoomIn,
    ZoomOut,
    ResetZoom,
    ResetZoomViaToolbar,

    PreferredColorScheme,
    ForceDark,
    PreferredContrast,
    PreferredMotion,

    DumpSessionHistoryTree,
    DumpDOMTree,
    DumpLayoutTree,
    DumpStackingContextTree,
    DumpSiteIsolationProcessTree,
    DumpDisplayList,
    DumpStyleSheets,
    DumpStyles,
    DumpCSSErrors,
    DumpCookies,
    DumpLocalStorage,
    DumpSessionStorage,
    DumpGCGraph,
    ReportLeakedDocuments,
    ShowLineBoxBorders,
    ShowCaretHitTestDebugOverlay,
    ShowCompositorLayers,
    ShowTabPerformanceMonitor,
    CollectGarbage,
    CrashCurrentPage,
    CrashCompositorProcess,
    SpoofUserAgent,
    NavigatorCompatibilityMode,
    EnableScripting,
    BlockPopUps,

    BlockElement,
    TemporarilyHideElement,
};

}
