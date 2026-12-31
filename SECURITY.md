# Security

## Reporting a problem

Please report a security problem privately: open the **Security** tab of this repository and choose **Report a vulnerability**. If that button is missing, open an issue that says only that you have found a security problem, without any details, and a private way to talk will be set up.

Include the version or commit, the macOS version, the Mac, and the smallest program or file that shows the problem. Please do not attach commercial games or apps; their name and version is enough.

Only the latest release gets fixes.

## What 32Silicon protects, and what it does not

**32Silicon is not a sandbox.** A 32-bit program that runs under it can do whatever you can do: read and change your files, use the network and start other programs. Run only programs that you would have trusted on an old Mac.

- **Old programs keep their old holes.** A browser from 2010 is as unsafe today as it was the day its updates stopped, and so are the libraries that old programs bring along, such as OpenSSL. Do not open untrusted websites, documents or multiplayer servers with them.
- **Some protections are weaker than in a current app.** 32-bit programs load at fixed addresses, and memory that a program marks as data is not always kept from being run as code.
- **macOS's own privacy prompts still apply,** for example for the camera, the microphone and your Documents folder. They name the app that you exported or patched, or 32Silicon.
- **Preferences are kept apart.** Settings of 32-bit programs go to `~/Library/Application Support/32Silicon/Preferences`, not to macOS's own preferences.

These count as security problems in 32Silicon:

- a file or a network message that harms a program under 32Silicon when it would have been harmless to the same program on 32-bit macOS;
- a way for a program to get rights that you do not have, for example through the **Installers** tab;
- `install.sh` or a build script running something other than what this repository says.

A 32-bit program doing harm with your own rights does not count.

## What it changes on your Mac

- **Installing.** The app from the releases page changes nothing until you patch, export or install something with it. `install.sh` builds the app on your Mac from this source and copies it to your Applications folder. It never asks for an administrator password. It downloads the projects listed in [THIRD-PARTY.md](THIRD-PARTY.md) from GitHub, at fixed versions.
- **Signing.** The app and everything it exports are signed ad hoc and are not notarized by Apple, so macOS asks you to allow a downloaded copy the first time. Games that 32Silicon patches or exports are signed on your Mac and open without that step.
- **Steam games** are changed in place. The original is kept beside each one as `NAME.app.bak`, and **Restore** puts it back. 32Silicon never sees your Steam sign-in: Steam itself starts the game and checks that you own it.
- **Installers** unpacks old installer packages without running their scripts. It asks for an administrator password, in macOS's own dialog, only when a file has to go where your account cannot write.
- **Network.** When you open the app, at most once a day, it asks GitHub for the newest release and its notes. The request says nothing about you or your Mac, but GitHub sees the network address it comes from, as with any page. You can switch this off in **Settings**. The new version itself is downloaded only when you press **Update**: the file must match the checksum that GitHub gives for it, and the app that it replaces goes to the Trash. 32Silicon sends nothing else. The programs it runs may use the network as they always did.
- **Diagnostics.** **Save Diagnostics…** writes a `.zip` that you can attach to an issue. Your home folder's path is replaced with `~`. Look through it first: program names and program output are in it.
