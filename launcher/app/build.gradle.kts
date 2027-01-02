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

val bridgeLauncher = providers.gradleProperty("openstationBridgeLauncher").getOrElse("false")
require(bridgeLauncher == "true" || bridgeLauncher == "false") { "Expected -PopenstationBridgeLauncher=true or false" }

android {
    namespace = "com.openstation.launcher"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.openstation.launcher"
        minSdk = 23
        targetSdk = 28
        // A legacy service can coexist with the latest launcher. Both APKs must
        // use the same code so Android accepts either step as a replacement.
        versionCode = 146
        versionName = "2.0.56"
    }

    if (bridgeLauncher == "true") {
        // Omit large optional MP4 clips in the stage-1 bridge APK; full APK restores them via manifest-v2.json.
        sourceSets.getByName("main").res.setSrcDirs(emptyList<Any>())
        val fullRes = file("src/main/res")
        val bridgeRes = layout.buildDirectory.dir("generated/bridgeRes").get().asFile
        sourceSets.getByName("main").res.srcDir(bridgeRes)
        val prepareBridgeRes = tasks.register<Sync>("prepareBridgeRes") {
            from(fullRes) {
                exclude(
                    "raw/saver_earth.mp4",
                    "raw/saver_fireplace.mp4",
                    "raw/setup_ready.mp4",
                    "raw/setup_updated.mp4",
                    "raw/setup_welcome.mp4"
                )
            }
            into(bridgeRes)
        }
        tasks.matching { it.name == "preBuild" }.configureEach {
            dependsOn(prepareBridgeRes)
        }
    }

    buildFeatures {
        buildConfig = true
    }

    signingConfigs {
        getByName("debug") {
            enableV1Signing = true
            enableV2Signing = true
        }
        create("releaseOptional") {
            enableV1Signing = true
            enableV2Signing = true
            val ksPath = System.getenv("OPENSTATION_KEYSTORE_PATH")
                ?: keystoreProps.getProperty("storeFile")
            val ksFile = if (!ksPath.isNullOrBlank()) rootProject.file(ksPath) else null
            if (ksFile != null && ksFile.exists()) {
                storeFile = ksFile
                storePassword = System.getenv("OPENSTATION_KEYSTORE_PASS")
                    ?: keystoreProps.getProperty("storePassword")
                keyAlias = System.getenv("OPENSTATION_KEY_ALIAS")
                    ?: keystoreProps.getProperty("keyAlias")
                keyPassword = System.getenv("OPENSTATION_KEY_PASS")
                    ?: keystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            val relCfg = signingConfigs.getByName("releaseOptional")
            signingConfig = if (relCfg.storeFile != null) {
                relCfg
            } else {
                signingConfigs.getByName("debug")
            }
        }
    }

    lint {
        abortOnError = false
        checkReleaseBuilds = true
        disable += "ExpiredTargetSdkVersion"
    }

    compileOptions {
        isCoreLibraryDesugaringEnabled = true
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    testOptions {
        unitTests.isReturnDefaultValues = true
    }
}

dependencies {
    coreLibraryDesugaring("com.android.tools:desugar_jdk_libs:2.0.4")
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.json:json:20240303")
}

// First run always uses Rust. Only the optional screensaver can be disabled.
val rustSaver = providers.gradleProperty("openstationRustSaver").getOrElse("true")
require(rustSaver == "true" || rustSaver == "false") { "Expected -PopenstationRustSaver=true or false" }
run {
    val targets = mapOf(
        "arm64-v8a" to ("aarch64-linux-android" to "aarch64-linux-android23"),
        "armeabi-v7a" to ("armv7-linux-androideabi" to "armv7a-linux-androideabi23"),
        "x86_64" to ("x86_64-linux-android" to "x86_64-linux-android23")
    )
    val abis = providers.gradleProperty("openstationRustAbis").orNull
        ?.split(',')?.map { it.trim() }?.toSortedSet() ?: targets.keys
    require(abis.all { it in targets }) { "Expected ABI names from ${targets.keys}" }
    val ndk = System.getenv("ANDROID_NDK_HOME")?.let { file(it) }
        ?: androidComponents.sdkComponents.sdkDirectory.get().asFile.resolve("ndk/26.3.11579264")
    val clang = ndk.resolve("toolchains/llvm/prebuilt").listFiles().orEmpty()
        .flatMap { listOf(it.resolve("bin/clang.exe"), it.resolve("bin/clang")) }
        .firstOrNull { it.isFile } ?: error("Set ANDROID_NDK_HOME to an installed Android NDK")
    val rust = file("rust-saver/src/lib.rs")
    val bridge = file("rust-saver/saver_jni.c")
    val libs = layout.buildDirectory.dir("generated/saverJni/$rustSaver/${abis.joinToString("_")}").get().asFile
    android.sourceSets.getByName("main").jniLibs.srcDir(libs)
    abis.forEach { abi ->
        val (target, androidTarget) = targets.getValue(abi)
        val lib = libs.resolve("$abi/libopenstation_saver.so")
        // rustc links libcore, compiler builtins and the target's ABI support.
        // A bare object can lose the bounds checks' failure paths at link time.
        val link = tasks.register<Exec>("linkRustSaver_$abi") {
            inputs.files(bridge, fileTree("rust-saver/src") { include("**/*.rs") })
            inputs.file(file("../../daemon/rust/src/song_request.rs"))
            outputs.file(lib)
            // Rust embeds source locations for bounds checks even with symbols stripped.
            // Keep the build machine's path out of the APK and the resulting binary stable.
            workingDir(projectDir)
            doFirst { lib.parentFile.mkdirs() }
            commandLine("rustc", "--edition=2021", "--crate-name=openstation_saver",
                "--crate-type=cdylib", "--target", target, "-Copt-level=3", "-Cpanic=abort",
                "-Clto=fat", "-Ccodegen-units=1", "-Cstrip=symbols", "-Clinker=$clang",
                "-Clink-arg=--target=$androidTarget", "-Clink-arg=-fPIC", "-Clink-arg=-O2",
                "-Clink-arg=-Wl,--no-undefined,-z,max-page-size=16384",
                "-Clink-arg=${bridge.relativeTo(projectDir).invariantSeparatorsPath}",
                rust.relativeTo(projectDir).invariantSeparatorsPath, "-o", lib)
        }
        val setupRoot = file("rust-setup")
        val setupTarget = layout.buildDirectory.dir("setupCargo").get().asFile
        val setupLib = libs.resolve("$abi/libopenstation_setup.so")
        val setup = tasks.register<Exec>("linkRustSetup_$abi") {
            inputs.files(fileTree("rust-setup/src") { include("**/*.rs") },
                file("rust-setup/Cargo.toml"), file("rust-setup/Cargo.lock"),
                file("../../daemon/rust/src/setup/motion.rs"))
            outputs.file(setupLib)
            workingDir(setupRoot)
            environment("CARGO_ENCODED_RUSTFLAGS", listOf(
                "--remap-path-prefix=${System.getProperty("user.home")}=/rust",
                "--remap-path-prefix=${rootDir.parentFile.absolutePath}=/openstation"
            ).joinToString("\u001f"))
            commandLine("cargo", "rustc", "--locked", "--lib", "--target", target,
                "--release", "--target-dir", setupTarget.absolutePath,
                "--", "-C", "linker=$clang", "-C", "link-arg=--target=$androidTarget",
                "-C", "link-arg=-Wl,--no-undefined,-z,max-page-size=16384")
            doLast {
                setupLib.parentFile.mkdirs()
                setupTarget.resolve("$target/release/libopenstation_setup.so")
                    .copyTo(setupLib, overwrite = true)
            }
        }
        tasks.matching { it.name == "preBuild" }.configureEach {
            dependsOn(setup)
            if (rustSaver == "true") dependsOn(link)
        }
    }
}
