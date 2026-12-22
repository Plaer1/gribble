package org.gribble.browser

import android.app.Activity
import android.app.AlertDialog
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.*
import androidx.core.widget.doAfterTextChanged
import org.json.JSONArray
import org.gribble.browser.engine.SceneAssets
import org.gribble.browser.ui.pages.objects
import org.gribble.browser.ui.pages.patternLinks

internal data class SettingTarget(val index: Int, val group: String, val title: String) {
    fun matches(words: List<String>) = words.all { word ->
        group.contains(word,true) || title.contains(word,true) ||
            uiText(group).contains(word,true) || uiText(title).contains(word,true) ||
            (word.equals("renderer",true) && title.startsWith("Default browser engine"))
    }

    companion object {
        fun parse(payload: String): List<SettingTarget> {
            require(payload.length <= 32000)
            val rows = JSONArray(payload)
            require(rows.length() in 1..512)
            return List(rows.length()) { index ->
                val row = rows.getJSONArray(index)
                require(row.length() == 2)
                val group = row.getString(0)
                val title = row.getString(1)
                require(group.length in 1..100 && title.length in 1..160)
                SettingTarget(index,group,title)
            }
        }
    }
}

internal class SettingFinder(private val host: Activity, private val send: (Int,Int) -> Unit) {
    private val backgrounds by lazy {
        patternLinks(JSONArray(SceneAssets.read(host,"patterns.json")).objects())
    }
    private var ticket = 0
    private var waiting = false
    private var dialog: AlertDialog? = null
    private val timeout = Runnable {
        waiting = false
        Toast.makeText(host,uiText("Settings are still loading. Try again."),Toast.LENGTH_SHORT).show()
    }

    fun open() {
        if (waiting || dialog != null) return
        ticket = if (ticket == Int.MAX_VALUE) 1 else ticket + 1
        waiting = true
        host.window.decorView.postDelayed(timeout,4000)
        send(-1,ticket)
    }

    fun close() {
        waiting = false
        host.window.decorView.removeCallbacks(timeout)
        dialog?.dismiss()
    }

    fun receive(message: String): Boolean {
        if (!waiting || host.isFinishing || host.isDestroyed) return false
        if (message == "finder-busy/$ticket") {
            close()
            Toast.makeText(host,uiText("Close the open settings dialog first."),Toast.LENGTH_SHORT).show()
            return true
        }
        val prefix = "finder/$ticket/"
        if (!message.startsWith(prefix)) return false
        val targets = runCatching { SettingTarget.parse(message.removePrefix(prefix)) }.getOrNull() ?: return false
        close()
        val search = EditText(host).apply {
            hint = uiText("Find a setting")
            isSingleLine = true
            val pad = (18 * resources.displayMetrics.density).toInt()
            setPadding(pad,pad,pad,pad)
        }
        val results = object : ArrayAdapter<SettingTarget>(host,android.R.layout.simple_list_item_2,
            android.R.id.text1,targets.toMutableList()) {
            override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
                val row = super.getView(position,convertView,parent)
                val target = requireNotNull(getItem(position))
                row.findViewById<TextView>(android.R.id.text1).text = uiText(target.title)
                row.findViewById<TextView>(android.R.id.text2).text = uiText(target.group)
                return row
            }
        }
        val picker = AlertDialog.Builder(host)
            .setCustomTitle(search)
            .setAdapter(results) { _, position -> send(requireNotNull(results.getItem(position)).index,ticket) }
            .setNegativeButton(android.R.string.cancel,null)
            .setOnDismissListener { dialog = null }
            .create()
        dialog = picker
        picker.show()
        // Keep the search field in place while the list narrows under the keyboard.
        val height = host.resources.displayMetrics.heightPixels
        picker.listView.minimumHeight = height / 3
        picker.window?.clearFlags(WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM)
        picker.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        search.doAfterTextChanged { value ->
            val words = value.toString().trim().split(Regex("\\s+"))
            results.setNotifyOnChange(false)
            results.clear()
            results.addAll(targets.filter {
                it.matches(words) || (uiText(it.group) == uiText("Background preview") &&
                    backgrounds.values.any { link -> uiText(link.title) == uiText(it.title) && link.match(value.toString()) })
            })
            results.notifyDataSetChanged()
            picker.listView.setSelection(0)
            picker.getButton(AlertDialog.BUTTON_NEGATIVE).text = if (results.isEmpty) uiText("No matches · Cancel") else uiText("Cancel")
        }
        return true
    }
}
