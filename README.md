# hololive-compat

A compatibility layer for running the iOS 16+ version of hololive Dreams on a jailbroken iOS or iPadOS 15 device.

The package installs a launch daemon that finds the hololive Dreams application, applies the required Mach-O compatibility rewrites, embeds `HoloCompat.dylib`, signs the modified binaries, and adds their code signatures to the jailbreak trust cache. The daemon watches `/var/containers/Bundle/Application`, so it runs again after the game is installed or updated.

## Requirements

### Build host

- macOS with Xcode or the Xcode Command Line Tools
- GNU Make
- An iPhoneOS SDK containing the iOS frameworks and Swift libraries used by the shim; iPhoneOS 15.5 is the tested SDK
- Standard macOS `codesign`, `ar`, and `tar` tools

### Device

- A jailbroken iOS or iPadOS 15 device
- hololive Dreams with bundle identifier `game.qualiarts.hololive.dreams.com`
- `ldid`
- AppSync Unified is recommended

Both rootless and rootful jailbreak packages are supported. Use the package matching the device's jailbreak layout.

## Build

Run the following commands from this directory:

```sh
make clean
make package
```
```text
build/moe.oshino.hololive-compat_0.0.1_iphoneos-arm64.deb  # rootless
build/moe.oshino.hololive-compat_0.0.1_iphoneos-arm.deb    # rootful
```

The Makefile normally uses the SDK selected by `xcrun --sdk iphoneos`. To use a specific extracted SDK, pass its absolute path explicitly:

```sh
make clean
make package IOS_SDK=/absolute/path/to/iPhoneOS15.5.sdk
```

Use `make clean` to remove all generated binaries, package staging directories, and `.deb` files.

## Install and use

Force-close hololive Dreams before installing the package. You may install the matching `.deb` through a jailbreak package manager or with `dpkg` over SSH.

### Rootless jailbreak

```sh
scp build/moe.oshino.hololive-compat_0.0.1_iphoneos-arm64.deb root@DEVICE_IP:/var/jb/tmp/
ssh root@DEVICE_IP /var/jb/usr/bin/dpkg -i /var/jb/tmp/moe.oshino.hololive-compat_0.0.1_iphoneos-arm64.deb
```

### Rootful jailbreak

```sh
scp build/moe.oshino.hololive-compat_0.0.1_iphoneos-arm.deb root@DEVICE_IP:/tmp/
ssh root@DEVICE_IP /usr/bin/dpkg -i /tmp/moe.oshino.hololive-compat_0.0.1_iphoneos-arm.deb
```

## Uninstall

Rootless:

```sh
/var/jb/usr/bin/dpkg -r moe.oshino.hololive-compat
```

Rootful:

```sh
/usr/bin/dpkg -r moe.oshino.hololive-compat
```

Removing the package stops automatic future patching but does not reconstruct binaries already modified inside the current application bundle.
Reinstall or update hololive Dreams to restore an original application bundle.

## Compatibility notes

- The patcher is specific to hololive Dreams and only scans the expected bundle identifier.
- The StoreKit `Product.priceFormatStyle` fallback currently formats prices using a USD decimal currency style.
- A future game update may introduce additional iOS 16 APIs. If that happens, inspect the compatibility log and a fresh device crash report before extending the patcher.
