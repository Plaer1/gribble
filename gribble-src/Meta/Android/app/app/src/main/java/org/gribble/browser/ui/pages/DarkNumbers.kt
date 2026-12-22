package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.TextFieldValue
import java.math.BigDecimal

private val decimal = Regex("""(?:[0-9]+(?:[.,][0-9]*)?|[.,][0-9]+)""")

internal fun darkNumber(input: String, min: Double, max: Double, whole: Boolean): Double? {
    val text = input.trim()
    if (!decimal.matches(text)) return null
    return text.replace(',','.').toDoubleOrNull()?.takeIf { it in min..max && (!whole || it % 1 == 0.0) }
}

internal fun numberLabel(value: Double) = BigDecimal.valueOf(value).stripTrailingZeros().toPlainString()

@Composable
internal fun DarkNumber(label: String, value: Double, min: Double, max: Double, unit: String,
                        default: Double, whole: Boolean, change: (Double) -> Unit) {
    var editing by rememberSaveable(label,value) { mutableStateOf(false) }
    val current = numberLabel(value)
    TextButton(onClick={ editing=true },modifier=Modifier.widthIn(max=112.dp).semantics { contentDescription = uiText("Edit %1, %2%3", label, current, unit) }) {
        Text(current+unit)
    }
    if (!editing) return
    var draft by rememberSaveable(stateSaver=TextFieldValue.Saver) {
        mutableStateOf(TextFieldValue(current,TextRange(0,current.length)))
    }
    val next = darkNumber(draft.text,min,max,whole)
    AlertDialog(onDismissRequest={ editing=false }, title={ Text(label) }, text={
        Column(Modifier.verticalScroll(rememberScrollState())) {
            OutlinedTextField(value=draft,onValueChange={ draft=it },singleLine=true,
                label={ Text(uiText("%1 value", label)) }, isError=next == null,
                supportingText={
                    val range = "${numberLabel(min)}–${numberLabel(max)}$unit"
                    Text(if (whole) uiText("Whole numbers only · %1", range) else range)
                },
                keyboardOptions=KeyboardOptions(keyboardType=if (whole) KeyboardType.Number else KeyboardType.Decimal))
            TextButton(onClick={ draft=TextFieldValue(numberLabel(default)) }) {
                Text(uiText("Default · %1%2", numberLabel(default), unit))
            }
        }
    },dismissButton={ TextButton(onClick={ editing=false }) { Text(uiText("Cancel")) } },
    confirmButton={ TextButton(enabled=next!=null,onClick={
        editing=false
        if (next != null && next != value) change(next)
    }) { Text(uiText("Apply")) } })
}
