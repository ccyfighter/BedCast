plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val keystorePass = System.getenv("KEYSTORE_PASS")
val keyPass = System.getenv("KEY_PASS")
val hasReleaseSigning = file("release.jks").exists() &&
    !keystorePass.isNullOrBlank() && !keyPass.isNullOrBlank()

android {
    namespace = "com.bedcast.app"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.bedcast.app"
        minSdk = 26
        targetSdk = 34
        versionCode = 1
        versionName = "1.0"
    }

    signingConfigs {
        create("release") {
            if (hasReleaseSigning) {
                storeFile = file("release.jks")
                storePassword = keystorePass!!
                keyAlias = System.getenv("KEY_ALIAS") ?: "bedcast"
                keyPassword = keyPass!!
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = if (hasReleaseSigning) {
                signingConfigs.getByName("release")
            } else {
                signingConfigs.getByName("debug")
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("com.google.android.material:material:1.12.0")
}
