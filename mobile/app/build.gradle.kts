import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val keystorePropsFile = rootProject.file("keystore.properties")
val keystoreProps = Properties()
if (keystorePropsFile.exists()) {
    keystorePropsFile.inputStream().use { keystoreProps.load(it) }
}

android {
    namespace = "com.openstation.mobile"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.openstation.mobile"
        minSdk = 23
        targetSdk = 34
        versionCode = 25
        versionName = "1.0.5"
    }

    dependenciesInfo {
        includeInApk = false
        includeInBundle = false
    }

    signingConfigs {
        getByName("debug") {
            enableV1Signing = true
            enableV2Signing = true
            enableV3Signing = true
        }
        create("releaseOptional") {
            enableV1Signing = true
            enableV2Signing = true
            enableV3Signing = true
            val ksPath = System.getenv("OPENSTATION_MOBILE_KEYSTORE_PATH")
                ?: keystoreProps.getProperty("storeFile")
            val ksFile = if (!ksPath.isNullOrBlank()) rootProject.file(ksPath) else null
            if (ksFile != null && ksFile.exists()) {
                storeFile = ksFile
                storePassword = System.getenv("OPENSTATION_MOBILE_KEYSTORE_PASS")
                    ?: keystoreProps.getProperty("storePassword")
                keyAlias = System.getenv("OPENSTATION_MOBILE_KEY_ALIAS")
                    ?: keystoreProps.getProperty("keyAlias")
                keyPassword = System.getenv("OPENSTATION_MOBILE_KEY_PASS")
                    ?: keystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            val relCfg = signingConfigs.getByName("releaseOptional")
            signingConfig = if (relCfg.storeFile != null) relCfg else signingConfigs.getByName("debug")
        }
    }

    buildFeatures {
        buildConfig = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    sourceSets {
        getByName("main") {
            assets.srcDir(layout.buildDirectory.dir("generated/station_web_ui"))
        }
    }

    testOptions {
        unitTests.isReturnDefaultValues = true
    }

    packaging {
        resources {
            excludes += "META-INF/com/android/build/gradle/app-metadata.properties"
        }
    }

    lint {
        abortOnError = false
        checkReleaseBuilds = false
        disable += "ExpiredTargetSdkVersion"
    }
}

dependencies {
    // Native Android MediaSession is used instead of AndroidX Media3 on purpose:
    // the project has android.useAndroidX=false and must stay free of AndroidX.
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}

val syncStationWebUi by tasks.registering(Sync::class) {
    from(rootProject.file("../daemon/web_ui"))
    into(layout.buildDirectory.dir("generated/station_web_ui/web_ui"))
}

tasks.named("preBuild") {
    dependsOn(syncStationWebUi)
}
