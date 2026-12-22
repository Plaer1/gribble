package org.gribble.browser.model

/** Each split keeps the original pane first, matching desktop TileHost. */
internal sealed class Tile {
    abstract val ids: List<Int>
    data class Page(val id: Int): Tile() {
        override val ids = listOf(id)
    }
    data class Pairing(val first: Tile, val second: Tile, val vertical: Boolean, val ratio: Float=.5f): Tile() {
        override val ids = first.ids + second.ids
    }

    fun split(target: Int, source: Int, vertical: Boolean): Tile = when (this) {
        is Page -> if (id==target) Pairing(this,Page(source),vertical) else this
        is Pairing -> if (target in first.ids) copy(first=first.split(target,source,vertical))
                      else copy(second=second.split(target,source,vertical))
    }

    fun retain(remaining: Set<Int>): Tile? = when (this) {
        is Page -> takeIf { id in remaining }
        is Pairing -> {
            val a=first.retain(remaining)
            val b=second.retain(remaining)
            when {
                a==null -> b
                b==null -> a
                else -> copy(first=a,second=b)
            }
        }
    }

    fun resize(path: String, fraction: Float): Tile = when {
        this !is Pairing -> this
        path.isEmpty() -> copy(ratio=fraction.coerceIn(.05f,.95f))
        path.first()=='0' -> copy(first=first.resize(path.drop(1),fraction))
        else -> copy(second=second.resize(path.drop(1),fraction))
    }
}
