namespace = "sihd.gps.demo"
native_activity = False
# android 12 ignores a request of the precise location without the approximate one
permissions = ["android.permission.ACCESS_FINE_LOCATION", "android.permission.ACCESS_COARSE_LOCATION"]
