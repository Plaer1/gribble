package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.*
import androidx.compose.runtime.*
import org.gribble.browser.model.DarkDrafts

internal fun draftSection(key: String) = when (key) {
    "fontFamily","stylesheet" -> "Typography and CSS"
    "enabledFor","disabledFor" -> "Site rules"
    else -> "Compatibility data"
}

@Composable
internal fun DarkTextField(drafts: DarkDrafts, key: String, label: String, saved: String,
                           multi: Boolean = true, apply: (String) -> Unit) {
    val draft = drafts[key]
    Field(label,draft?.value ?: saved,multi) { drafts.edit(key,saved,it) }
    if (draft==null) return
    val conflict = draft.original != saved
    if (conflict) Note(uiText("The saved value changed while you were editing. Cancel to use the new value or replace it with this draft."))
    draft.error?.let { Text(it,color=MaterialTheme.colorScheme.error) }
    Row {
        TextButton(onClick={ drafts.cancel(key) }) { Text(uiText("Cancel")) }
        Button(onClick={
            runCatching { apply(draft.value) }
                .onSuccess { drafts.cancel(key) }
                .onFailure { drafts.reject(key,it.message?.replace("localFixes.$key",label)
                    ?.replace("localFixes",uiText("Local fixes")) ?: uiText("Check the value and try again.")) }
        }) { Text(if (conflict) uiText("Replace saved value") else uiText("Apply")) }
    }
}
