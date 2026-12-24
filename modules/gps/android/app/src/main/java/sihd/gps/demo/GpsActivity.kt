package __SBT_NAMESPACE__

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.location.LocationManager
import android.os.Bundle
import android.os.Process
import android.widget.Toast

class GpsActivity : Activity() {
    private val permissionRequest = 1

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // a recreated activity still receives the pending permission result
        if (savedInstanceState != null) {
            return
        }
        // the terminal runs main() once per process: a new pipe needs a new process
        if (TerminalActivity.nativeMainCalled) {
            if (NmeaSource.feeding()) {
                startActivity(terminalIntent().addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT))
                finish()
            } else {
                startActivity(intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
                Process.killProcess(Process.myPid())
            }
            return
        }
        if (granted()) {
            startTerminal()
        } else {
            requestPermissions(
                arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION),
                permissionRequest,
            )
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == permissionRequest && granted()) {
            startTerminal()
        } else {
            refuse("The precise location permission is required")
        }
    }

    private fun granted() =
        checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED

    private fun startTerminal() {
        val locations = getSystemService(LocationManager::class.java)
        if (!locations.allProviders.contains(LocationManager.GPS_PROVIDER)) {
            refuse("This device has no GPS receiver")
            return
        }
        if (!locations.isProviderEnabled(LocationManager.GPS_PROVIDER)) {
            Toast.makeText(this, "Location is turned off: enable it to get fixes", Toast.LENGTH_LONG).show()
        }
        val args = "--nmea-fd ${NmeaSource.start(this)}"
        startActivity(terminalIntent().addFlags(Intent.FLAG_ACTIVITY_CLEAR_TASK).putExtra("restart_args", args))
        finish()
    }

    private fun refuse(reason: String) {
        Toast.makeText(this, reason, Toast.LENGTH_LONG).show()
        finish()
    }

    private fun terminalIntent() = Intent(this, TerminalActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
}
