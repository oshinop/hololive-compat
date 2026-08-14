# hololive-compat

A compatibility layer for running the iOS 16+ version of hololive Dreams on a jailbroken iOS or iPadOS 15 device.

The package installs a launch daemon that finds hololive Dreams, applies the required Mach-O compatibility rewrites, and embeds `HoloCompat.dylib`. AppSync Unified supplies the signing bypass for ordinary app installations. For a TrollStore-installed copy, the daemon patches an APFS-cloned staging bundle and sends it back through TrollStore for a fresh CoreTrust signature before replacing the live bundle. It watches `/var/containers/Bundle/Application` and also scans every 30 seconds, so both new containers and in-place TrollStore updates are handled automatically.

## Requirements

### Build host

- macOS with Xcode or the Xcode Command Line Tools
- GNU Make
- An iPhoneOS SDK containing the iOS frameworks and Swift libraries used by the shim; iPhoneOS 15.5 is the tested SDK
- Standard macOS `codesign`, `ar`, and `tar` tools

### Device

- A jailbroken iOS or iPadOS 15 device
- hololive Dreams with bundle identifier `game.qualiarts.hololive.dreams.com`
- AppSync Unified
- `zip`
- TrollStore 2 when hololive Dreams is installed through TrollStore

Both rootless and rootful jailbreak packages are supported. Use the package matching the device's jailbreak layout.

## Build

Run the following commands from this directory:

```sh
make clean
make package
```
```text
build/moe.oshino.hololive-compat_0.0.3_iphoneos-arm64.deb  # rootless
build/moe.oshino.hololive-compat_0.0.3_iphoneos-arm.deb    # rootful
```

The Makefile normally uses the SDK selected by `xcrun --sdk iphoneos`. To use a specific extracted SDK, pass its absolute path explicitly:

```sh
make clean
make package IOS_SDK=/absolute/path/to/iPhoneOS15.5.sdk
```

Use `make clean` to remove all generated binaries, package staging directories, and `.deb` files.

## Install and use

Force-close hololive Dreams before installing the package. You may install the matching `.deb` through a jailbreak package manager or with `dpkg` over SSH. After the game is installed or updated, allow up to two minutes for TrollStore re-signing before opening it; progress is written to `/var/jb/var/log/hololive-compat.log` on rootless jailbreaks or `/var/log/hololive-compat.log` on rootful jailbreaks. The existing application data container is preserved.

### Rootless jailbreak

```sh
scp build/moe.oshino.hololive-compat_0.0.3_iphoneos-arm64.deb root@DEVICE_IP:/var/jb/tmp/
ssh root@DEVICE_IP /var/jb/usr/bin/dpkg -i /var/jb/tmp/moe.oshino.hololive-compat_0.0.3_iphoneos-arm64.deb
```

### Rootful jailbreak

```sh
scp build/moe.oshino.hololive-compat_0.0.3_iphoneos-arm.deb root@DEVICE_IP:/tmp/
ssh root@DEVICE_IP /usr/bin/dpkg -i /tmp/moe.oshino.hololive-compat_0.0.3_iphoneos-arm.deb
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
