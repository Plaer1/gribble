package org.gribble.browser.model

import org.json.JSONObject
import kotlin.math.roundToInt

/** LibWebView's tiling v1 subtree. Tab references are one-based positions in the saved Android array. */
internal object TileSession {
    private const val MAX_PANES = 64

    fun save(tree: Tile?, rows: Map<Int,Int>, active: Int): JSONObject? {
        val layout = tree?.retain(rows.keys) as? Tile.Pairing ?: return null
        val focus = active.takeIf { it in layout.ids } ?: layout.ids.first()
        fun encode(tile: Tile): JSONObject = when (tile) {
            is Tile.Page -> JSONObject().put("tab",rows.getValue(tile.id).toString())
            is Tile.Pairing -> JSONObject()
                .put("axis",if (tile.vertical) "vertical" else "horizontal")
                .put("ratio",(tile.ratio*10000).roundToInt())
                .put("first",encode(tile.first)).put("second",encode(tile.second))
        }
        return JSONObject().put("version",1).put("focusedTab",rows.getValue(focus).toString())
            .put("root",encode(layout))
    }

    data class Restored(val tree: Tile, val focus: Int)

    fun restore(data: JSONObject?, count: Int, ids: Map<Int,Int>, selected: Int): Restored? {
        if (data==null) return null
        return runCatching {
            require(data.length()==3 && data.get("version")==1)
            val seen=mutableSetOf<Int>()
            fun row(value: Any): Int {
                val n=(value as String).toInt()
                require(n in 1..count && n.toString()==value)
                return n
            }
            fun decode(value: JSONObject, depth: Int): Tile {
                require(depth<MAX_PANES)
                if (value.has("tab")) {
                    val slot=row(value.get("tab"))
                    require(value.length()==1 && seen.add(slot) && seen.size<=MAX_PANES)
                    return Tile.Page(slot)
                }
                require(value.length()==4)
                val axis=value.get("axis")
                val ratio=value.get("ratio") as Int
                require((axis=="vertical" || axis=="horizontal") && ratio in 100..9900)
                return Tile.Pairing(decode(value.getJSONObject("first"),depth+1),
                    decode(value.getJSONObject("second"),depth+1),axis=="vertical",ratio/10000f)
            }
            val root=decode(data.getJSONObject("root"),0)
            val focus=row(data.get("focusedTab"))
            require(seen.size>=2 && focus in seen && (selected<=0 || ids[focus]==selected))
            // Opt-out or an unavailable renderer can remove a leaf between saves.
            fun remap(tile: Tile): Tile = when (tile) {
                is Tile.Page -> Tile.Page(ids.getValue(tile.id))
                is Tile.Pairing -> tile.copy(first=remap(tile.first),second=remap(tile.second))
            }
            val kept=root.retain(ids.keys) ?: return null
            val tree=remap(kept)
            Restored(tree,ids[focus] ?: tree.ids.first())
        }.getOrNull()
    }
}
