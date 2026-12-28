/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::CSS {

WEB_API JsonObject devtools_edit_style_sheet(DOM::Document&, JsonObject const&);

}
