#pragma once

#include <AK/Error.h>
#include <AK/OwnPtr.h>
#include <LibURL/Forward.h>

namespace WebView {
class HeadlessWebView;
ErrorOr<int> run_android_viewport(OwnPtr<HeadlessWebView>, URL::URL const&);
}
