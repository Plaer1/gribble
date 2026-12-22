package org.gribble.browser.engine

/**
 * Raw JNI bindings to `GribbleEngine.h` (see `UI/Mobile/Shared/GribbleEngine.h`).
 *
 * Quiet, no missing info: every native call is UI-thread oriented. The C ABI
 * delivers callbacks on the thread that created the engine; we always create
 * on the main thread and marshal outward on the main thread.
 */
internal object GribbleNative {
    init {
        System.loadLibrary("gribble-jni")
    }

    /** Mirror of `gribble_tab_info`. */
    class TabInfo {
        @JvmField var id: Int = 0
        @JvmField var title: String = ""
        @JvmField var url: String = ""
        @JvmField var canGoBack: Boolean = false
        @JvmField var canGoForward: Boolean = false
        @JvmField var isLoading: Boolean = false
        @JvmField var isPrivate: Boolean = false
        /** 0 = no stack; positive = stack id (see `gribble_engine.h` "tab stacks"). */
        @JvmField var stackId: Int = 0
    }

    /** Mirror of `gribble_stack_info`. */
    class StackInfo {
        @JvmField var id: Int = 0
        @JvmField var name: String = ""
        /** 1-based Open Clank accent index; 0 = unset (UI derives from id). */
        @JvmField var colorIndex: Int = 0
        @JvmField var collapsed: Boolean = false
        @JvmField var tabCount: Int = 0
    }

    /**
     * Callbacks invoked from C++. Methods are called on the engine thread
     * (main thread in v1). [onTabsChanged] and [onStacksChanged] receive a
     * snapshot that is only valid during the call — copy what you need before
     * returning.
     */
    interface Listener {
        fun onTitleChanged(tabId: Int, title: String)
        fun onUrlChanged(tabId: Int, url: String)
        fun onLoadProgress(tabId: Int, progress: Double)
        fun onLoadFinished(tabId: Int, result: Int)
        fun onHistoryChanged(tabId: Int, canGoBack: Boolean, canGoForward: Boolean)
        fun onFaviconChanged(tabId: Int, rgba: ByteArray?, width: Int, height: Int)
        fun onTabsChanged(tabs: Array<TabInfo>)
        fun onStacksChanged(stacks: Array<StackInfo>)
        fun onPageMessage(tabId: Int, level: Int, message: String)
    }

    @JvmStatic
    external fun create(listener: Listener, userAgentProduct: String): Long

    @JvmStatic
    external fun destroy(engine: Long)

    @JvmStatic
    external fun pump(engine: Long)

    @JvmStatic
    external fun setAutoPump(engine: Long, enabled: Boolean)

    @JvmStatic
    external fun newTab(engine: Long, urlOrNull: String?): Boolean

    /** New tab already inside `stackId` (0 = unstacked). False on unknown stack id. */
    @JvmStatic
    external fun newTabInStack(engine: Long, stackId: Int, urlOrNull: String?): Boolean

    @JvmStatic
    external fun closeTab(engine: Long, tabId: Int): Boolean

    /** Returns the new stack id (positive), or 0 on failure. `nameOrNull` may be null. */
    @JvmStatic
    external fun createStack(engine: Long, nameOrNull: String?, colorIndex: Int): Int

    @JvmStatic
    external fun renameStack(engine: Long, stackId: Int, name: String): Boolean

    @JvmStatic
    external fun setStackCollapsed(engine: Long, stackId: Int, collapsed: Boolean): Boolean

    /**
     * Close a stack. `ungroup` true: member tabs stay open unstacked and the
     * stack is deleted. `ungroup` false: member tabs close with the stack.
     */
    @JvmStatic
    external fun closeStack(engine: Long, stackId: Int, ungroup: Boolean): Boolean

    /** `stackId` 0 clears membership (tab becomes unstacked). */
    @JvmStatic
    external fun assignTabToStack(engine: Long, tabId: Int, stackId: Int): Boolean

    /** Snapshot of all stacks in creation order (pull counterpart to onStacksChanged). */
    @JvmStatic
    external fun listStacks(engine: Long): Array<StackInfo>

    @JvmStatic
    external fun selectTab(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun tabCount(engine: Long): Int

    @JvmStatic
    external fun load(engine: Long, tabId: Int, url: String): Boolean

    @JvmStatic
    external fun reload(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun stop(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun back(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun forward(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun find(engine: Long, tabId: Int, query: String): Boolean

    @JvmStatic
    external fun findNext(engine: Long, tabId: Int): Boolean

    external fun findPrev(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun findClear(engine: Long, tabId: Int): Boolean

    @JvmStatic
    external fun setDesktopMode(engine: Long, desktop: Boolean)

    @JvmStatic
    external fun setContentBlocking(engine: Long, enabled: Boolean)

    @JvmStatic
    external fun contentBlockingEnabled(engine: Long): Boolean

    @JvmStatic
    external fun setViewport(engine: Long, tabId: Int, widthCss: Int, heightCss: Int, dpr: Double)

    @JvmStatic
    external fun version(): String
}
