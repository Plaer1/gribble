// Gribble Android app module.
// Native network filtering from LibFetch. Pages use Android WebView.
// UI: Jetpack Compose, adaptive phone/tablet chrome per UI/Mobile/Design/MobileDesign.md.

import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

val localProps = Properties().apply {
    val f = rootProject.file("local.properties")
    if (f.exists()) f.inputStream().use { load(it) }
}

val gribbleNdkVersion: String =
    (System.getenv("ANDROID_NDK_VERSION") ?: localProps.getProperty("ndk.version"))
        ?: (project.findProperty("gribble.ndkVersion") as String? ?: "27.2.12479018")
val playDistribution = providers.gradleProperty("gribble.play").map { it.toBooleanStrict() }.getOrElse(false)
val kitchenPack = providers.gradleProperty("gribble.kitchen").orNull
val twemojiOnly = playDistribution && kitchenPack == null
if (playDistribution) {
    require(!providers.gradleProperty("gribble.runtime").isPresent) {
        "The Play candidate uses WebView only."
    }
}
val torrentDeps = providers.gradleProperty("gribble.torrentDeps").orNull?.let { file(it) }
    ?: rootProject.file("../../../Build/torrent-deps/installed/arm64-android")
val gribbleMinSdk: Int =
    (project.findProperty("gribble.minSdk") as String? ?: "35").toInt()

android {
    namespace = "org.gribble.browser"
    compileSdk = 36
    ndkVersion = gribbleNdkVersion

    defaultConfig {
        applicationId = "org.gribble.browser"
        minSdk = gribbleMinSdk
        targetSdk = 36
        versionCode = if (playDistribution && kitchenPack != null) 10105 else 10104
        buildConfigField("boolean", "TWEMOJI_ONLY", twemojiOnly.toString())
        testInstrumentationRunner = "org.gribble.browser.BrowserChecks"
        versionName = "0.1.1.2"

        ndk {
            // v1 ships one ABI only; matches Meta/CMake/vcpkg arm64-android triplets.
            abiFilters += listOf("arm64-v8a")
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++23")
                arguments += "-DGRIBBLE_TORRENT_DEPS=${torrentDeps.absolutePath}"
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }
    packaging {
        jniLibs.useLegacyPackaging = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
    }
}

dependencies {
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    val composeBom = platform("androidx.compose:compose-bom:2024.12.01")
    implementation(composeBom)
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-tooling-preview")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-extended")
    implementation("androidx.webkit:webkit:1.18.0")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    debugImplementation("androidx.compose.ui:ui-tooling")
}

// Share the desktop providers and scripts directly. Fail loudly on catalog drift.
val desktop = rootProject.file("../../..")
val interfaceLocales by tasks.registering(Sync::class) {
    from(desktop.resolve("Base/res/ladybird/locales")) {
        include("zh-CN.json", "hi.json")
        into("locales")
    }
    into(layout.buildDirectory.dir("generated/gribbleLocales"))
}
android.sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/gribbleLocales"))
tasks.named("preBuild") { dependsOn(interfaceLocales) }

val torrentLicenses = torrentDeps.resolve("gribble-torrent-licenses")
android.sourceSets["main"].assets.srcDir(torrentLicenses)
val mobileAssets = layout.buildDirectory.dir("generated/gribbleAssets")
val exportGribble by tasks.registering {
    val catalog = desktop.resolve("Libraries/LibWebView/SearchEngine.cpp")
    val downloadNotice = desktop.resolve("Libraries/LibWebCommon/Rust/DOWNLOAD_MANAGER_NOTICE.txt")
    inputs.file(downloadNotice)
    val scripts = desktop.resolve("Base/res/ladybird/userscripts")
    val fonts = desktop.resolve("Base/res/ladybird/comic-clank")
    val languages = desktop.resolve("Base/res/ladybird/about-pages/settings/languages.js")
    inputs.files(catalog, languages, scripts, fonts.resolve("ComicClank-Medium.woff2"), fonts.resolve("OFL.txt"))
    outputs.dir(mobileAssets)
    doLast {
        val dir = mobileAssets.get().asFile
        dir.mkdirs()
        downloadNotice.copyTo(dir.resolve(downloadNotice.name), overwrite = true)
        val tags = languages.readLines().map { it.trim() }.filter { it.startsWith("language(\"") }.map {
            it.substringAfter('"').substringBefore('"')
        }
        check(tags.size >= 150 && tags.distinct().size == tags.size)
        check(tags.all { it.matches(Regex("[a-z]{2,3}(-[A-Za-z0-9]{2,8})*")) })
        dir.resolve("languages.txt").writeText(tags.joinToString("\n"))
        val providers = catalog.readLines().filter { ".query_url =" in it && ".name =" in it }
        check(providers.isNotEmpty())
        dir.resolve("search.tsv").writeText(providers.joinToString("\n") {
            val name = it.substringAfter(".name = \"").substringBefore('"')
            val url = it.substringAfter(".query_url = \"").substringBefore('"')
            check(name.isNotBlank() && url.startsWith("https://") && "%s" in url)
            val engineId = it.substringAfter(".id = \"").substringBefore('"')
            check(engineId.matches(Regex("builtin:[a-z0-9-]+")))
            val nickname = it.substringAfter(".nickname = \"").substringBefore('"')
            check(nickname.matches(Regex("[a-z0-9._-]{1,32}")))
            val suggest = if (".suggestions = SearchSuggestions" in it)
                it.substringAfter("SearchSuggestions { \"").substringBefore('"') else ""
            check(suggest.isEmpty() || (suggest.startsWith("https://") && "%s" in suggest))
            val format = if ("SearchSuggestionsFormat::DuckDuckGo" in it) "phrases" else "opensearch"
            "$name\t$url\t$nickname\t$suggest\t$format\t$engineId"
        })
        copy { from(fonts); include("ComicClank-Medium.woff2", "OFL.txt", "FONTLOG.txt"); into(dir) }
        copy { from(scripts); include("*.user.js", "*.user.css", "COPYING*"); into(dir) }
    }
}
android.sourceSets["main"].assets.srcDir(mobileAssets)
tasks.named("preBuild") { dependsOn(exportGribble) }

val webTools = desktop.resolve("Meta/Android/web")
val webAssets = layout.buildDirectory.dir("generated/gribbleAppearance")
val webInstall by tasks.registering(Exec::class) {
    workingDir(webTools)
    inputs.files(webTools.resolve("package.json"), webTools.resolve("package-lock.json"))
    outputs.dir(webTools.resolve("node_modules"))
    commandLine("npm", "ci", "--ignore-scripts", "--no-fund", "--no-audit")
}
val webBuild by tasks.registering(Exec::class) {
    dependsOn(webInstall)
    workingDir(webTools)
    inputs.files(fileTree(webTools) { exclude("node_modules/**") },
        desktop.resolve("UI/Qt/Theme.cpp"),
        desktop.resolve("Libraries/LibWebCommon/WebView/ColorTheme.h"),
        desktop.resolve("Libraries/LibWeb/ContentBlocking/CosmeticScripts.cpp"), desktop.resolve("Libraries/LibWebView/Settings.cpp"),
        desktop.resolve("Base/res/ladybird/about-pages"), desktop.resolve("Base/res/ladybird/dark-appearance"), desktop.resolve("Base/res/ladybird/content-blocking"),
        desktop.resolve("Libraries/LibFetch/Rust/vendor/adblock-0.14.0/src/url_parser/public_suffix_list.dat"))
    outputs.dir(webAssets)
    inputs.property("twemojiOnly", twemojiOnly)
    commandLine("node", "build.mjs", webAssets.get().asFile.absolutePath, if (twemojiOnly) "twemoji" else "standard")
}
android.sourceSets["main"].assets.srcDir(webAssets)
tasks.named("preBuild") { dependsOn(webBuild) }

// Keep the desktop media fixture out of the browser APK.
val mediaFixture by tasks.registering(Sync::class) {
    from(desktop.resolve("Tests/LibWeb/Assets/red-with-second-in-gray-64x36.webm"))
    into(layout.buildDirectory.dir("generated/testMedia"))
}
android.sourceSets["androidTest"].assets.srcDir(layout.buildDirectory.dir("generated/testMedia"))
tasks.matching {
    it.name.endsWith("AndroidTestAssets") && it.name.startsWith("merge") ||
        it.name.contains("AndroidTest") && it.name.contains("lint",ignoreCase=true)
}.configureEach { dependsOn(mediaFixture) }

// A staged Gribble engine enables the private desktop settings activity.
val rendererSources = rootProject.file("../renderer-test")
android.sourceSets["main"].java.srcDir(rendererSources)
android.buildFeatures.buildConfig = true
val rendererRuntime = providers.gradleProperty("gribble.runtime").orNull
android.defaultConfig.buildConfigField("boolean", "HAS_RENDERER", (rendererRuntime != null).toString())
if (rendererRuntime != null) {
    val runtime = file(rendererRuntime)
    val output = layout.buildDirectory.dir("generated/desktopRuntime")
    val bundleRenderer by tasks.registering(Exec::class) {
        inputs.dir(runtime)
        inputs.files(fileTree(desktop.resolve("Base/res/ladybird/about-pages")) {
            include("**/*.html", "**/*.js", "**/*.mjs", "**/*.css")
        })
        inputs.files(fileTree(desktop.resolve("Base/res/ladybird/locales")) { include("zh-CN.json", "hi.json") })
        inputs.files(fileTree(rendererSources) {
            include("android-*.js", "bundle.py", "settings-touch.css", "viewport.html")
        })
        outputs.dir(output)
        commandLine("python3", rendererSources.resolve("bundle.py"), runtime, output.get().asFile, "--browser")
    }
    android.sourceSets["main"].assets.srcDir(output.map { it.dir("assets") })
    android.sourceSets["main"].jniLibs.srcDir(output.map { it.dir("jniLibs") })
    android.packaging.jniLibs.keepDebugSymbols += "**/libladybird-*.so"
    tasks.named("preBuild") { dependsOn(bundleRenderer) }
}

// Optional desktop artwork. Leave the normal build independent of a local installation.
kitchenPack?.let { path ->
    val pack = file(path)
    val stage = rendererSources.resolve("stage-kitchen.py")
    val artwork = layout.buildDirectory.dir("generated/kitchenArtwork")
    val stageKitchen by tasks.registering(Exec::class) {
        inputs.files(pack, stage)
        outputs.dir(artwork)
        commandLine("python3", stage, pack, artwork.get().asFile)
    }
    android.androidResources.noCompress += "pack"
    android.sourceSets["main"].assets.srcDir(artwork)
    tasks.named("preBuild") { dependsOn(stageKitchen) }
}
