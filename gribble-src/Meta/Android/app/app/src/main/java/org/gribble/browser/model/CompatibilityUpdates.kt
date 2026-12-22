package org.gribble.browser.model

import org.gribble.browser.uiText
import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.gribble.browser.data.UserSettings
import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONObject

// Both launch checks and the editor use this single browser-owned operation.
internal class CompatibilityUpdates(
    private val context: Context,
    private val prefs: UserSettings,
    private val scope: CoroutineScope,
    private val refresh: () -> Unit,
    private val update: (Context, (Int) -> Unit) -> JSONObject = AppearancePolicy::update
) {
    var busy by mutableStateOf(false)
        private set
    var status by mutableStateOf("")
        private set
    var generation by mutableStateOf(0)
        private set
    @Volatile private var stopAutomatic = false

    private var retryAfter = 0L

    fun automatic(intervalDays: Int) {
        if (!prefs.canCheckDarkData) {
            stopAutomatic = true
            return
        }
        if (android.os.SystemClock.elapsedRealtime() < retryAfter) return
        val elapsed = System.currentTimeMillis() - (prefs.dataCheck.toLongOrNull() ?: 0L)
        val interval = if (intervalDays == 0) 3_600_000L else intervalDays.coerceIn(1,30) * 86_400_000L
        if (elapsed in 0 until interval) return
        start(automatic = true)
    }

    fun check() = start()
    fun restore() = start(reset = true)

    private fun start(automatic: Boolean = false, reset: Boolean = false) {
        if (busy) return
        busy = true
        stopAutomatic = false
        status = if (reset) uiText("Restoring bundled site fixes…") else uiText("Checking GitHub for site fixes…")
        scope.launch {
            try {
                val changed = withContext(Dispatchers.IO) {
                    val previous = AppearancePolicy.data(context)
                    val result = if (reset) AppearancePolicy.reset(context) else update(context) { step ->
                        ensureActive()
                        if (automatic && stopAutomatic) throw Paused()
                        status = when (step) {
                            0 -> uiText("Checking GitHub for site fixes…")
                            7 -> uiText("Validating site fixes…")
                            else -> uiText("Downloading file %1 of 6…", step)
                        }
                    }
                    reset || result.getString("revision") != previous.getString("revision")
                }
                val now = System.currentTimeMillis().toString()
                retryAfter = 0L
                prefs.dataCheck = now
                prefs.dataSuccess = if (reset) "0" else now
                status = when {
                    reset -> uiText("Restored bundled site fixes.")
                    changed -> uiText("Installed all six site fix files.")
                    else -> uiText("Site fixes are up to date.")
                }
                if (changed) {
                    generation++
                    runCatching { refresh() }.onFailure {
                        status += uiText(" Reload open pages to see the changes.")
                    }
                }
            } catch (_: Paused) {
                status = uiText("Automatic check paused. Current site fixes are still in use.")
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                retryAfter = android.os.SystemClock.elapsedRealtime() + 15 * 60_000L
                val reason = when (error) {
                    is java.net.UnknownHostException -> uiText("Cannot reach GitHub.")
                    is java.net.SocketTimeoutException -> uiText("GitHub did not respond in time.")
                    is javax.net.ssl.SSLException -> uiText("Could not establish a secure connection to GitHub.")
                    is java.io.IOException -> uiText("Could not read or save the site fixes.")
                    else -> error.message?.takeIf { it.startsWith("GitHub returned HTTP ") }
                        ?: uiText("Gribble could not validate the new site fixes.")
                }
                status = uiText("%1 Current site fixes are still in use.", reason)
            } finally {
                busy = false
            }
        }
    }

    private class Paused : Exception()
}
