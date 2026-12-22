# jedGB for iOS

Not yet built or run: treat the first build as a test. Needs a Mac with Xcode and CMake.

    cmake -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS
    open build-ios/jedGB.xcodeproj

In Xcode choose the `jedGB` target, set your signing team, pick a device or simulator and press Run.
The first configure downloads SDL2 from GitHub.

Tap **Open ROM** to pick a game. It is copied into the app's Documents folder (visible in the Files
app), where its `.sav` and save states are written too.
