plugins {
    id("com.android.application")
}

val stubProp = (project.findProperty("ps2AndroidStub")?.toString() ?: "OFF")
val cleanroomProp = (project.findProperty("ps2Cleanroom")?.toString()
    ?: if (stubProp.equals("ON", ignoreCase = true)) "OFF" else "ON")

android {
    namespace = "com.ac5recomp.android"
    compileSdk = 35
    ndkVersion = "27.3.13750724"

    defaultConfig {
        applicationId = "com.ac5recomp.android"
        minSdk = 29
        targetSdk = 35
        versionCode = 1
        versionName = "0.1.0-alpha"

        ndk {
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    "-DPS2_ANDROID_ASSETS_DIR=${projectDir}/src/main/assets",
                    "-DPS2_SDL3_DIR=${rootDir}/../third_party/SDL3",
                    "-DPS2_ANDROID_STUB=$stubProp",
                    "-DPS2_CLEANROOM=$cleanroomProp"
                )
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            isDebuggable = true
            signingConfig = signingConfigs.getByName("debug")
        }
        debug {
            isDebuggable = true
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildFeatures {
        buildConfig = true
    }

    androidResources {
        noCompress += listOf("bin", "spv")
    }

    sourceSets {
        getByName("main") {
            java.srcDirs(
                "src/main/java",
                "${rootDir}/../third_party/SDL3/android-project/app/src/main/java"
            )
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

tasks.configureEach {
    if (name == "mergeDebugAssets") {
        dependsOn("externalNativeBuildDebug")
    } else if (name == "mergeReleaseAssets") {
        dependsOn("externalNativeBuildRelease")
    }
}
