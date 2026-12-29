/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
import groovy.json.JsonOutput
import java.io.File
import java.security.MessageDigest
import javax.inject.Inject
import javax.xml.parsers.DocumentBuilderFactory
import org.gradle.process.ExecOperations

buildscript {
    dependencies {
        // Match the Kotlin tooling used with this AGP by the upstream SDK.
        classpath("org.jetbrains.kotlin:kotlin-gradle-plugin:2.4.21")
    }
}

plugins {
    id("com.android.application") version "9.5.3"
}

val abis = mapOf(
    "arm64-v8a" to Triple("aarch64-linux-android", "aarch64", "aarch64"),
    "armeabi-v7a" to Triple("armv7a-linux-androideabi", "arm", "armv7a"),
    "x86" to Triple("i686-linux-android", "x86", "i686"),
    "x86_64" to Triple("x86_64-linux-android", "x86_64", "x86_64"),
)
val targetAbi = providers.gradleProperty("abi").orElse("arm64-v8a").get()
val (triple, cpuFamily, targetCpu) = abis[targetAbi] ?: error("Unsupported Android ABI: $targetAbi")
val minAndroidApi = 23

android {
    namespace = "org.fcitx.fcitx5.android.plugin.trongdong"
    compileSdk = 36
    buildToolsVersion = "36.1.0"
    ndkVersion = "28.0.13004108"
    defaultConfig {
        applicationId = namespace
        minSdk = minAndroidApi
        targetSdk = 36
        versionCode = 112
        versionName = "0.1.0"
        ndk { abiFilters.add(targetAbi) }
    }
    // Fcitx finds the plugin through ApplicationInfo.nativeLibraryDir.
    packaging { jniLibs.useLegacyPackaging = true }
}

// The Java activity has no Kotlin runtime dependency.
configurations.configureEach {
    if (name.endsWith("RuntimeClasspath")) {
        for (module in listOf("kotlin-stdlib", "kotlin-stdlib-jdk7", "kotlin-stdlib-jdk8"))
            exclude(group = "org.jetbrains.kotlin", module = module)
    }
}

abstract class BuildNativeAddon : DefaultTask() {
    @get:Inject protected abstract val commands: ExecOperations
    @get:Internal abstract val sourceRoot: DirectoryProperty
    @get:InputFiles @get:PathSensitive(PathSensitivity.RELATIVE)
    abstract val nativeInputs: ConfigurableFileCollection
    @get:InputDirectory @get:PathSensitive(PathSensitivity.ABSOLUTE)
    abstract val prefab: DirectoryProperty
    @get:InputDirectory @get:PathSensitive(PathSensitivity.ABSOLUTE)
    abstract val ndk: DirectoryProperty
    @get:Input abstract val abi: Property<String>
    @get:Input abstract val target: Property<String>
    @get:Input abstract val family: Property<String>
    @get:Input abstract val cpu: Property<String>
    @get:Input abstract val api: Property<Int>
    @get:LocalState abstract val mesonState: DirectoryProperty
    @get:OutputDirectory abstract val jniLibs: DirectoryProperty
    @get:OutputDirectory abstract val assets: DirectoryProperty
    @get:OutputDirectory abstract val resources: DirectoryProperty

    private fun meson(vararg arguments: String) {
        commands.exec { commandLine("meson", *arguments) }.assertNormalExitValue()
    }

    private fun quoted(value: String) = "'" + value.replace("\\", "\\\\").replace("'", "\\'") + "'"

    @TaskAction
    fun build() {
        val root = sourceRoot.get().asFile
        val sdk = prefab.get().asFile
        val abiName = abi.get()
        val host = when {
            System.getProperty("os.name").startsWith("Linux") -> "linux-x86_64"
            System.getProperty("os.name").startsWith("Mac") -> "darwin-x86_64"
            else -> error("Build the Android addon on Linux or macOS.")
        }
        val bin = ndk.get().asFile.resolve("toolchains/llvm/prebuilt/$host/bin")
        val compiler = target.get() + api.get()
        check(bin.resolve(compiler + "-clang++").canExecute()) { "Android NDK compiler not found in $bin" }
        for (module in listOf("Core", "Config", "Utils")) {
            val lib = sdk.resolve("modules/Fcitx5$module/libs/android.$abiName/libFcitx5$module.so")
            check(lib.isFile) { "Fcitx5 Prefab SDK is missing $lib" }
        }
        val work = mesonState.get().asFile.apply { mkdirs() }
        val cross = work.resolve("android.ini")
        val crossText = """
            [binaries]
            c = ${quoted(bin.resolve(compiler + "-clang").path)}
            cpp = ${quoted(bin.resolve(compiler + "-clang++").path)}
            ar = ${quoted(bin.resolve("llvm-ar").path)}
            strip = ${quoted(bin.resolve("llvm-strip").path)}

            [host_machine]
            system = 'android'
            cpu_family = ${quoted(family.get())}
            cpu = ${quoted(cpu.get())}
            endian = 'little'

            [properties]
            needs_exe_wrapper = true
            fcitx_android_prefab = ${quoted(sdk.path)}
            android_abi = ${quoted(abiName)}
        """.trimIndent() + "\n"

        val build = work.resolve("meson")
        val configured = build.resolve("meson-private/coredata.dat").exists()
        val reconfigure = when {
            !configured -> emptyList()
            cross.exists() && cross.readText() == crossText -> listOf("--reconfigure")
            else -> listOf("--wipe")
        }
        if (!cross.exists() || cross.readText() != crossText) cross.writeText(crossText)
        meson("setup", *reconfigure.toTypedArray(), build.path, root.path, "--cross-file", cross.path,
            "--prefix=/usr", "--libdir=lib", "--buildtype=minsize",
            "-Dfcitx5=enabled", "-Debpf=disabled", "-Ddictionary_gui=disabled")
        meson("compile", "-C", build.path, "trongdong")
        val staged = work.resolve("install").apply { deleteRecursively() }
        meson("install", "-C", build.path, "--no-rebuild", "--destdir", staged.path)

        jniLibs.get().asFile.apply {
            deleteRecursively()
            staged.resolve("usr/lib/fcitx5/libtrongdong.so")
                .copyTo(resolve("$abiName/libtrongdong.so"))
        }
        val data = assets.get().asFile.apply {
            deleteRecursively()
            staged.resolve("usr/share").copyRecursively(resolve("usr/share"), overwrite = true)
        }
        writeDescriptor(data)
        writeIcon(root.resolve("data/fcitx-trongdong.svg"),
            resources.get().asFile.resolve("drawable/ic_trongdong.xml"))
    }

    private fun digest(bytes: ByteArray) =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun writeDescriptor(data: File) {
        val files = data.walkTopDown().drop(1).associate { file ->
            file.relativeTo(data).invariantSeparatorsPath to if (file.isDirectory) "" else digest(file.readBytes())
        }.toSortedMap()
        val index = files.entries.joinToString { it.key + it.value }
        data.resolve("descriptor.json").writeText(JsonOutput.toJson(mapOf(
            "sha256" to digest(index.toByteArray(Charsets.UTF_8)), "files" to files)))
    }

    private fun writeIcon(svg: File, output: File) {
        val doc = DocumentBuilderFactory.newInstance().apply {
            setFeature("http://apache.org/xml/features/disallow-doctype-decl", true)
        }.newDocumentBuilder().parse(svg)
        val viewBox = doc.documentElement.getAttribute("viewBox").trim().split(Regex("\\s+"))
        val paths = doc.getElementsByTagName("path")
        check(viewBox.size == 4 && viewBox.take(2) == listOf("0", "0") && paths.length == 1) {
            "The shared icon must be one flattened path with a zero-origin viewBox."
        }
        val path = paths.item(0) as org.w3c.dom.Element
        check(path.attributes.length == 2 && path.hasAttribute("fill") && path.hasAttribute("d"))
        val width = viewBox[2].toFloat()
        val height = viewBox[3].toFloat()
        val fill = path.getAttribute("fill")
        val points = path.getAttribute("d")
        check(width > 0 && height > 0 && fill.matches(Regex("#[0-9a-fA-F]{6}")))
        check(points.matches(Regex("[MmLlHhVvCcSsQqTtAaZz0-9.,+Ee\\s-]+")))
        output.parentFile.mkdirs()
        output.writeText("""
            <vector xmlns:android="http://schemas.android.com/apk/res/android"
                android:width="48dp" android:height="48dp"
                android:viewportWidth="$width" android:viewportHeight="$height">
                <path android:fillColor="$fill" android:pathData="$points" />
            </vector>
        """.trimIndent() + "\n")
    }
}

val source = rootProject.layout.projectDirectory.dir("..")
val buildNativeAddon = tasks.register<BuildNativeAddon>("buildNativeAddon") {
    sourceRoot.set(source)
    nativeInputs.from(source.asFileTree.matching {
        include("meson.build", "meson_options.txt", "android/meson.build", "src/**", "data/**",
            "LICENSE", "licenses/**",
            "subprojects/*.wrap", "subprojects/packagefiles/**")
    })
    prefab.set(layout.dir(providers.gradleProperty("fcitxSdk").map(::file).orElse(
        providers.provider { error("Set -PfcitxSdk=/path/to/fcitx5/prefab (the host's native SDK).") })))
    ndk.set(androidComponents.sdkComponents.ndkDirectory)
    abi.set(targetAbi)
    target.set(triple)
    family.set(cpuFamily)
    cpu.set(targetCpu)
    api.set(minAndroidApi)
    mesonState.set(layout.buildDirectory.dir("meson-$targetAbi"))
    jniLibs.set(layout.buildDirectory.dir("generated/trongdong/jniLibs"))
    assets.set(layout.buildDirectory.dir("generated/trongdong/assets"))
    resources.set(layout.buildDirectory.dir("generated/trongdong/res"))
}

androidComponents.onVariants { variant ->
    variant.sources.jniLibs?.addGeneratedSourceDirectory(buildNativeAddon, BuildNativeAddon::jniLibs)
    variant.sources.assets?.addGeneratedSourceDirectory(buildNativeAddon, BuildNativeAddon::assets)
    variant.sources.res?.addGeneratedSourceDirectory(buildNativeAddon, BuildNativeAddon::resources)
}
