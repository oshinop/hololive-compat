SHELL := /bin/sh

BUILD := build
SDK := $(or $(IOS_SDK),$(shell xcrun --sdk iphoneos --show-sdk-path 2>/dev/null),/tmp/hololive-ios-sdks/iPhoneOS15.5.sdk)
DARWIN_SDK := $(shell xcrun --sdk macosx --show-sdk-path)
HEADER_FLAGS := $(if $(wildcard $(SDK)/usr/include/mach-o/loader.h),,-isystem $(DARWIN_SDK)/usr/include/c++/v1 -isystem $(DARWIN_SDK)/usr/include)
IOS_TARGET := arm64-apple-ios15.0
SHIM_TARGET := arm64-apple-ios15.0
VERSION := 0.0.1
PACKAGE_ID := moe.oshino.hololive-compat
ROOTLESS_PACKAGE := $(BUILD)/$(PACKAGE_ID)_$(VERSION)_iphoneos-arm64.deb
ROOTFUL_PACKAGE := $(BUILD)/$(PACKAGE_ID)_$(VERSION)_iphoneos-arm.deb
HELPER := $(BUILD)/ios/hololive-compat
ROOTFUL_HELPER := $(BUILD)/ios/hololive-compat-rootful
SHIM := $(BUILD)/ios/HoloCompat.dylib
HOST_HELPER := $(BUILD)/host/hololive-compat
ROOTLESS_WORK := $(BUILD)/package-rootless
ROOTFUL_WORK := $(BUILD)/package-rootful

CXXFLAGS := -std=c++17 -Os -Wall -Wextra -Werror -fvisibility=hidden

.PHONY: all package package-rootless package-rootful host clean

all: $(HELPER) $(ROOTFUL_HELPER) $(SHIM)

host: $(HOST_HELPER) $(SHIM)

package: $(ROOTLESS_PACKAGE) $(ROOTFUL_PACKAGE)

package-rootless: $(ROOTLESS_PACKAGE)

package-rootful: $(ROOTFUL_PACKAGE)

$(HELPER): src/hololive_compat.cpp packaging/hololive-compat.entitlements
	@mkdir -p $(dir $@)
	xcrun clang++ -target $(IOS_TARGET) -isysroot $(SDK) $(HEADER_FLAGS) $(CXXFLAGS) $< -Wl,-dead_strip -o $@
	codesign --force --sign - --entitlements packaging/hololive-compat.entitlements $@

$(ROOTFUL_HELPER): src/hololive_compat.cpp packaging/hololive-compat.entitlements
	@mkdir -p $(dir $@)
	xcrun clang++ -target $(IOS_TARGET) -isysroot $(SDK) $(HEADER_FLAGS) $(CXXFLAGS) -DHOLOCOMPAT_PREFIX='""' $< -Wl,-dead_strip -o $@
	codesign --force --sign - --entitlements packaging/hololive-compat.entitlements $@

$(SHIM): src/HoloCompat.s src/HoloCompatRuntime.c
	@mkdir -p $(dir $@)
	xcrun clang -target $(SHIM_TARGET) -isysroot $(SDK) -dynamiclib $^ -framework UIKit -framework QuartzCore -L$(SDK)/usr/lib/swift -lswiftFoundation -lobjc -Wl,-install_name,@rpath/HoloCompat.dylib -Wl,-dead_strip -o $@
	codesign --force --sign - $@

$(HOST_HELPER): src/hololive_compat.cpp
	@mkdir -p $(dir $@)
	xcrun clang++ $(CXXFLAGS) $< -o $@

$(ROOTLESS_PACKAGE): $(HELPER) $(SHIM) packaging/control packaging/postinst packaging/prerm packaging/postrm packaging/$(PACKAGE_ID).plist
	rm -rf $(ROOTLESS_WORK) $@
	mkdir -p $(ROOTLESS_WORK)/stage/DEBIAN $(ROOTLESS_WORK)/stage/var/jb/usr/libexec $(ROOTLESS_WORK)/stage/var/jb/usr/lib/hololive-compat $(ROOTLESS_WORK)/stage/var/jb/Library/LaunchDaemons $(ROOTLESS_WORK)/stage/var/jb/var/log $(ROOTLESS_WORK)/stage/var/jb/var/lib/hololive-compat
	cp packaging/control $(ROOTLESS_WORK)/stage/DEBIAN/control
	cp packaging/postinst packaging/prerm packaging/postrm $(ROOTLESS_WORK)/stage/DEBIAN/
	chmod 0755 $(ROOTLESS_WORK)/stage/DEBIAN/postinst $(ROOTLESS_WORK)/stage/DEBIAN/prerm $(ROOTLESS_WORK)/stage/DEBIAN/postrm
	cp $(HELPER) $(ROOTLESS_WORK)/stage/var/jb/usr/libexec/hololive-compat
	cp $(SHIM) $(ROOTLESS_WORK)/stage/var/jb/usr/lib/hololive-compat/HoloCompat.dylib
	cp packaging/$(PACKAGE_ID).plist $(ROOTLESS_WORK)/stage/var/jb/Library/LaunchDaemons/
	printf '2.0\n' > $(ROOTLESS_WORK)/debian-binary
	COPYFILE_DISABLE=1 tar --format ustar --no-xattrs --uid 0 --gid 0 -C $(ROOTLESS_WORK)/stage/DEBIAN -czf $(ROOTLESS_WORK)/control.tar.gz .
	COPYFILE_DISABLE=1 tar --format ustar --no-xattrs --uid 0 --gid 0 -C $(ROOTLESS_WORK)/stage -czf $(ROOTLESS_WORK)/data.tar.gz var
	ar -rcS $@ $(ROOTLESS_WORK)/debian-binary $(ROOTLESS_WORK)/control.tar.gz $(ROOTLESS_WORK)/data.tar.gz

$(ROOTFUL_PACKAGE): $(ROOTFUL_HELPER) $(SHIM) packaging/control.rootful packaging/postinst.rootful packaging/prerm.rootful packaging/postrm.rootful packaging/$(PACKAGE_ID).rootful.plist
	rm -rf $(ROOTFUL_WORK) $@
	mkdir -p $(ROOTFUL_WORK)/stage/DEBIAN $(ROOTFUL_WORK)/stage/usr/libexec $(ROOTFUL_WORK)/stage/usr/lib/hololive-compat $(ROOTFUL_WORK)/stage/Library/LaunchDaemons $(ROOTFUL_WORK)/stage/var/log $(ROOTFUL_WORK)/stage/var/lib/hololive-compat
	cp packaging/control.rootful $(ROOTFUL_WORK)/stage/DEBIAN/control
	cp packaging/postinst.rootful $(ROOTFUL_WORK)/stage/DEBIAN/postinst
	cp packaging/prerm.rootful $(ROOTFUL_WORK)/stage/DEBIAN/prerm
	cp packaging/postrm.rootful $(ROOTFUL_WORK)/stage/DEBIAN/postrm
	chmod 0755 $(ROOTFUL_WORK)/stage/DEBIAN/postinst $(ROOTFUL_WORK)/stage/DEBIAN/prerm $(ROOTFUL_WORK)/stage/DEBIAN/postrm
	cp $(ROOTFUL_HELPER) $(ROOTFUL_WORK)/stage/usr/libexec/hololive-compat
	cp $(SHIM) $(ROOTFUL_WORK)/stage/usr/lib/hololive-compat/HoloCompat.dylib
	cp packaging/$(PACKAGE_ID).rootful.plist $(ROOTFUL_WORK)/stage/Library/LaunchDaemons/$(PACKAGE_ID).plist
	printf '2.0\n' > $(ROOTFUL_WORK)/debian-binary
	COPYFILE_DISABLE=1 tar --format ustar --no-xattrs --uid 0 --gid 0 -C $(ROOTFUL_WORK)/stage/DEBIAN -czf $(ROOTFUL_WORK)/control.tar.gz .
	COPYFILE_DISABLE=1 tar --format ustar --no-xattrs --uid 0 --gid 0 -C $(ROOTFUL_WORK)/stage -czf $(ROOTFUL_WORK)/data.tar.gz Library usr var
	ar -rcS $@ $(ROOTFUL_WORK)/debian-binary $(ROOTFUL_WORK)/control.tar.gz $(ROOTFUL_WORK)/data.tar.gz

clean:
	rm -rf $(BUILD)
