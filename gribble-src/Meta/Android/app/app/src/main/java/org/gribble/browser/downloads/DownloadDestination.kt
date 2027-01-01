package org.gribble.browser.downloads

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Environment
import android.provider.DocumentsContract
import android.provider.MediaStore
import android.webkit.MimeTypeMap
import java.io.OutputStream
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import org.gribble.browser.engine.downloadName

// Only ever write to newly-created documents. A stale tree grant is an error,
// never an instruction to write to a different location.
internal class DownloadDestination(private val context: Context, directory: String, private val privateSession: Boolean) {
    private val resolver = context.contentResolver
    private val tree = directory.takeIf(String::isNotEmpty)?.let(Uri::parse)
    private val folders = mutableMapOf<List<String>, Uri>()

    fun checkAccess() {
        val root = tree ?: return
        val granted = if (privateSession) {
            val flags = android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            context.checkUriPermission(root, android.os.Process.myPid(), android.os.Process.myUid(), flags) ==
                android.content.pm.PackageManager.PERMISSION_GRANTED
        } else resolver.persistedUriPermissions.any { it.uri == root && it.isReadPermission && it.isWritePermission }
        if (root.scheme != "content" || !DocumentsContract.isTreeUri(root) || !granted)
            throw SecurityException("Choose your download folder again")
    }

    private fun folder(parts: List<String>): Uri = folders.getOrPut(parts) {
        val root = checkNotNull(tree)
        if (parts.isEmpty()) DocumentsContract.buildDocumentUriUsingTree(root, DocumentsContract.getTreeDocumentId(root))
        else checkNotNull(DocumentsContract.createDocument(resolver, folder(parts.dropLast(1)),
            DocumentsContract.Document.MIME_TYPE_DIR, parts.last()))
    }

    suspend fun publish(path: List<String>, file: java.io.File): Uri = write(path) { output ->
        file.inputStream().use { input ->
            val buffer = ByteArray(128 * 1024)
            while (true) {
                kotlinx.coroutines.currentCoroutineContext().ensureActive()
                val count = input.read(buffer)
                if (count < 0) break
                output.write(buffer,0,count)
            }
        }
    }

    suspend fun write(path: List<String>, writer: suspend (OutputStream) -> Unit): Uri = withContext(Dispatchers.IO) {
        require(path.size in 1..64 && path.all { it == downloadName(it) })
        checkAccess()
        val name = path.last()
        val parents = path.dropLast(1)
        val mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(name.substringAfterLast('.', "").lowercase())
            ?: "application/octet-stream"
        val uri = if (tree == null) {
            checkNotNull(resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, name)
                put(MediaStore.MediaColumns.RELATIVE_PATH, (listOf(Environment.DIRECTORY_DOWNLOADS) + parents).joinToString("/"))
                put(MediaStore.MediaColumns.MIME_TYPE, mime)
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }))
        } else checkNotNull(DocumentsContract.createDocument(resolver, folder(parents), mime, name))
        var published = false
        try {
            checkNotNull(resolver.openOutputStream(uri)).use { writer(it) }
            ensureActive()
            if (tree == null) check(resolver.update(uri, ContentValues().apply {
                put(MediaStore.MediaColumns.IS_PENDING, 0)
            }, null, null) == 1)
            published = true
            uri
        } finally {
            if (!published) runCatching {
                if (tree == null) resolver.delete(uri, null, null) else DocumentsContract.deleteDocument(resolver, uri)
            }
        }
    }
}
