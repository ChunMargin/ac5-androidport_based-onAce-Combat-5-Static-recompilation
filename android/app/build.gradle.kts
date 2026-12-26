/*
 * Copyright (c) 2026 Noe Marley Ginting
 * SPDX-License-Identifier: Apache-2.0
 */

plugins {
    id("com.android.application")
}

val stubProp = (project.findProperty("ps2AndroidStub")?.toString() ?: "OFF")
val cleanroomProp = (project.findProperty("ps2Cleanroom")?.toString()
    ?: if (stubProp.equals("ON", ignoreCase = true)) "OFF" else "ON")
val appVersionCode = (project.findProperty("ps2VersionCode")?.toString()
    ?: System.getenv("AC5_VERSION_CODE"))?.toIntOrNull() ?: 4
val appVersionName = project.findProperty("ps2VersionName")?.toString()
    ?: System.getenv("AC5_VERSION_NAME")
    ?: "0.3.1"

val ksPath = project.findProperty("androidKeystorePath")?.toString()
    ?: System.getenv("ANDROID_KEYSTORE_PATH")
val ksStorePassword = project.findProperty("androidKeystorePassword")?.toString()
    ?: System.getenv("ANDROID_KEYSTORE_PASSWORD")
val ksAlias = project.findProperty("androidKeyAlias")?.toString()
    ?: System.getenv("ANDROID_KEY_ALIAS")
val ksKeyPassword = project.findProperty("androidKeyPassword")?.toString()
    ?: System.getenv("ANDROID_KEY_PASSWORD")
val hasReleaseKeystore = !ksPath.isNullOrBlank() &&
    !ksStorePassword.isNullOrBlank() &&
    !ksAlias.isNullOrBlank() &&
    !ksKeyPassword.isNullOrBlank() &&
    file(ksPath).exists()

android {
    namespace = "com.aeroee.android"
    compileSdk = 35
    ndkVersion = "27.3.13750724"

    defaultConfig {
        applicationId = "com.aeroee.android"
        minSdk = 29
        targetSdk = 35
        versionCode = appVersionCode
        versionName = appVersionName

        ndk {
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    "-DPS2_ANDROID_ASSETS_DIR=${projectDir}/src/main/assets",
                    "-DPS2_SDL3_DIR=${rootDir}/../third_party/SDL3",
                    "-DPS2_LIBCHDR_DIR=${rootDir}/../third_party/libchdr",
                    "-DPS2_ANDROID_STUB=$stubProp",
                    "-DPS2_CLEANROOM=$cleanroomProp"
                )
            }
        }
    }

    signingConfigs {
        if (hasReleaseKeystore) {
            create("release") {
                storeFile = file(ksPath!!)
                storePassword = ksStorePassword
                keyAlias = ksAlias
                keyPassword = ksKeyPassword
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            isDebuggable = false
            buildConfigField("boolean", "AGENT_ENABLED", "false")
            signingConfig = if (hasReleaseKeystore) {
                signingConfigs.getByName("release")
            } else {
                signingConfigs.getByName("debug")
            }
        }
        create("benchmark") {
            initWith(getByName("release"))
            isDebuggable = false
            buildConfigField("boolean", "AGENT_ENABLED", "true")
            signingConfig = signingConfigs.getByName("debug")
            matchingFallbacks += listOf("release")
        }
        debug {
            isDebuggable = true
            buildConfigField("boolean", "AGENT_ENABLED", "true")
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
    } else if (name == "mergeBenchmarkAssets") {
        dependsOn("externalNativeBuildBenchmark")
    } else if (name == "mergeReleaseAssets") {
        dependsOn("externalNativeBuildRelease")
    }
}
