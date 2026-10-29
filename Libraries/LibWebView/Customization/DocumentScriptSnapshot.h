/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebView/Customization/Manager.h>

namespace WebView::Customization {

struct WEBVIEW_API DocumentScriptSnapshotIssue {
    String installation_id;
    String code;
};

struct WEBVIEW_API DocumentScriptSnapshot {
    Vector<Web::Customization::WireDocumentScriptDescriptor> descriptors;
    Optional<DocumentScriptSnapshotIssue> issue;

    bool is_valid() const { return !issue.has_value(); }
};

// Builds a point-in-time snapshot from active profile rows. Any enabled installation
// that cannot be represented safely invalidates the whole snapshot.
WEBVIEW_API ErrorOr<DocumentScriptSnapshot> build_document_script_snapshot(Manager&);

}
