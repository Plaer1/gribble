package org.gribble.browser

import android.app.Instrumentation
import android.content.Context
import android.content.Intent
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.gribble.browser.engine.Compatibility
import org.json.JSONObject

internal fun testFixes(context: Context): JSONObject {
    val files = JSONObject()
    for (name in context.assets.list("dark-appearance").orEmpty()) {
        if (name.endsWith(".config") || name.endsWith(".drconf"))
            files.put(name,context.assets.open("dark-appearance/$name").bufferedReader().use { it.readText() })
    }
    val dynamic = "dynamic-theme-fixes.config"
    files.put(dynamic,files.getString(dynamic) + "\n\n====================\n\nexample.com\n\nCSS\np { border: 8px dashed #00ff88 !important; }\n")
    return JSONObject().put("revision","ab".repeat(20)).put("files",files)
}

// Disposable emulator only. Never replace a user's existing download.
internal fun Instrumentation.nativeDataChecks(context: Context, mode: String, ui: (() -> Unit) -> Unit) {
    check(!context.filesDir.resolve("appearance-data.json").exists())
    val settings = UserSettings(context)
    val automatic = settings.allowDataChecks
    val master = settings.automaticConnections
    val data = testFixes(context)
    val home = java.nio.file.Files.createTempDirectory(context.cacheDir.toPath(),"check-data-").toFile()
    val path = home.resolve("XDG_DATA_HOME/Ladybird/Appearance/force-dark-data.json")
    val now = System.currentTimeMillis()
    check(runCatching { Compatibility.nativeRecord(data,0) }.isFailure)
    check(runCatching { Compatibility.nativeRecord(data,now+172800000L) }.isFailure)
    check(runCatching { Compatibility.nativeRecord(JSONObject(data.toString()).put("revision","bad"),now) }.isFailure)
    val broken = JSONObject(data.toString())
    broken.getJSONObject("files").put("dark-sites.config","a\u0000b")
    check(runCatching { Compatibility.nativeRecord(broken,now) }.isFailure)
    broken.getJSONObject("files").remove("dark-sites.config")
    check(runCatching { Compatibility.nativeRecord(broken,now) }.isFailure)
    try {
        val bundled = AppearancePolicy.data(context).getString("dataId")
        val installed = AppearancePolicy.install(context,data)
        check(installed.getString("dataId") != bundled)
        AppearancePolicy.stageCompatibility(context,home)
        val record = JSONObject(path.readText())
        check(record.getInt("version")==1 && record.getString("commit")==data.getString("revision"))
        check(record.getLong("updatedAt")==record.getLong("lastCheckedAt"))
        check(record.getJSONObject("files").getString("dynamic-theme-fixes.config").contains("8px dashed"))
        if (mode == "editor-bundled") AppearancePolicy.reset(context)
        when (mode) {
            "update-checks" -> try { compatibilityUpdateChecks(context,ui) } finally {
                val prefs = UserSettings(context)
                prefs.allowDataChecks = automatic
                prefs.automaticConnections = master
            }
            "native-data" -> pageArtFixture(context,mode,ui)
            "editor-data", "editor-bundled" -> {
                val editor = startActivitySync(Intent(context,DesktopSettingsActivity::class.java)
                    .putExtra("section","dark").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                try {
                    repeat(120) {
                        Thread.sleep(1000)
                        if (editor.isFinishing || editor.isDestroyed) return
                    }
                    error("Close the desktop editor to finish")
                } finally {
                    ui { editor.finish() }
                    waitForIdleSync()
                }
            }
        }
    } finally {
        val checkFile = path.resolveSibling("force-dark-last-check.json")
        if (checkFile.parentFile!!.exists()) checkFile.writeText("{}")
        AppearancePolicy.reset(context)
        AppearancePolicy.stageCompatibility(context,home)
        check(!checkFile.exists() && !path.exists() && UserSettings(context).allowDataChecks == automatic)
        home.deleteRecursively()
    }
}

// Explicit opt-in instrumentation only. The normal test suite stays offline here.
internal fun liveCompatibilityCheck(context: Context) {
    check(!context.filesDir.resolve("appearance-data.json").exists())
    val prefs = UserSettings(context)
    val previous = prefs.allowDataChecks
    val home = java.nio.file.Files.createTempDirectory(context.cacheDir.toPath(),"live-data-").toFile()
    try {
        val steps = mutableListOf<Int>()
        val installed = AppearancePolicy.update(context) { steps.add(it) }
        val sha = installed.getString("revision")
        check(steps == (0..7).toList())
        check(sha.matches(Regex("[a-f0-9]{40}")))
        AppearancePolicy.stageCompatibility(context,home)
        val record = JSONObject(home.resolve("XDG_DATA_HOME/Ladybird/Appearance/force-dark-data.json").readText())
        check(record.getString("commit")==sha && record.getJSONObject("files").length()==6)
        android.util.Log.i("GribbleCheck","Verified six site fix files at $sha")
    } finally {
        AppearancePolicy.reset(context)
        home.deleteRecursively()
        check(previous == UserSettings(context).allowDataChecks)
    }
}
