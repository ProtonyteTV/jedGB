# jedGB for Android

Not yet built or run: treat the first build as a test.

1. Install Android Studio with SDK 34, NDK 26.1.10909125 and CMake 3.22.1 (SDK Manager).
2. From the repository root, fetch SDL2:
   `git clone --depth 1 -b release-2.30.9 https://github.com/libsdl-org/SDL.git android/SDL2`
3. Open the `android` folder in Android Studio, let it sync (it offers to set up Gradle), and press Run.

Tap **Open ROM** to pick a game. It is copied into the app's storage, where its `.sav` and save states
are written too. Uninstalling the app deletes them.
