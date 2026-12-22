package org.gribble.browser.data

import org.json.JSONObject

/** Layout only. Widget contents stay in the browser process. */
internal data class WidgetSlot(val widget: Widget, val visible: Boolean, val full: Boolean)

internal class WidgetLayout(private val slots: List<WidgetSlot>) {
    init {
        require(slots.size == Widget.entries.size && slots.map { it.widget }.distinct().size == slots.size)
    }

    fun encode() = slots.joinToString(",") {
        it.widget.name + (if (it.visible) "1" else "0") + (if (it.full) "1" else "0")
    }

    fun applyTo(prefs: UserSettings) {
        prefs.widgetOrder = slots.joinToString(",") { it.widget.name }
        prefs.wideWidgets = slots.filter { it.full }.joinToString(",") { it.widget.name }
        for (slot in slots) slot.widget.toggle.set(prefs,slot.visible)
    }

    companion object {
        val defaults = WidgetLayout(Widget.entries.map {
            WidgetSlot(it, it == Widget.Clock || it == Widget.Blocking, it == Widget.Notes || it == Widget.Weather)
        })

        fun current(prefs: UserSettings) = WidgetLayout(prefs.widgets.map {
            WidgetSlot(it,it.toggle.get(prefs),it.full(prefs))
        })

        fun parse(value: String): WidgetLayout {
            require(value.length in 1..256)
            return WidgetLayout(value.split(',').map { item ->
                require(item.length > 2 && item.takeLast(2).all { it == '0' || it == '1' })
                WidgetSlot(Widget.valueOf(item.dropLast(2)),item[item.length-2] == '1',item.last() == '1')
            })
        }

        fun editorSeed(prefs: UserSettings) = JSONObject()
            .put("layout",current(prefs).encode())
            .put("defaults",defaults.encode())
            .put("titles",JSONObject(Widget.entries.associate { it.name to it.title }))
    }
}
