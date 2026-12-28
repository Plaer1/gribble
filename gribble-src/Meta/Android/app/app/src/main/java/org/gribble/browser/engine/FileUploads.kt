package org.gribble.browser.engine

import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Process
import android.provider.DocumentsContract
import android.webkit.MimeTypeMap
import android.webkit.ValueCallback
import android.webkit.WebChromeClient.FileChooserParams
import android.webkit.WebView
import androidx.activity.result.ActivityResult

internal class FileUploads {
    var launch: ((Intent) -> Unit)? = null
    private var owner: WebView? = null
    private var callback: ValueCallback<Array<Uri>>? = null
    private var multiple = false
    // Cancel the callback immediately, but drain its activity result before accepting another.
    private var inFlight = false

    fun show(view: WebView, reply: ValueCallback<Array<Uri>>, params: FileChooserParams): Boolean {
        val start = launch ?: return false
        if (inFlight || !view.isShown || !view.hasWindowFocus()) return false
        if (params.mode != FileChooserParams.MODE_OPEN && params.mode != FileChooserParams.MODE_OPEN_MULTIPLE) return false
        multiple = params.mode == FileChooserParams.MODE_OPEN_MULTIPLE
        val types = params.acceptTypes.flatMap { it.split(',') }.mapNotNull {
            val type = it.trim().lowercase()
            when {
                type.startsWith('.') -> MimeTypeMap.getSingleton().getMimeTypeFromExtension(type.drop(1))
                '/' in type -> type
                else -> null
            }
        }.distinct()
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = types.singleOrNull() ?: "*/*"
            if (types.size > 1) putExtra(Intent.EXTRA_MIME_TYPES, types.toTypedArray())
            putExtra(Intent.EXTRA_ALLOW_MULTIPLE, multiple)
        }
        owner = view
        callback = reply
        inFlight = true
        try {
            start(intent)
        } catch (_: RuntimeException) {
            inFlight = false
            cancel()
        }
        return true
    }

    fun cancel(view: WebView? = owner) {
        if (owner === view) complete(null)
    }

    private fun complete(files: Array<Uri>?) {
        val reply = callback
        callback = null
        owner = null
        reply?.onReceiveValue(files)
    }

    fun result(result: ActivityResult) {
        inFlight = false
        val view = owner ?: return
        val data = result.data
        if (!view.isShown || result.resultCode != Activity.RESULT_OK || data == null) return cancel()
        val context = view.context
        val files = runCatching {
            val clip = data.clipData
            val uris = if (clip == null) listOfNotNull(data.data)
                else List(clip.itemCount) { requireNotNull(clip.getItemAt(it).uri) }.distinct()
            require(uris.isNotEmpty() && (multiple || uris.size == 1))
            for (uri in uris) {
                require(uri.scheme == "content" && DocumentsContract.isDocumentUri(context, uri))
                require(context.checkUriPermission(uri, Process.myPid(), Process.myUid(),
                    Intent.FLAG_GRANT_READ_URI_PERMISSION) == PackageManager.PERMISSION_GRANTED)
            }
            uris.toTypedArray()
        }.getOrNull()
        complete(files)
    }
}
