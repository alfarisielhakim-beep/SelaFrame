# SelaFrame

[Baca dalam Bahasa Indonesia](README.id.md)

SelaFrame adds generated frames between the frames of an Android game, so motion looks smoother. It records one game and draws the result over it. The game itself is not changed and does not run faster.

<img src=".github/images/x2-en.svg" width="880" alt="The game draws 60 frames a second. With x2 a green, generated frame is shown between every two of them, up to 120 a second.">

**[Download the APK](https://github.com/alfarisielhakim-beep/selaframe/releases)** for Android 14 or newer. This is Beta 1. It has been tested on one phone, a Samsung Galaxy A35, so reports from other phones are what it needs most.

> [!WARNING]
> **Your game account may be at risk.** Online games can treat overlays or accessibility services as suspicious. SelaFrame does not change game files, does not inject code and does not hide from anti-cheat, but nobody can promise that your account is safe. Touch delay also goes up, so it does not suit competitive games.

<p>
<img src=".github/images/intro-en.png" width="32%" alt="First screen of the introduction: game motion looks smoother">
<img src=".github/images/main-en.png" width="32%" alt="Main screen with the modes x2, Lock 60 and Lock 40, five resolutions and the Start button">
<img src=".github/images/advanced-en.png" width="32%" alt="Advanced screen with Copy report, Test tools and the volume key shortcut">
</p>

## Will it work on my phone?

SelaFrame checks this when you open it. It needs:

- Android 14 or newer, and a screen capture dialog that offers **A single app**. Some phones, such as one with the first release of Android 14, only offer the entire screen. SelaFrame cannot run there.
- A 64-bit ARM phone with Vulkan and `VK_GOOGLE_display_timing`.
- A GPU with time to spare while the game runs. If the game already uses all of it, SelaFrame makes things worse.

## Install

1. Download the APK from the [releases page](https://github.com/alfarisielhakim-beep/selaframe/releases) and open it.
2. Open SelaFrame and follow the introduction. It takes you to the accessibility settings, where you turn on **SelaFrame**. The service is only used to draw over the game.
3. If Android says the setting is restricted, open the app info of SelaFrame, tap the three-dot menu, choose **Allow restricted settings**, and turn the service on again.

## Play

1. Close scrcpy, screen recorders and screen sharing. Android runs only one screen capture at a time.
2. Open the game and wait until it has loaded. Some games, such as Mobile Legends, start in one window and continue in another.
3. Go back to SelaFrame, choose a mode and tap **Start**. In the Android dialog choose **A single app**, then the game.
4. To stop, use the app, the notification, or the volume key shortcut that you can set up in **Advanced**.

| Mode | What it does | When to use it |
|---|---|---|
| **x2** | Shows one generated frame between every two real ones | The game holds a steady rate, for example 60 on a 120 Hz screen |
| **Lock 60** | Shows a picture every 1/60 s, even when the game drops below that | The game runs at 20 to 50 fps and goes up and down |
| **Lock 40** | The same at 40 a second | Lock 60 is too heavy for the phone |

Start with resolution **432p**. A lower one is lighter and blurrier. 1080p is only for fast phones.

With **Show fps on screen** you see two numbers, such as `60/118`: the frames of the game and the frames on the screen. The dot next to them is green while frames are added, gray during a rest and red when frame generation is off. If more than half of the added frames come too late for 10 seconds, SelaFrame rests and tries again later.

## What was measured

Everything below comes from one Samsung Galaxy A35 (Mali-G68, Android 17, 60/120 Hz screen) with the display lowered to 540p. The scenes differ, so the rows are not a comparison of modes.

| Game | Mode | Length | Game fps | Shown fps | Capture to screen, median |
|---|---|---|---|---|---|
| Mobile Legends | x2, 540p | 20 s | about 60 | 115 to 120 | 47 ms |
| Mobile Legends | Lock 40, 540p | 38 s | about 60 | 39 to 40 | 81 ms |
| Silver Palace, light scenes | x2, 432p | 2 min 52 s | 30 | 54 to 60 | 81 ms for the whole session |
| Silver Palace, heavy scenes | x2, 432p | same session | 24 to 29 | 37 to 57 | 85 to 100 ms |

<details>
<summary>More numbers</summary>

**Silver Palace, Lock 60, 540p, 4 min.** 88% of the 60 fps slots were filled over the whole session, loading screens included. In the heaviest 10 seconds the game fell to 15 fps and about 63% were filled. Median capture to screen: 106 ms. In a second session of 67 s, all in a scene where the game ran at 22 to 30 fps, 92% were filled and the median rose to 146 ms.

**Silver Palace, x2 switched on and off every 10 s, 360p, 4 min 38 s, warm phone.** Median time between shown frames: 16.7 ms on, 33.3 ms off. 2552 generated frames were sent to the screen, 576 more came too late (18%).

**GPU time of the engine for one frame, without a game, two runs:**

| Frame size | Median |
|---|---|
| 1560x720 | 5.30 and 4.74 ms |
| 1170x540 | 2.94 and 3.44 ms |
| 936x432 | 1.94 and 2.05 ms |
| 780x360 | 1.69 and 1.59 ms |

</details>

**Not tested yet:** phones with a Snapdragon chip, x2 at 60 fps on a hot phone or in a long fight, Lock 40 with a game below 40 fps, 720p and 1080p in a game, the Quick Settings tile on a phone, touches with several fingers, and the automatic rest, which has only passed tests on a PC.

## Privacy

SelaFrame has no internet permission, so it cannot send anything. There are no ads and no tracking. Captured frames stay in memory and are never saved. The accessibility service does not read the screen or what you type.

## Report a problem

Open **Advanced**, tap **Copy report**, and read it before you paste it into a [new issue](https://github.com/alfarisielhakim-beep/selaframe/issues). Add your phone model, the game and what happened. Leave out anything about your game account.

## Build it yourself

You need JDK 17, the Android SDK (`compileSdk 36`, build-tools 35.0.0), NDK 28.2.13676358 and CMake 3.31.6.

```bash
./gradlew testDebugUnitTest lintDebug assembleRelease
```

On Windows, `tools\release.ps1 -Out <new folder>` also checks the permissions, writes a SHA-256 file and exports the source. Add `-Keystore` and `-Alias` to sign the APK with your own key.

The app is written in Kotlin, the engine in C++ with Vulkan compute shaders. It contains no code or shaders from Lossless Scaling.

## License

[GPL-3.0](LICENSE). You may use, change and share it, as long as your version stays open under the same license.
