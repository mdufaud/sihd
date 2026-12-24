package __SBT_NAMESPACE__

import android.annotation.SuppressLint
import android.content.Context
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.location.OnNmeaMessageListener
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.ParcelFileDescriptor
import android.system.ErrnoException
import android.system.Os
import java.io.IOException
import java.io.OutputStream

// writes the NMEA sentences of the GNSS receiver to a pipe read by the native program
object NmeaSource : OnNmeaMessageListener, LocationListener {
    private var manager: LocationManager? = null
    private var thread: HandlerThread? = null
    private var output: OutputStream? = null
    private var readFd = -1
    private var readLink: String? = null

    // the native program closes the detached descriptor when it ends
    fun feeding() = readFd >= 0 && link(readFd) == readLink

    // returns the read end of the pipe, owned by the caller
    @SuppressLint("MissingPermission")
    @Suppress("DEPRECATION")
    fun start(context: Context): Int {
        stop()
        val locations = context.applicationContext.getSystemService(LocationManager::class.java)
        val (read, write) = ParcelFileDescriptor.createPipe()
        // a full pipe blocks this thread, never the main one
        val worker = HandlerThread("nmea").apply { start() }
        manager = locations
        thread = worker
        output = ParcelFileDescriptor.AutoCloseOutputStream(write)
        try {
            locations.addNmeaListener(this, Handler(worker.looper))
            // the receiver only runs while a location is requested
            locations.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000L, 0f, this, worker.looper)
        } catch (e: RuntimeException) {
            read.close()
            stop()
            throw e
        }
        readFd = read.detachFd()
        readLink = link(readFd)
        return readFd
    }

    fun stop() {
        manager?.removeNmeaListener(this)
        manager?.removeUpdates(this)
        manager = null
        thread?.quitSafely()
        thread = null
        try {
            output?.close()
        } catch (_: IOException) {
        }
        output = null
    }

    override fun onNmeaMessage(message: String, timestamp: Long) {
        // the reference does not tell how a sentence ends: exactly one newline is written
        val line = message.trimEnd('\r', '\n', '\u0000') + "\n"
        try {
            output?.write(line.toByteArray(Charsets.US_ASCII))
        } catch (_: IOException) {
            // the reader is gone, android ignores SIGPIPE
            stop()
        }
    }

    // abstract before android 11: each one must be implemented
    override fun onLocationChanged(location: Location) {}

    override fun onProviderEnabled(provider: String) {}

    override fun onProviderDisabled(provider: String) {}

    @Deprecated("Deprecated in Java")
    override fun onStatusChanged(provider: String?, status: Int, extras: Bundle?) {}

    private fun link(fd: Int): String? = try {
        Os.readlink("/proc/self/fd/$fd")
    } catch (_: ErrnoException) {
        null
    }
}
