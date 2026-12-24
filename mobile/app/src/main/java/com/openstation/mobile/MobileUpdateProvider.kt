package com.openstation.mobile

import android.content.ContentProvider
import android.content.ContentValues
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import java.io.File
import java.io.FileNotFoundException

/**
 * Minimal zero-AndroidX ContentProvider serving solely the verified self-update APK
 * from the app's private cache directory to the system package installer.
 */
class MobileUpdateProvider : ContentProvider() {

    companion object {
        const val APK_FILE_NAME = "openstation-mobile-update.apk"
        const val UPDATES_SUBDIR = "updates"
        private const val APK_MIME = "application/vnd.android.package-archive"

        fun authority(packageName: String): String = "$packageName.update_provider"

        fun apkFile(cacheDir: File): File = File(File(cacheDir, UPDATES_SUBDIR), APK_FILE_NAME)

        fun apkUri(packageName: String): Uri =
            Uri.parse("content://${authority(packageName)}/$APK_FILE_NAME")
    }

    override fun onCreate(): Boolean = true

    private fun resolveVerifiedFile(uri: Uri): File {
        if (uri.lastPathSegment != APK_FILE_NAME || uri.pathSegments.size != 1) {
            throw FileNotFoundException("Disallowed update URI: $uri")
        }
        val ctx = context ?: throw FileNotFoundException("No context")
        val f = apkFile(ctx.cacheDir)
        if (!f.isFile || f.length() <= 0L) {
            throw FileNotFoundException("Update APK missing")
        }
        return f
    }

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") throw SecurityException("Read-only provider")
        val file = resolveVerifiedFile(uri)
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun getType(uri: Uri): String? =
        if (uri.lastPathSegment == APK_FILE_NAME && uri.pathSegments.size == 1) APK_MIME else null

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?,
    ): Cursor? {
        val file = try {
            resolveVerifiedFile(uri)
        } catch (_: FileNotFoundException) {
            return null
        }
        val cols = projection ?: arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
        val cursor = MatrixCursor(cols, 1)
        val row = Array<Any?>(cols.size) { i ->
            when (cols[i]) {
                OpenableColumns.DISPLAY_NAME -> file.name
                OpenableColumns.SIZE -> file.length()
                else -> null
            }
        }
        cursor.addRow(row)
        return cursor
    }

    override fun insert(uri: Uri, values: ContentValues?): Uri? = null
    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int = 0
    override fun update(
        uri: Uri,
        values: ContentValues?,
        selection: String?,
        selectionArgs: Array<out String>?,
    ): Int = 0
}
