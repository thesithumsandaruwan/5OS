# Keep JNI entrypoints in NativeBridge
-keep class dev.fiveos.app.core.NativeBridge {
    native <methods>;
}

# Keep AVF reflection targets & engine classes
-keep class dev.fiveos.app.engines.** { *; }
-dontwarn android.system.virtualmachine.**
