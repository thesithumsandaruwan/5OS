# Keep JNI entrypoints in NativeBridge
-keep class dev.fiveos.app.core.NativeBridge {
    *;
}

# Keep serialized enum names & valueOf() used by ContainerStore JSON
-keep enum dev.fiveos.app.core.** {
    public static **[] values();
    public static ** valueOf(java.lang.String);
}

# Keep AVF reflection targets & engine classes
-keep class dev.fiveos.app.engines.** { *; }
-dontwarn android.system.virtualmachine.**
